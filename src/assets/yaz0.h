// SPDX-License-Identifier: MIT
// Yaz0 (SZS) decompression. Splatoon wraps most SARC archives (.szs) in Yaz0.
//
// Header (big-endian, 16 bytes):
//   0x00 char[4]  "Yaz0"
//   0x04 u32      decompressed size
//   0x08 u32      alignment hint (0 on Wii U titles)
//   0x0C u32      reserved
// Followed by groups of one code byte (MSB first) + 8 chunks:
//   bit = 1 -> copy one literal byte
//   bit = 0 -> back-reference: 2 bytes `NR RR` (+1 byte when N == 0)
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace splatnx::assets {

[[nodiscard]] bool IsYaz0(std::span<const uint8_t> data);

/// Decompressed size declared in the header, or nullopt if not Yaz0.
[[nodiscard]] std::optional<uint32_t> Yaz0DecompressedSize(std::span<const uint8_t> data);

/// Decompress into `out` (resized to the declared size). Returns false on a
/// truncated/corrupt stream. Bounds-checked: malformed input never writes past
/// the output buffer.
[[nodiscard]] bool Yaz0Decompress(std::span<const uint8_t> in, std::vector<uint8_t>& out);

/// Convenience: return `data` decompressed if it is Yaz0, otherwise a copy.
[[nodiscard]] std::optional<std::vector<uint8_t>> MaybeDecompressYaz0(std::span<const uint8_t> data);

} // namespace splatnx::assets
