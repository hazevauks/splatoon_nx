// SPDX-License-Identifier: MIT
// Reader for Cemu's *transferable* shader cache (<titleid>_shaders.bin).
//
// Cemu keeps every Latte shader a game used — raw R7xx programs plus the GPU
// register state needed to recompile them — in a portable cache. For the
// offline shader pipeline (docs/architecture.md, "Shaders") it is a far
// better input than our own harvest: one playthrough covers the whole game.
//
// Format (re-implemented from Cemu's FileCache.cpp / LatteShaderCache.cpp /
// RegisterSerializer.cpp / ShaderSerializer.cpp, MPL-2.0):
//   FileCache V3: u32 magic 0x8371b696, u32 extraVersion, u64 dataOffset,
//     u64 fileTableOffset, u32 fileTableSize (all little-endian); table of
//     0x20-byte entries {u64 name1, u64 name2, u64 offset, u32 size, u8 flags}
//     at dataOffset+fileTableOffset; flag 1 = zlib with a BE u32 size prefix.
//   Entry (big-endian): u8 version|type<<4 (0 VS, 1 GS, 2 PS), u64 baseHash,
//     u64 auxHash, then VS/PS: u8 usesGS / GS: u16 vsRingParams,
//     register state {u8 1, u16 n, zstd(dict) of an RLE of 1854 words},
//     programs {u8 1, u32 size, u32 csize, zstd(dict)}: VS = fetch + vertex,
//     GS = copy + geometry, PS = pixel.
// The zstd dictionaries live in Cemu's source; tools/extract_cemu_dicts.py
// copies them out.
//
// Usage: cemu_shader_cache <shaders.bin> <reg_dict.zst> <shader_dict.zst> [--extract <dir>]
// Extracted files (<type>_<base>_<aux>.lsh, little-endian):
//   'SNXL', u32 version 1, u32 type, u64 base, u64 aux, u32 flags,
//   u32 1854, u32 regs[1854] (Cemu's compacted order, see kRegMap),
//   u32 n, n x {u32 kind (0 fetch, 1 main, 2 gs copy), u32 size, bytes}
#include <zlib.h>
#include <zstd.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace {

constexpr uint32_t kMagicV2 = 0x8371b695, kMagicV3 = 0x8371b696;
constexpr uint32_t kNumRegs = 1854;

/// Cemu's g_gpuRegSerializerMapping_v1: register ranges in compacted order.
/// Register indices are dword indices (context registers at 0xA000), the
/// same numbering as src/gfx/gx2/pm4.h.
struct RegRange { uint32_t addr, count; };
constexpr RegRange kRegMap[] = {
    {0x2232, 0x2}, {0x2235, 0x1}, {0x223A, 0x1}, {0x2256, 0x1}, {0x22C8, 0x1}, {0x2300, 0x6}, {0x2310, 0xC},
    {0x2363, 0x1}, {0x2404, 0x2}, {0x2542, 0x1}, {0x25C5, 0x1}, {0x260C, 0x1}, {0x2900, 0x48}, {0x2980, 0x48},
    {0x2A00, 0x48}, {0xA000, 0x2}, {0xA003, 0x3}, {0xA00A, 0x4}, {0xA010, 0x38}, {0xA050, 0x34}, {0xA08C, 0x1},
    {0xA08E, 0x4}, {0xA094, 0x40}, {0xA0D5, 0x1}, {0xA0E0, 0x20}, {0xA100, 0x9}, {0xA10C, 0x3}, {0xA10F, 0x60},
    {0xA185, 0xA}, {0xA191, 0x27}, {0xA1E0, 0x9}, {0xA200, 0x1}, {0xA202, 0x7}, {0xA210, 0x29}, {0xA250, 0x34},
    {0xA284, 0xC}, {0xA290, 0x1}, {0xA292, 0x2}, {0xA29B, 0x1}, {0xA2A1, 0x1}, {0xA2A5, 0x1}, {0xA2A8, 0x2},
    {0xA2AC, 0x3}, {0xA2B4, 0x3}, {0xA2B8, 0x3}, {0xA2BC, 0x3}, {0xA2C0, 0x3}, {0xA2C8, 0x1}, {0xA2CA, 0x1},
    {0xA2CC, 0x1}, {0xA2CE, 0x1}, {0xA300, 0x9}, {0xA30C, 0x1}, {0xA312, 0x1}, {0xA316, 0x2}, {0xA343, 0x2},
    {0xA349, 0x3}, {0xA34C, 0x2}, {0xA351, 0x1}, {0xA37E, 0x6}, {0xE000, 0x70}, {0xE380, 0x70}, {0xE460, 0x70},
    {0xE7E0, 0x70}, {0xE8B9, 0x7}, {0xE8C0, 0x70}, {0xE930, 0x70}, {0xECB0, 0x70}, {0xED89, 0x7}, {0xF000, 0x36},
    {0xF036, 0x36}, {0xF06C, 0x36}, {0xF880, 0x60},
};

