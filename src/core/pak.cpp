#include "core/pak.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <optional>
#include <string_view>

#include <zlib.h>

#include "tpdm.h"
#include "xt/core/log.h"
#include "xt/core/paths.h"

namespace tpdm::pak
{
    namespace
    {
        constexpr uint32_t Magic = 0x5A6F12E1;
        constexpr uint32_t Version = 11;
        constexpr int64_t FooterSize = 221;
        // So a damaged pak can't make us allocate gigabytes.
        constexpr int64_t MaxIndex = 256ll << 20;
        constexpr int64_t MaxFile = 64ll << 20;
        constexpr uint32_t MaxBlocks = 4096;
        // In the flags byte of an entry header.
        constexpr unsigned char Encrypted = 1;

        using Found = std::unordered_map<std::string, std::vector<unsigned char>>;

        // Walks a byte buffer. Every read checks the bounds, and once one fails the rest read zero.
        class Reader
        {
        public:
            Reader(const unsigned char* data, size_t size) : data(data), size(size) {}

            template <class T>
            T Get()
            {
                T value{};
                if (Skip(sizeof(T)))
                    std::memcpy(&value, data + at - sizeof(T), sizeof(T));
                return value;
            }

            bool Skip(size_t count)
            {
                if (!ok || count > size - at)
                {
                    ok = false;
                    return false;
                }
                at += count;
                return true;
            }

            // An FString. Wide ones come back empty, since every path we look for is plain ASCII.
            std::optional<std::string> String()
            {
                const auto length = Get<int32_t>();
                if (length < 0)
                {
                    Skip(static_cast<size_t>(-static_cast<int64_t>(length)) * 2);
                    return std::nullopt;
                }
                const auto count = static_cast<size_t>(length);
                if (!Skip(count))
                    return std::nullopt;
                // Without the null at the end.
                return count ? std::string(reinterpret_cast<const char*>(data + at - count), count - 1) : std::string();
            }

            bool Ok() const
            {
                return ok;
            }

            size_t At() const
            {
                return at;
            }

        private:
            const unsigned char* data;
            size_t size;
            size_t at = 0;
            bool ok = true;
        };

        bool ReadAt(std::ifstream& file, int64_t offset, int64_t count, std::vector<unsigned char>& out)
        {
            if (offset < 0 || count < 0)
                return false;
            out.resize(static_cast<size_t>(count));
            file.clear();
            file.seekg(offset);
            file.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(count));
            return file.gcount() == static_cast<std::streamsize>(count);
        }

        // Only the offset is needed from the packed entry, since a full entry header sits in front of the data.
        std::optional<int64_t> EncodedOffset(const unsigned char* encoded, size_t size, int32_t at)
        {
            // A negative place means the entry is in the unpacked list, which this build never uses.
            if (at < 0 || static_cast<size_t>(at) >= size)
                return std::nullopt;
            Reader reader(encoded + at, size - static_cast<size_t>(at));
            const auto bits = reader.Get<uint32_t>();
            // The block size is spelled out when it isn't a multiple of 2 KiB.
            if ((bits & 0x3f) == 0x3f)
                reader.Skip(4);
            const int64_t offset = (bits & (1u << 31)) ? reader.Get<uint32_t>() : reader.Get<int64_t>();
            if (!reader.Ok())
                return std::nullopt;
            return offset;
        }

        std::optional<std::vector<unsigned char>> Extract(std::ifstream& file, int64_t offset, bool zlib)
        {
            // The entry header: offset, size, uncompressed size, compression method and a SHA-1 hash. Compressed
            // entries then list their blocks. Last come a flags byte and the block size.
            std::vector<unsigned char> bytes;
            if (!ReadAt(file, offset, 48 + 4, bytes))
                return std::nullopt;
            Reader head(bytes.data(), bytes.size());
            head.Skip(8);
            const auto size = head.Get<int64_t>();
            const auto rawSize = head.Get<int64_t>();
            const auto method = head.Get<uint32_t>();
            head.Skip(20);
            if (size < 0 || size > MaxFile || rawSize < 0 || rawSize > MaxFile)
                return std::nullopt;

            std::vector<unsigned char> out;
            if (method == 0)
            {
                if ((bytes[48] & Encrypted) || !ReadAt(file, offset + 53, rawSize, out))
                    return std::nullopt;
                return out;
            }
            // Method 1 is the first name in the footer's list, which has to be zlib.
            if (method != 1 || !zlib)
                return std::nullopt;

            const auto blocks = head.Get<uint32_t>();
            if (blocks == 0 || blocks > MaxBlocks || !ReadAt(file, offset + 52, blocks * 16 + 5, bytes))
                return std::nullopt;
            Reader table(bytes.data(), bytes.size());
            if (bytes[blocks * 16] & Encrypted)
                return std::nullopt;

            out.resize(static_cast<size_t>(rawSize));
            size_t filled = 0;
            std::vector<unsigned char> packed;
            for (uint32_t i = 0; i < blocks; ++i)
            {
                // Relative to the entry.
                const auto start = table.Get<int64_t>();
                const auto end = table.Get<int64_t>();
                if (end < start || end - start > MaxFile || !ReadAt(file, offset + start, end - start, packed))
                    return std::nullopt;
                auto length = static_cast<uLongf>(out.size() - filled);
                if (uncompress(out.data() + filled, &length, packed.data(), static_cast<uLong>(packed.size())) != Z_OK)
                    return std::nullopt;
                filled += length;
            }
            if (filled != out.size())
                return std::nullopt;
            return out;
        }

