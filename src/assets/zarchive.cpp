// SPDX-License-Identifier: MIT
#include "assets/zarchive.h"

#include "common/bswap.h"
#include "common/log.h"

#include <zstd.h>

#include <algorithm>
#include <cctype>
#include <cstring>

namespace splatnx::assets {

namespace {

constexpr uint32_t kMagic = 0x169F52D6u;
constexpr uint32_t kVersion1 = 0x61BF3A01u;
constexpr size_t kFooterSize = 16 * 6 + 32 + 8 + 4 + 4;   // 0x90
constexpr size_t kEntriesPerOffsetRecord = 16;
constexpr size_t kOffsetRecordSize = 8 + 2 * kEntriesPerOffsetRecord;

bool SeekAbs(std::FILE* f, uint64_t off) {
#if defined(_WIN32)
    return _fseeki64(f, static_cast<__int64>(off), SEEK_SET) == 0;
#else
    return fseeko(f, static_cast<off_t>(off), SEEK_SET) == 0;
#endif
}

uint64_t FileLength(std::FILE* f) {
#if defined(_WIN32)
    _fseeki64(f, 0, SEEK_END);
    return static_cast<uint64_t>(_ftelli64(f));
#else
    fseeko(f, 0, SEEK_END);
    return static_cast<uint64_t>(ftello(f));
#endif
}

bool ReadAt(std::FILE* f, uint64_t off, void* dst, size_t size) {
    return SeekAbs(f, off) && std::fread(dst, 1, size, f) == size;
}

bool EqualsNoCase(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
            return false;
    }
    return true;
}

} // namespace

ZArchive::~ZArchive() {
    if (zstd_dctx_) ZSTD_freeDCtx(static_cast<ZSTD_DCtx*>(zstd_dctx_));
    if (file_) std::fclose(file_);
}

std::unique_ptr<ZArchive> ZArchive::Open(const std::string& path) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
        SNX_ERROR("zarchive", "cannot open %s", path.c_str());
        return nullptr;
    }
    std::unique_ptr<ZArchive> za(new ZArchive());
    za->file_ = f;

    const uint64_t len = FileLength(f);
    if (len < kFooterSize) return nullptr;
    uint8_t footer[kFooterSize];
    if (!ReadAt(f, len - kFooterSize, footer, sizeof(footer))) return nullptr;

    const uint32_t version = load_be<uint32_t>(footer + 0x88);
    const uint32_t magic = load_be<uint32_t>(footer + 0x8C);
    const uint64_t total = load_be<uint64_t>(footer + 0x80);
    if (magic != kMagic || version != kVersion1 || total != len) {
        SNX_ERROR("zarchive", "%s: bad footer (magic %08x version %08x size %llu/%llu)", path.c_str(), magic,
                  version, (unsigned long long)total, (unsigned long long)len);
        return nullptr;
    }

    auto section = [&](int i) {
        return std::pair<uint64_t, uint64_t>{load_be<uint64_t>(footer + i * 16), load_be<uint64_t>(footer + i * 16 + 8)};
    };
    auto [data_off, data_size] = section(0);
    auto [rec_off, rec_size] = section(1);
    auto [names_off, names_size] = section(2);
    auto [tree_off, tree_size] = section(3);
    for (auto [o, s] : {section(0), section(1), section(2), section(3)}) {
        if (o + s > len) return nullptr;
    }
    if (tree_size % 16 != 0 || tree_size == 0 || rec_size % kOffsetRecordSize != 0) return nullptr;

    za->data_offset_ = data_off;
    za->data_size_ = data_size;
    za->offset_records_.resize(rec_size);
    za->names_.resize(names_size);
    if (!ReadAt(f, rec_off, za->offset_records_.data(), rec_size)) return nullptr;
    if (!ReadAt(f, names_off, za->names_.data(), names_size)) return nullptr;

    std::vector<uint8_t> tree(tree_size);
    if (!ReadAt(f, tree_off, tree.data(), tree_size)) return nullptr;
    za->nodes_.resize(tree_size / 16);
    for (size_t i = 0; i < za->nodes_.size(); ++i) {
        const uint8_t* p = tree.data() + i * 16;
        za->nodes_[i] = Node{load_be<uint32_t>(p), load_be<uint32_t>(p + 4), load_be<uint32_t>(p + 8),
                             load_be<uint16_t>(p + 12), load_be<uint16_t>(p + 14)};
    }
    if (za->IsFile(0)) return nullptr;   // root must be a directory

    za->zstd_dctx_ = ZSTD_createDCtx();
    za->scratch_.resize(kBlockSize);
    return za;
}

std::string_view ZArchive::NameOf(const Node& n) const {
    const size_t off = n.type_name & 0x7FFFFFFFu;
    if (off >= names_.size()) return {};
    size_t len = names_[off];
    size_t start = off + 1;
    if (len & 0x80) {
        if (off + 1 >= names_.size()) return {};
        len = (len & 0x7F) | (size_t(names_[off + 1]) << 7);
        start = off + 2;
    }
    if (start + len > names_.size()) return {};
    return {reinterpret_cast<const char*>(names_.data() + start), len};
}

bool ZArchive::IsFile(NodeHandle node) const {
    return node < nodes_.size() && (nodes_[node].type_name & 0x80000000u);
}

bool ZArchive::IsDirectory(NodeHandle node) const {
    return node < nodes_.size() && !(nodes_[node].type_name & 0x80000000u);
}

