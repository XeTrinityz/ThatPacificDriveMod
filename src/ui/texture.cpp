#include "ui/texture.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string_view>

#include "tpdm.h"
#include "xt/core/log.h"

namespace tpdm::ui::texture
{
    namespace
    {
        template <class T>
        T At(const std::vector<unsigned char>& data, size_t at)
        {
            T value;
            std::memcpy(&value, data.data() + at, sizeof(T));
            return value;
        }

        // A colour block: two 5:6:5 colours and two between them, picked per pixel. A DXT1 block with the first colour
        // not above the second has one colour between them and a clear pixel instead, and DXT1 keeps no alpha of its own.
        void ColourBlocks(const unsigned char* blocks, size_t stride, size_t skip, bool dxt1, Image& image)
        {
            const int across = (image.width + 3) / 4;
            const int down = (image.height + 3) / 4;
            const auto expand = [](uint16_t c) {
                return std::array<int, 3>{((c >> 11) & 31) * 255 / 31, ((c >> 5) & 63) * 255 / 63, (c & 31) * 255 / 31};
            };
            for (int by = 0; by < down; ++by)
                for (int bx = 0; bx < across; ++bx)
                {
                    const unsigned char* block = blocks + (static_cast<size_t>(by) * across + bx) * stride + skip;
                    const auto raw0 = static_cast<uint16_t>(block[0] | block[1] << 8);
                    const auto raw1 = static_cast<uint16_t>(block[2] | block[3] << 8);
                    const auto c0 = expand(raw0);
                    const auto c1 = expand(raw1);
                    const bool three = dxt1 && raw0 <= raw1;
                    std::array<std::array<int, 3>, 4> ramp{c0, c1};
                    for (int k = 0; k < 3; ++k)
                    {
                        ramp[2][k] = three ? (c0[k] + c1[k]) / 2 : (2 * c0[k] + c1[k]) / 3;
                        ramp[3][k] = three ? 0 : (c0[k] + 2 * c1[k]) / 3;
                    }
                    const uint32_t bits = block[4] | block[5] << 8 | block[6] << 16 | static_cast<uint32_t>(block[7]) << 24;
                    for (int p = 0; p < 16; ++p)
                    {
                        const int x = bx * 4 + p % 4;
                        const int y = by * 4 + p / 4;
                        if (x >= image.width || y >= image.height)
                            continue;
                        const auto pick = (bits >> (2 * p)) & 3;
                        const auto& c = ramp[pick];
                        const size_t at = static_cast<size_t>(y) * image.width + x;
                        for (int k = 0; k < 3; ++k)
                            image.colour[at * 3 + k] = static_cast<unsigned char>(c[k]);
                        if (dxt1)
                            image.alpha[at] = three && pick == 3 ? 0 : 255;
                    }
                }
        }

        void Dxt5Alpha(const unsigned char* blocks, Image& image)
        {
            const int across = (image.width + 3) / 4;
            const int down = (image.height + 3) / 4;
            for (int by = 0; by < down; ++by)
                for (int bx = 0; bx < across; ++bx)
                {
                    const unsigned char* block = blocks + (static_cast<size_t>(by) * across + bx) * 16;
                    const int a0 = block[0];
                    const int a1 = block[1];
                    std::array<int, 8> ramp{a0, a1};
                    if (a0 > a1)
                        for (int i = 0; i < 6; ++i)
                            ramp[2 + i] = ((6 - i) * a0 + (i + 1) * a1) / 7;
                    else
                    {
                        for (int i = 0; i < 4; ++i)
                            ramp[2 + i] = ((4 - i) * a0 + (i + 1) * a1) / 5;
                        ramp[6] = 0;
                        ramp[7] = 255;
                    }
                    uint64_t bits = 0;
                    for (int i = 0; i < 6; ++i)
                        bits |= static_cast<uint64_t>(block[2 + i]) << (8 * i);
                    for (int p = 0; p < 16; ++p)
                    {
                        const int x = bx * 4 + p % 4;
                        const int y = by * 4 + p / 4;
                        if (x < image.width && y < image.height)
                            image.alpha[static_cast<size_t>(y) * image.width + x] =
                                static_cast<unsigned char>(ramp[(bits >> (3 * p)) & 7]);
                    }
                }
        }
    }