constexpr uint32_t RegMapTotal() {
    uint32_t n = 0;
    for (const auto& r : kRegMap) n += r.count;
    return n;
}
static_assert(RegMapTotal() == kNumRegs, "register map must cover Cemu's 1854 compacted registers");

std::vector<uint8_t> ReadFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

template <typename T>
T LoadLE(const uint8_t* p) {
    T v{};
    std::memcpy(&v, p, sizeof(T));
    return v;
}

/// Big-endian cursor over one cache entry.
class Reader {
public:
    Reader(const uint8_t* p, size_t n) : p_(p), end_(p + n) {}
    template <typename T>
    T BE() {
        T v{};
        if (size_t(end_ - p_) < sizeof(T)) {
            error_ = true;
            return v;
        }
        for (size_t i = 0; i < sizeof(T); ++i) v = T((uint64_t(v) << 8) | p_[i]);
        p_ += sizeof(T);
        return v;
    }
    const uint8_t* Take(size_t n) {
        if (size_t(end_ - p_) < n) {
            error_ = true;
            return nullptr;
        }
        const uint8_t* r = p_;
        p_ += n;
        return r;
    }
    [[nodiscard]] bool Error() const { return error_; }
    [[nodiscard]] bool AtEnd() const { return p_ == end_; }

private:
    const uint8_t* p_;
    const uint8_t* end_;
    bool error_ = false;
};

struct Dicts {
    ZSTD_DDict* regs = nullptr;
    ZSTD_DDict* shaders = nullptr;
    std::vector<uint8_t> reg_data, shader_data;   // must outlive the DDicts
};

bool LoadDict(const std::string& path, std::vector<uint8_t>& data, ZSTD_DDict*& dict) {
    const std::vector<uint8_t> frame = ReadFile(path);
    const unsigned long long size = ZSTD_getFrameContentSize(frame.data(), frame.size());
    if (frame.empty() || size == ZSTD_CONTENTSIZE_ERROR || size == ZSTD_CONTENTSIZE_UNKNOWN) {
        // Cemu decompresses into a fixed 0x1B800 buffer; frames may omit the size.
        data.resize(0x1B800);
    } else {
        data.resize(size_t(size));
    }
    const size_t n = ZSTD_decompress(data.data(), data.size(), frame.data(), frame.size());
    if (ZSTD_isError(n)) {
        std::fprintf(stderr, "%s: %s\n", path.c_str(), ZSTD_getErrorName(n));
        return false;
    }
    data.resize(n);
    dict = ZSTD_createDDict(data.data(), data.size());
    return dict != nullptr;
}

bool ReadRegisters(Reader& r, const Dicts& d, std::vector<uint32_t>& regs) {
    if (r.BE<uint8_t>() != 1) return false;
    const uint16_t csize = r.BE<uint16_t>();
    const uint8_t* comp = r.Take(csize);
    if (!comp) return false;
    uint8_t rle[8 * 1024];
    ZSTD_DCtx* ctx = ZSTD_createDCtx();
    const size_t n = ZSTD_decompress_usingDDict(ctx, rle, sizeof(rle), comp, csize, d.regs);
    ZSTD_freeDCtx(ctx);
    if (ZSTD_isError(n) || n == 0) return false;
    // RLE: 0x80|n = n zero words, n = n big-endian words follow.
    regs.assign(kNumRegs, 0);
    Reader rr(rle, n);
    uint32_t index = 0;
    while (index < kNumRegs) {
        const uint8_t pattern = rr.BE<uint8_t>();
        const uint32_t count = pattern & 0x7F;
        if (rr.Error() || count == 0 || index + count > kNumRegs) return false;
        if (pattern & 0x80) index += count;
        else for (uint32_t i = 0; i < count; ++i) regs[index++] = rr.BE<uint32_t>();
    }
    return !rr.Error() && rr.AtEnd();
}