uint64_t ZArchive::FileSize(NodeHandle node) const {
    if (!IsFile(node)) return 0;
    return nodes_[node].b | (uint64_t(nodes_[node].size_high) << 32);
}

ZArchive::NodeHandle ZArchive::Lookup(std::string_view path) const {
    NodeHandle cur = Root();
    size_t pos = 0;
    while (pos < path.size()) {
        while (pos < path.size() && (path[pos] == '/' || path[pos] == '\\')) ++pos;
        if (pos >= path.size()) break;
        size_t end = pos;
        while (end < path.size() && path[end] != '/' && path[end] != '\\') ++end;
        const std::string_view part = path.substr(pos, end - pos);
        pos = end;

        if (!IsDirectory(cur)) return kInvalidNode;
        const Node& dir = nodes_[cur];
        NodeHandle found = kInvalidNode;
        for (uint32_t i = 0; i < dir.b; ++i) {
            const NodeHandle child = dir.a + i;
            if (child >= nodes_.size()) return kInvalidNode;
            if (EqualsNoCase(NameOf(nodes_[child]), part)) {
                found = child;
                break;   // first match wins (see note on duplicate names in docs/assets.md)
            }
        }
        if (found == kInvalidNode) return kInvalidNode;
        cur = found;
    }
    return cur;
}

std::vector<ZArchive::DirEntry> ZArchive::List(NodeHandle dir) const {
    std::vector<DirEntry> out;
    if (!IsDirectory(dir)) return out;
    const Node& d = nodes_[dir];
    for (uint32_t i = 0; i < d.b && d.a + i < nodes_.size(); ++i) {
        const NodeHandle c = d.a + i;
        out.push_back({std::string(NameOf(nodes_[c])), c, IsFile(c), FileSize(c)});
    }
    return out;
}

bool ZArchive::ReadBlock(uint64_t block_index, uint8_t* out) {
    const uint64_t rec_index = block_index / kEntriesPerOffsetRecord;
    const size_t rec_pos = size_t(rec_index) * kOffsetRecordSize;
    if (rec_pos + kOffsetRecordSize > offset_records_.size()) return false;
    const uint8_t* rec = offset_records_.data() + rec_pos;

    uint64_t offset = load_be<uint64_t>(rec);
    const size_t sub = size_t(block_index % kEntriesPerOffsetRecord);
    for (size_t i = 0; i < sub; ++i) offset += uint64_t(load_be<uint16_t>(rec + 8 + i * 2)) + 1;
    const size_t stored = size_t(load_be<uint16_t>(rec + 8 + sub * 2)) + 1;
    if (offset + stored > data_size_) return false;

    if (stored == kBlockSize) {   // stored uncompressed
        return ReadAt(file_, data_offset_ + offset, out, kBlockSize);
    }
    if (!ReadAt(file_, data_offset_ + offset, scratch_.data(), stored)) return false;
    const size_t r = ZSTD_decompressDCtx(static_cast<ZSTD_DCtx*>(zstd_dctx_), out, kBlockSize, scratch_.data(), stored);
    if (ZSTD_isError(r)) {
        SNX_ERROR("zarchive", "zstd error in block %llu: %s", (unsigned long long)block_index, ZSTD_getErrorName(r));
        return false;
    }
    if (r < kBlockSize) std::memset(out + r, 0, kBlockSize - r);
    return true;
}

size_t ZArchive::Read(NodeHandle file, uint64_t offset, void* dst, size_t size) {
    if (!IsFile(file)) return 0;
    const Node& n = nodes_[file];
    const uint64_t file_size = FileSize(file);
    if (offset >= file_size) return 0;
    size = size_t(std::min<uint64_t>(size, file_size - offset));
    const uint64_t base = n.a | (uint64_t(n.offset_high) << 32);   // offset into the uncompressed stream

    std::lock_guard lock(mutex_);
    auto* out = static_cast<uint8_t*>(dst);
    size_t done = 0;
    while (done < size) {
        const uint64_t pos = base + offset + done;
        const uint64_t block = pos / kBlockSize;
        const size_t in_block = size_t(pos % kBlockSize);
        const size_t chunk = std::min(size - done, kBlockSize - in_block);

        CacheSlot& slot = cache_[block % kCacheSlots];
        if (slot.block != block) {
            slot.data.resize(kBlockSize);
            if (!ReadBlock(block, slot.data.data())) {
                slot.block = UINT64_MAX;
                break;
            }
            slot.block = block;
        }
        std::memcpy(out + done, slot.data.data() + in_block, chunk);
        done += chunk;
    }
    return done;
}

std::optional<std::vector<uint8_t>> ZArchive::ReadAll(NodeHandle file) {
    if (!IsFile(file)) return std::nullopt;
    std::vector<uint8_t> out(size_t(FileSize(file)));
    if (Read(file, 0, out.data(), out.size()) != out.size()) return std::nullopt;
    return out;
}

void ZArchive::Walk(const std::function<void(const std::string&, NodeHandle, uint64_t)>& cb) const {
    WalkDir(Root(), "", cb);
}

void ZArchive::WalkDir(NodeHandle dir, const std::string& prefix,
                       const std::function<void(const std::string&, NodeHandle, uint64_t)>& cb) const {
    for (const auto& e : List(dir)) {
        const std::string path = prefix.empty() ? e.name : prefix + "/" + e.name;
        if (e.is_file) cb(path, e.node, e.size);
        else WalkDir(e.node, path, cb);
    }
}

} // namespace splatnx::assets