    std::optional<Image> Decode(const std::vector<unsigned char>& data, const std::vector<unsigned char>* bulk)
    {
        // The pixel format is an FString after SizeX, SizeY and a packed flags word. Find it by its PF_ prefix
        // and make sure the length in front of it agrees.
        for (size_t at = 16; at + 3 <= data.size(); ++at)
        {
            if (std::memcmp(data.data() + at, "PF_", 3) != 0)
                continue;
            const auto length = At<int32_t>(data, at - 4);
            if (length < 4 || length > 32 || at + length > data.size() || data[at + length - 1] != 0)
                continue;
            const std::string_view format(reinterpret_cast<const char*>(data.data() + at), length - 1);

            Image image;
            image.width = At<int32_t>(data, at - 16);
            image.height = At<int32_t>(data, at - 12);
            if (image.width < 1 || image.width > 4096 || image.height < 1 || image.height > 4096)
                return std::nullopt;

            // Then the first mip to keep, the mip count, the mip's cooked flag and its bulk data header.
            const size_t mip = at + length;
            if (data.size() < mip + 32)
                return std::nullopt;
            const auto flags = At<uint32_t>(data, mip + 12);
            const auto bytes = At<int32_t>(data, mip + 16);
            // The pixels are right here, or for a big texture in its .ubulk at the offset the header gives. That one also
            // carries the end-of-file flag, which then means the end of the .ubulk. Compressed ones aren't read, nor
            // ones at the end of the .uexp itself.
            constexpr uint32_t InBulkFile = 0x100;
            constexpr uint32_t AtEnd = 0x1;
            const uint32_t Unread = 0x2 | 0x20 | (flags & InBulkFile ? 0 : AtEnd);
            const unsigned char* source = data.data();
            size_t pixels = mip + 32;
            size_t available = data.size();
            if (flags & InBulkFile)
            {
                const auto offset = At<int64_t>(data, mip + 24);
                if (!bulk || offset < 0)
                    return std::nullopt;
                source = bulk->data();
                pixels = static_cast<size_t>(offset);
                available = bulk->size();
            }
            if ((flags & Unread) || bytes < 0 || pixels > available || available - pixels < static_cast<size_t>(bytes))
                return std::nullopt;

            const size_t count = static_cast<size_t>(image.width) * image.height;
            image.alpha.resize(count);
            image.colour.resize(count * 3);
            if (format == "PF_B8G8R8A8" && static_cast<size_t>(bytes) == count * 4)
            {
                for (size_t i = 0; i < count; ++i)
                {
                    image.colour[i * 3 + 0] = source[pixels + i * 4 + 2];
                    image.colour[i * 3 + 1] = source[pixels + i * 4 + 1];
                    image.colour[i * 3 + 2] = source[pixels + i * 4 + 0];
                    image.alpha[i] = source[pixels + i * 4 + 3];
                }
                return image;
            }
            const size_t blocks = static_cast<size_t>((image.width + 3) / 4) * ((image.height + 3) / 4);
            if (format == "PF_DXT5" && static_cast<size_t>(bytes) == blocks * 16)
            {
                Dxt5Alpha(source + pixels, image);
                ColourBlocks(source + pixels, 16, 8, false, image);
                return image;
            }
            if (format == "PF_DXT1" && static_cast<size_t>(bytes) == blocks * 8)
            {
                ColourBlocks(source + pixels, 8, 0, true, image);
                return image;
            }
            log::Warn("icon pixel format {} with {} bytes isn't one we read", format, bytes);
            return std::nullopt;
        }
        return std::nullopt;
    }
}
