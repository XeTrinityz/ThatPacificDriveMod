#include "core/pak.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <string_view>

#include <zlib.h>

using namespace tpdm;

namespace
{
    using Bytes = std::vector<unsigned char>;

    int failed = 0;

    void Check(bool ok, const char* what)
    {
        if (ok)
            return;
        std::printf("FAIL %s\n", what);
        ++failed;
    }

    template <class T>
    void Put(Bytes& out, T value)
    {
        const auto at = out.size();
        out.resize(at + sizeof(T));
        std::memcpy(out.data() + at, &value, sizeof(T));
    }

    void Zeros(Bytes& out, size_t count)
    {
        out.resize(out.size() + count);
    }

    void Text(Bytes& out, std::string_view text)
    {
        Put(out, static_cast<int32_t>(text.size() + 1));
        out.insert(out.end(), text.begin(), text.end());
        out.push_back(0);
    }

    void Header(Bytes& out, size_t size, size_t rawSize, uint32_t method)
    {
        Put<int64_t>(out, 0);
        Put<int64_t>(out, size);
        Put<int64_t>(out, rawSize);
        Put(out, method);
        Zeros(out, 20);
    }

    void Stored(Bytes& out, const Bytes& raw, unsigned char flags = 0)
    {
        Header(out, raw.size(), raw.size(), 0);
        out.push_back(flags);
        Put<uint32_t>(out, 0);
        out.insert(out.end(), raw.begin(), raw.end());
    }

    // In two blocks, like the game splits its bigger files.
    void Packed(Bytes& out, const Bytes& raw)
    {
        const auto half = raw.size() / 2;
        Bytes blocks[2];
        for (int i = 0; i < 2; ++i)
        {
            const auto count = static_cast<uLong>(i ? raw.size() - half : half);
            auto length = compressBound(count);
            blocks[i].resize(length);
            compress(blocks[i].data(), &length, raw.data() + (i ? half : 0), count);
            blocks[i].resize(length);
        }
        Header(out, blocks[0].size() + blocks[1].size(), raw.size(), 1);
        Put<uint32_t>(out, 2);
        int64_t at = 52 + 2 * 16 + 5;
        for (const auto& block : blocks)
        {
            Put(out, at);
            at += block.size();
            Put(out, at);
        }
        out.push_back(0);
        Put<uint32_t>(out, 0);
        for (const auto& block : blocks)
            out.insert(out.end(), block.begin(), block.end());
    }

    Bytes Pak(const Bytes& plain, const Bytes& big, uint32_t version)
    {
        Bytes pak;
        // So no file sits at offset 0, where a wrong offset would still work.
        Zeros(pak, 16);
        const auto plainAt = pak.size();
        Stored(pak, plain);
        const auto bigAt = pak.size();
        Packed(pak, big);
        const auto lockedAt = pak.size();
        Stored(pak, plain, 1);

        // One with a 32-bit offset, one with a 64-bit offset and its block size spelled out.
        Bytes encoded;
        Put<uint32_t>(encoded, 1u << 31);
        Put(encoded, static_cast<uint32_t>(plainAt));
        const auto bigEntry = static_cast<int32_t>(encoded.size());
        Put<uint32_t>(encoded, 0x3f);
        Put<uint32_t>(encoded, 1234);
        Put<int64_t>(encoded, bigAt);
        const auto lockedEntry = static_cast<int32_t>(encoded.size());
        Put<uint32_t>(encoded, 1u << 31);
        Put(encoded, static_cast<uint32_t>(lockedAt));

        const auto directoryAt = pak.size();
        Put<int32_t>(pak, 2);
        Text(pak, "Icons/");
        Put<int32_t>(pak, 2);
        Text(pak, "Plain.uexp");
        Put<int32_t>(pak, 0);
        Text(pak, "Big.uexp");
        Put(pak, bigEntry);
        Text(pak, "Other/");
        Put<int32_t>(pak, 1);
        Text(pak, "Locked.uexp");
        Put(pak, lockedEntry);
        const auto directorySize = pak.size() - directoryAt;

        const auto indexAt = pak.size();
        Text(pak, "../../../Game/");
        Put<int32_t>(pak, 3);
        Put<int64_t>(pak, 0);
        Put<uint32_t>(pak, 0);
        Put<uint32_t>(pak, 1);
        Put<int64_t>(pak, directoryAt);
        Put<int64_t>(pak, directorySize);
        Zeros(pak, 20);
        Put(pak, static_cast<int32_t>(encoded.size()));
        pak.insert(pak.end(), encoded.begin(), encoded.end());
        const auto indexSize = pak.size() - indexAt;

        const auto footerAt = pak.size();
        Zeros(pak, 17);
        Put<uint32_t>(pak, 0x5A6F12E1);
        Put(pak, version);
        Put<int64_t>(pak, indexAt);
        Put<int64_t>(pak, indexSize);
        Zeros(pak, 20);
        const std::string_view zlib = "Zlib";
        pak.insert(pak.end(), zlib.begin(), zlib.end());
        pak.resize(footerAt + 221);
        return pak;
    }

    void Save(const std::filesystem::path& path, const Bytes& bytes)
    {
        std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    }
}

int main()
{
    const Bytes plain = {1, 2, 3, 4, 5};
    Bytes big;
    for (int i = 0; i < 5001; ++i)
        big.push_back(static_cast<unsigned char>(i * i >> 3));

    const auto folder = std::filesystem::current_path() / "pak_test_files";
    std::filesystem::create_directories(folder);
    const auto file = folder / "game.pak";
    const auto good = Pak(plain, big, 11);
    Save(file, good);

    std::unordered_map<std::string, pak::Place> places;
    auto found = pak::Read(folder, {"Game/Icons/Plain.uexp", "Game/Icons/Big.uexp", "Game/Icons/None.uexp"}, places);
    Check(found.size() == 2, "only the files it has come back");
    Check(found["Game/Icons/Plain.uexp"] == plain, "reads a stored file");
    Check(found["Game/Icons/Big.uexp"] == big, "reads a zlib file in two blocks");
    Check(places.size() == 2 && pak::ReadAt(places["Game/Icons/Big.uexp"]) == big, "reads a file again from its place");

    Check(pak::Read(folder, {"Game/Icons/*"}).size() == 2, "* takes the whole folder");
    Check(pak::Read(folder, {"Game/Other/Locked.uexp"}).empty(), "leaves an encrypted file out");

    Save(file, Pak(plain, big, 10));
    Check(pak::Read(folder, {"Game/Icons/*"}).empty(), "leaves another pak version alone");

    // Every byte of the index and footer damaged in turn. It only has to come back.
    for (size_t i = good.size() - 500; i < good.size(); ++i)
    {
        auto bad = good;
        bad[i] ^= 0xFF;
        Save(file, bad);
        pak::Read(folder, {"Game/*"});
    }
    Save(file, Bytes(good.begin(), good.begin() + 100));
    Check(pak::Read(folder, {"Game/*"}).empty(), "a cut off pak has nothing");

    return failed ? 1 : 0;
}