bool ReadProgram(Reader& r, const Dicts& d, std::vector<uint8_t>& out) {
    if (r.BE<uint8_t>() != 1) return false;
    const uint32_t size = r.BE<uint32_t>(), csize = r.BE<uint32_t>();
    if (r.Error() || size == 0 || size >= (128u << 20) || csize == 0) return false;
    const uint8_t* comp = r.Take(csize);
    if (!comp) return false;
    out.resize(size);
    ZSTD_DCtx* ctx = ZSTD_createDCtx();
    const size_t n = ZSTD_decompress_usingDDict(ctx, out.data(), out.size(), comp, csize, d.shaders);
    ZSTD_freeDCtx(ctx);
    return !ZSTD_isError(n) && n == size;
}

struct Shader {
    uint32_t type = 0;   // 0 VS, 1 GS, 2 PS
    uint64_t base = 0, aux = 0;
    uint32_t flags = 0;  // VS/PS: uses GS; GS: VS ring parameter count
    std::vector<uint32_t> regs;
    std::vector<std::pair<uint32_t, std::vector<uint8_t>>> programs;   // (kind, bytes)
};

bool ParseEntry(const std::vector<uint8_t>& blob, const Dicts& d, Shader& s) {
    Reader r(blob.data(), blob.size());
    const uint8_t vt = r.BE<uint8_t>();
    if ((vt & 0xF) != 1) return false;
    s.type = vt >> 4;
    s.base = r.BE<uint64_t>();
    s.aux = r.BE<uint64_t>();
    if (s.type == 1) s.flags = r.BE<uint16_t>();
    else if (s.type == 0 || s.type == 2) s.flags = r.BE<uint8_t>();
    else return false;
    if (!ReadRegisters(r, d, s.regs)) return false;
    const uint32_t kinds[3][2] = {{0, 1}, {2, 1}, {1, ~0u}};   // per type: programs in stream order
    for (uint32_t kind : kinds[s.type]) {
        if (kind == ~0u) break;
        std::vector<uint8_t> prog;
        if (!ReadProgram(r, d, prog)) return false;
        s.programs.emplace_back(kind, std::move(prog));
    }
    return !r.Error() && r.AtEnd();
}

