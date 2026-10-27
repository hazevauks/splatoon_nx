// SPDX-License-Identifier: MIT
// Read-only ZArchive (.wua) reader.
//
// .wua is Cemu's container for Wii U titles (base + update + DLC folders,
// e.g. "0005000010176900_v288/{code,content,meta}"). The format is a plain
// file — no encryption — so the port can mount it directly from the SD card
// instead of requiring an extracted copy.
//
// Layout (all integers big-endian):
//   [compressed data]   64 KiB blocks, each zstd-compressed, or stored raw
//                       when compression would not help (stored size == 64 KiB)
//   [offset records]    one record per 16 blocks: u64 base offset +
//                       u16[16] (compressed size - 1)
//   [name table]        length-prefixed names (1 byte, or 2 bytes if bit 7 set)
//   [file tree]         16-byte entries; entry 0 is the root directory
//   [meta directory / meta data]
//   [footer]            6 x {u64 offset, u64 size}, sha256, u64 total size,
//                       u32 version (0x61BF3A01), u32 magic (0x169F52D6)
//
// Thread-safety: Read() takes an internal lock around the block cache, so a
// single instance may be shared by the VFS across guest threads.
#pragma once

#include <array>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace splatnx::assets {

class ZArchive {
public:
    using NodeHandle = uint32_t;
    static constexpr NodeHandle kInvalidNode = 0xFFFFFFFFu;

    struct DirEntry {
        std::string name;
        NodeHandle node;
        bool is_file;
        uint64_t size;   // files only
    };

    ~ZArchive();
    ZArchive(const ZArchive&) = delete;
    ZArchive& operator=(const ZArchive&) = delete;

    [[nodiscard]] static std::unique_ptr<ZArchive> Open(const std::string& path);

    /// Resolve a '/'-separated path, case-insensitively (Cafe FS semantics).
    [[nodiscard]] NodeHandle Lookup(std::string_view path) const;
    [[nodiscard]] bool IsFile(NodeHandle node) const;
    [[nodiscard]] bool IsDirectory(NodeHandle node) const;
    [[nodiscard]] uint64_t FileSize(NodeHandle node) const;
    [[nodiscard]] std::vector<DirEntry> List(NodeHandle dir) const;
    [[nodiscard]] NodeHandle Root() const { return 0; }

    /// Read up to `size` bytes at `offset` of a file. Returns bytes read.
    size_t Read(NodeHandle file, uint64_t offset, void* dst, size_t size);

    /// Read a whole file.
    [[nodiscard]] std::optional<std::vector<uint8_t>> ReadAll(NodeHandle file);

    /// Depth-first walk over every file: callback(path, node, size).
    void Walk(const std::function<void(const std::string&, NodeHandle, uint64_t)>& cb) const;

private:
    ZArchive() = default;

    struct Node {
        uint32_t type_name;   // bit31: file, low 31: name offset
        uint32_t a, b;        // file: offset low / size low; dir: first child / count
        uint16_t size_high, offset_high;
    };

    [[nodiscard]] std::string_view NameOf(const Node& n) const;
    bool ReadBlock(uint64_t block_index, uint8_t* out);   // decompress one 64 KiB block
    void WalkDir(NodeHandle dir, const std::string& prefix,
                 const std::function<void(const std::string&, NodeHandle, uint64_t)>& cb) const;

    std::FILE* file_ = nullptr;
    uint64_t data_offset_ = 0, data_size_ = 0;
    std::vector<uint8_t> offset_records_;
    std::vector<uint8_t> names_;
    std::vector<Node> nodes_;

    // Tiny direct-mapped block cache: sequential reads (the common case for
    // streaming .szs/.bfstm) hit the same or next block.
    static constexpr size_t kBlockSize = 64 * 1024;
    static constexpr size_t kCacheSlots = 8;
    struct CacheSlot {
        uint64_t block = UINT64_MAX;
        std::vector<uint8_t> data;
    };
    std::array<CacheSlot, kCacheSlots> cache_{};
    std::vector<uint8_t> scratch_;
    void* zstd_dctx_ = nullptr;
    std::mutex mutex_;
};

} // namespace splatnx::assets
