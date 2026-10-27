// SPDX-License-Identifier: MIT
#include "assets/yaz0.h"

#include "common/bswap.h"

#include <cstring>

namespace splatnx::assets {

namespace {
constexpr size_t kHeaderSize = 0x10;
}

bool IsYaz0(std::span<const uint8_t> data) {
    return data.size() >= kHeaderSize && std::memcmp(data.data(), "Yaz0", 4) == 0;
}

std::optional<uint32_t> Yaz0DecompressedSize(std::span<const uint8_t> data) {
    if (!IsYaz0(data)) return std::nullopt;
    return load_be<uint32_t>(data.data() + 4);
}

bool Yaz0Decompress(std::span<const uint8_t> in, std::vector<uint8_t>& out) {
    const auto size = Yaz0DecompressedSize(in);
    if (!size) return false;
    out.assign(*size, 0);

    const uint8_t* src = in.data();
    const size_t src_end = in.size();
    size_t s = kHeaderSize;
    size_t d = 0;
    const size_t d_end = out.size();
    uint8_t* dst = out.data();

    uint8_t code = 0;
    int bits_left = 0;
    while (d < d_end) {
        if (bits_left == 0) {
            if (s >= src_end) return false;
            code = src[s++];
            bits_left = 8;
        }
        if (code & 0x80) {
            if (s >= src_end) return false;
            dst[d++] = src[s++];
        } else {
            if (s + 2 > src_end) return false;
            const uint8_t b1 = src[s++];
            const uint8_t b2 = src[s++];
            const size_t dist = ((static_cast<size_t>(b1 & 0x0F) << 8) | b2) + 1;
            size_t count = b1 >> 4;
            if (count == 0) {
                if (s >= src_end) return false;
                count = static_cast<size_t>(src[s++]) + 0x12;
            } else {
                count += 2;
            }
            if (dist > d) return false;
            if (count > d_end - d) count = d_end - d;   // final group may overrun the declared size
            // Overlapping copy is intentional (run-length style references), so
            // copy byte-by-byte when the regions overlap.
            const uint8_t* ref = dst + d - dist;
            if (dist >= count) {
                std::memcpy(dst + d, ref, count);
            } else {
                for (size_t i = 0; i < count; ++i) dst[d + i] = ref[i];
            }
            d += count;
        }
        code <<= 1;
        --bits_left;
    }
    return true;
}

std::optional<std::vector<uint8_t>> MaybeDecompressYaz0(std::span<const uint8_t> data) {
    if (!IsYaz0(data)) return std::vector<uint8_t>(data.begin(), data.end());
    std::vector<uint8_t> out;
    if (!Yaz0Decompress(data, out)) return std::nullopt;
    return out;
}

} // namespace splatnx::assets