void WriteShader(const std::filesystem::path& dir, const Shader& s) {
    static const char* kTypeName[] = {"vs", "gs", "ps"};
    char name[64];
    std::snprintf(name, sizeof(name), "%s_%016llx_%016llx.lsh", kTypeName[s.type], (unsigned long long)s.base,
                  (unsigned long long)s.aux);
    std::ofstream out(dir / name, std::ios::binary);
    auto u32 = [&](uint32_t v) { out.write(reinterpret_cast<const char*>(&v), 4); };
    auto u64 = [&](uint64_t v) { out.write(reinterpret_cast<const char*>(&v), 8); };
    out.write("SNXL", 4);
    u32(1);
    u32(s.type);
    u64(s.base);
    u64(s.aux);
    u32(s.flags);
    u32(kNumRegs);
    out.write(reinterpret_cast<const char*>(s.regs.data()), kNumRegs * 4);
    u32(uint32_t(s.programs.size()));
    for (const auto& [kind, bytes] : s.programs) {
        u32(kind);
        u32(uint32_t(bytes.size()));
        out.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 4 && !(argc == 6 && std::strcmp(argv[4], "--extract") == 0)) {
        std::fprintf(stderr, "usage: %s <shaders.bin> <reg_dict.zst> <shader_dict.zst> [--extract <dir>]\n", argv[0]);
        return 2;
    }
    Dicts dicts;
    if (!LoadDict(argv[2], dicts.reg_data, dicts.regs) || !LoadDict(argv[3], dicts.shader_data, dicts.shaders)) {
        std::fprintf(stderr, "cannot load the zstd dictionaries (see tools/extract_cemu_dicts.py)\n");
        return 1;
    }
    const std::vector<uint8_t> file = ReadFile(argv[1]);
    if (file.size() < 28) {
        std::fprintf(stderr, "%s: too small\n", argv[1]);
        return 1;
    }
    const uint32_t magic = LoadLE<uint32_t>(&file[0]);
    if (magic != kMagicV2 && magic != kMagicV3) {
        std::fprintf(stderr, "%s: not a Cemu FileCache (magic 0x%08x)\n", argv[1], magic);
        return 1;
    }
    const uint32_t extra_version = LoadLE<uint32_t>(&file[4]);
    const uint64_t data_offset = LoadLE<uint64_t>(&file[8]);
    const uint64_t table_offset = LoadLE<uint64_t>(&file[16]);
    const uint32_t table_size = LoadLE<uint32_t>(&file[24]);
    if (data_offset + table_offset + table_size > file.size()) {
        std::fprintf(stderr, "%s: truncated file table\n", argv[1]);
        return 1;
    }
    const std::filesystem::path out_dir = argc == 6 ? argv[5] : "";
    if (!out_dir.empty()) std::filesystem::create_directories(out_dir);

    uint32_t counts[3] = {}, failed = 0;
    std::set<uint64_t> bases[3];
    std::map<uint32_t, uint32_t> fetch_sizes;
    uint64_t program_bytes = 0;
    const uint8_t* table = &file[data_offset + table_offset];
    for (uint32_t i = 0; i < table_size / 0x20; ++i) {
        const uint8_t* e = table + i * 0x20;
        const uint64_t name1 = LoadLE<uint64_t>(e), name2 = LoadLE<uint64_t>(e + 8);
        if ((name1 == 0 && name2 == 0) || name1 == 0xEFEFEFEFEFEFEFEFull || name1 == 0xFEFEFEFEFEFEFEFEull) continue;
        const uint64_t offset = data_offset + LoadLE<uint64_t>(e + 16);
        const uint32_t size = LoadLE<uint32_t>(e + 24);
        const uint8_t flags = e[28];
        if (offset + size > file.size()) {
            ++failed;
            continue;
        }
        std::vector<uint8_t> blob(file.begin() + std::ptrdiff_t(offset), file.begin() + std::ptrdiff_t(offset + size));
        if (flags & 1) {   // zlib, big-endian uncompressed size first
            if (size < 4) {
                ++failed;
                continue;
            }
            uLongf raw_size = (uLongf(blob[0]) << 24) | (uLongf(blob[1]) << 16) | (uLongf(blob[2]) << 8) | blob[3];
            std::vector<uint8_t> raw(raw_size);
            if (uncompress(raw.data(), &raw_size, blob.data() + 4, uLong(size - 4)) != Z_OK) {
                ++failed;
                continue;
            }
            raw.resize(raw_size);
            blob = std::move(raw);
        }
        Shader s;
        if (!ParseEntry(blob, dicts, s)) {
            ++failed;
            continue;
        }
        ++counts[s.type];
        bases[s.type].insert(s.base);
        for (const auto& [kind, bytes] : s.programs) {
            program_bytes += bytes.size();
            if (kind == 0) ++fetch_sizes[uint32_t(bytes.size())];
        }
        if (!out_dir.empty()) WriteShader(out_dir, s);
    }
    std::printf("Cemu FileCache v%u, extra version 0x%08x, %u table slots\n", magic == kMagicV3 ? 3 : 2,
                extra_version, table_size / 0x20);
    std::printf("vertex   %5u (%zu distinct programs)\n", counts[0], bases[0].size());
    std::printf("geometry %5u (%zu distinct programs)\n", counts[1], bases[1].size());
    std::printf("pixel    %5u (%zu distinct programs)\n", counts[2], bases[2].size());
    std::printf("program bytes %llu, unreadable entries %u, distinct fetch-shader sizes %zu\n",
                (unsigned long long)program_bytes, failed, fetch_sizes.size());
    if (!out_dir.empty()) std::printf("extracted to %s\n", out_dir.string().c_str());
    ZSTD_freeDDict(dicts.regs);
    ZSTD_freeDDict(dicts.shaders);
    return failed ? 1 : 0;
}