        void ReadFrom(const std::filesystem::path& path, const std::vector<std::string>& wanted, Found& found,
            std::unordered_map<std::string, Place>* places)
        {
            std::ifstream file(path, std::ios::binary);
            if (!file)
                return;
            file.seekg(0, std::ios::end);
            const int64_t length = file.tellg();
            std::vector<unsigned char> bytes;
            if (length < FooterSize || !ReadAt(file, length - FooterSize, FooterSize, bytes))
                return;

            Reader footer(bytes.data(), bytes.size());
            footer.Skip(16);
            const bool encrypted = footer.Get<uint8_t>() != 0;
            const auto magic = footer.Get<uint32_t>();
            const auto version = footer.Get<uint32_t>();
            const auto indexOffset = footer.Get<int64_t>();
            const auto indexSize = footer.Get<int64_t>();
            footer.Skip(20);
            const bool zlib = footer.Ok() && std::memcmp(bytes.data() + footer.At(), "Zlib", 5) == 0;
            const auto name = paths::Text(path.filename());
            if (magic != Magic || version != Version || encrypted)
            {
                log::Warn("pak {} isn't one we can read, version {}", name, version);
                return;
            }
            if (indexOffset < 0 || indexSize <= 0 || indexSize > MaxIndex || indexOffset > length - indexSize)
                return;

            std::vector<unsigned char> index;
            if (!ReadAt(file, indexOffset, indexSize, index))
                return;
            Reader reader(index.data(), index.size());
            std::string mount = reader.String().value_or("");
            // Entry count and the seed for the path hashes.
            reader.Skip(4 + 8);
            if (reader.Get<uint32_t>())
                reader.Skip(8 + 8 + 20);
            if (!reader.Get<uint32_t>())
            {
                log::Warn("pak {} has no directory index", name);
                return;
            }
            const auto directoryOffset = reader.Get<int64_t>();
            const auto directorySize = reader.Get<int64_t>();
            reader.Skip(20);
            const auto encodedSize = reader.Get<int32_t>();
            if (encodedSize < 0 || !reader.Skip(static_cast<size_t>(encodedSize)))
                return;
            const unsigned char* encoded = index.data() + reader.At() - static_cast<size_t>(encodedSize);

            if (directorySize <= 0 || directorySize > MaxIndex || directoryOffset < 0 ||
                directoryOffset > length - directorySize || !ReadAt(file, directoryOffset, directorySize, bytes))
                return;

            // The mount point is relative to the exe, like "../../../".
            while (mount.starts_with("../"))
                mount.erase(0, 3);
            Reader directory(bytes.data(), bytes.size());
            const auto directories = directory.Get<int32_t>();
            for (int32_t d = 0; d < directories && directory.Ok(); ++d)
            {
                const auto folder = directory.String();
                const auto files = directory.Get<int32_t>();
                for (int32_t f = 0; f < files && directory.Ok(); ++f)
                {
                    const auto entry = directory.String();
                    const auto at = directory.Get<int32_t>();
                    if (!folder || !entry)
                        continue;
                    std::string full = mount + *folder + *entry;
                    const auto wants = [&full](const std::string& path) {
                        return path.ends_with('*') ? full.starts_with(std::string_view(path).substr(0, path.size() - 1))
                                                   : full == path;
                    };
                    if (found.contains(full) || std::none_of(wanted.begin(), wanted.end(), wants))
                        continue;
                    const auto offset = EncodedOffset(encoded, static_cast<size_t>(encodedSize), at);
                    auto data = offset ? Extract(file, *offset, zlib) : std::nullopt;
                    if (data)
                    {
                        if (places)
                            places->emplace(full, Place{path, *offset, zlib});
                        found.emplace(std::move(full), std::move(*data));
                    }
                    else
                        log::Warn("pak {} has {} but it couldn't be read", name, full);
                }
            }
        }

        Found ReadAll(const std::filesystem::path& folder, const std::vector<std::string>& paths,
            std::unordered_map<std::string, Place>* places)
        {
            Found found;
            std::error_code error;
            // With a folder wanted, every pak has to be looked through.
            const bool exact = std::none_of(paths.begin(), paths.end(), [](const std::string& path) { return path.ends_with('*'); });
            for (std::filesystem::directory_iterator it(folder, error), end; !error && it != end; it.increment(error))
            {
                if (exact && found.size() == paths.size())
                    break;
                if (it->path().extension() == ".pak")
                    ReadFrom(it->path(), paths, found, places);
            }
            if (error)
                log::Warn("paks in {} couldn't be listed: {}", paths::Text(folder), error.message());
            return found;
        }
    }

    Found Read(const std::filesystem::path& folder, const std::vector<std::string>& paths)
    {
        return ReadAll(folder, paths, nullptr);
    }

    Found Read(const std::filesystem::path& folder, const std::vector<std::string>& paths,
        std::unordered_map<std::string, Place>& places)
    {
        return ReadAll(folder, paths, &places);
    }

    std::vector<unsigned char> ReadAt(const Place& place)
    {
        std::ifstream file(place.pak, std::ios::binary);
        if (!file)
            return {};
        auto data = Extract(file, place.offset, place.zlib);
        return data ? std::move(*data) : std::vector<unsigned char>{};
    }
}
