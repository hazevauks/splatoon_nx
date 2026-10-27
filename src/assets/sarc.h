// SPDX-License-Identifier: MIT
// SARC archive reader (.sarc, .pack, and the payload of .szs after Yaz0).
//
// Layout (byte order given by the BOM; Wii U titles are big-endian):
//   SARC header (0x14): magic, u16 hdr size, u16 BOM 0xFEFF, u32 file size,
//                       u32 data offset, u16 version (0x0100), u16 reserved
//   SFAT header (0x0C): magic, u16 hdr size, u16 node count, u32 hash key (0x65)
//   SFAT nodes  (0x10 each, sorted by hash):
//                       u32 name hash, u32 attrs (0x01xxxxxx = has name,
//                       low 16 bits = name offset / 4), u32 data begin, u32 data end
//   SFNT header (0x08): magic, u16 hdr size, u16 reserved, then NUL-terminated
//                       names, each padded to 4 bytes
//   Data region: file blobs (alignment depends on the file type)
//
// The reader is zero-copy: entries are spans into the backing buffer, which
// the Sarc object owns.
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace splatnx::assets {

class Sarc {
public:
    struct Entry {
        std::string name;           // path inside the archive ("Model/Foo.bfres"); empty if unnamed
        uint32_t name_hash = 0;
        uint32_t data_begin = 0;    // absolute offset into the archive buffer
        uint32_t data_end = 0;
    };

    /// Parse `data` (already Yaz0-decompressed). Returns nullopt on malformed input.
    [[nodiscard]] static std::optional<Sarc> Parse(std::vector<uint8_t> data);

    [[nodiscard]] static uint32_t HashName(std::string_view name, uint32_t key = 0x65);

    [[nodiscard]] const std::vector<Entry>& Entries() const { return entries_; }
    [[nodiscard]] bool BigEndian() const { return big_endian_; }

    /// O(log n) lookup by name (via the sorted hash table, like the console).
    [[nodiscard]] const Entry* Find(std::string_view name) const;
    [[nodiscard]] std::span<const uint8_t> Data(const Entry& e) const;
    [[nodiscard]] std::optional<std::span<const uint8_t>> Read(std::string_view name) const;

private:
    std::vector<uint8_t> buffer_;
    std::vector<Entry> entries_;
    uint32_t hash_key_ = 0x65;
    bool big_endian_ = true;
};

} // namespace splatnx::assets
