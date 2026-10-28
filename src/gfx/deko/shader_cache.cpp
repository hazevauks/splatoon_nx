// SPDX-License-Identifier: MIT
#include "gfx/deko/shader_cache.h"

#include "common/bswap.h"
#include "common/log.h"
#include "gfx/latte/shader_identity.h"

#include <sys/stat.h>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>

namespace splatnx::gfx {

namespace {

constexpr uint32_t kMagic = 0x53584E53;       // 'SNXS' little-endian
constexpr uint32_t kVersion = 2;
constexpr uint32_t kMetaMagic = 0x4D584E53;   // 'SNXM'
constexpr uint32_t kMetaVersion = 2;
constexpr uint32_t kCompactRegs = 1854;       // Cemu's compacted register state

struct DkshHeader {
    uint32_t magic;          // 'DKSH'
    uint32_t header_sz;      // sizeof(DkshHeader)
    uint32_t control_sz;
    uint32_t code_sz;
    uint32_t programs_off;
    uint32_t num_programs;
};

/// Little-endian cursor over a meta block.
class MetaReader {
public:
    explicit MetaReader(std::span<const uint8_t> d) : d_(d) {}
    template <typename T>
    T Get() {
        T v{};
        if (pos_ + sizeof(T) > d_.size()) {
            error_ = true;
            return v;
        }
        std::memcpy(&v, d_.data() + pos_, sizeof(T));
        pos_ += sizeof(T);
        return v;
    }
    [[nodiscard]] bool Ok() const { return !error_ && pos_ == d_.size(); }

private:
    std::span<const uint8_t> d_;
    size_t pos_ = 0;
    bool error_ = false;
};

} // namespace

bool ParseShaderMeta(std::span<const uint8_t> data, ShaderMeta& m) {
    MetaReader r(data);
    if (r.Get<uint32_t>() != kMetaMagic || r.Get<uint32_t>() != kMetaVersion) return false;
    m.stage = ShaderStage(r.Get<uint32_t>());
    m.base = r.Get<uint64_t>();
    m.aux = r.Get<uint64_t>();
    m.uniform_mode = r.Get<uint8_t>();
    m.uf_block_binding = r.Get<int8_t>();
    m.off_remapped = r.Get<int32_t>();
    m.off_uniform_register = r.Get<int32_t>();
    m.count_uniform_register = r.Get<int32_t>();
    m.off_alpha_test_ref = r.Get<int32_t>();
    m.off_point_size = r.Get<int32_t>();
    m.off_frag_coord_scale = r.Get<int32_t>();
    m.off_window_to_clip = r.Get<int32_t>();
    m.off_vertices_per_instance = r.Get<int32_t>();
    m.uf_block_size = r.Get<int32_t>();
    for (auto& v : m.off_tex_scale) v = r.Get<int32_t>();
    const uint32_t remaps = r.Get<uint32_t>();
    if (remaps > 4096) return false;
    m.remapped.resize(remaps);
    for (auto& e : m.remapped) {
        e.is_register = r.Get<uint8_t>() != 0;
        e.bank = r.Get<uint8_t>();
        r.Get<uint16_t>();
        e.index = r.Get<uint32_t>();
        e.mapped = r.Get<uint32_t>();
    }
    for (auto& b : m.uniform_buffer_binding) b = r.Get<int8_t>();
    const uint8_t textures = r.Get<uint8_t>();
    m.textures.resize(textures);
    m.texture_units.resize(textures);
    for (uint32_t i = 0; i < textures; ++i) {
        auto& t = m.textures[i];
        t.unit = r.Get<uint8_t>();
        t.binding = r.Get<int8_t>();
        t.dim = r.Get<uint8_t>();
        t.is_integer = r.Get<uint8_t>() != 0;
        t.depth_compare = r.Get<uint8_t>() != 0;
        r.Get<uint8_t>();
        t.sampler = r.Get<uint16_t>();
        m.texture_units[i] = t.unit;
    }
    m.attributes.resize(r.Get<uint16_t>());
    for (auto& a : m.attributes) {
        a.semantic = r.Get<uint8_t>();
        a.location = r.Get<uint8_t>();
    }
    m.color_output_mask = r.Get<uint32_t>();
    m.output_parameter_mask = r.Get<uint32_t>();
    m.streamout_mask = r.Get<uint32_t>();
    return r.Ok();
}

ShaderCache::ShaderCache(DkDevice device, uint32_t code_arena_size) {
    code_size_ = (code_arena_size + DK_MEMBLOCK_ALIGNMENT - 1) & ~(DK_MEMBLOCK_ALIGNMENT - 1);
    DkMemBlockMaker maker;
    dkMemBlockMakerDefaults(&maker, device, code_size_);
    maker.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code;
    code_mem_ = dkMemBlockCreate(&maker);
}

ShaderCache::~ShaderCache() {
    if (code_mem_) dkMemBlockDestroy(code_mem_);
}

bool ShaderCache::Load(const std::string& cache_path) {
    std::ifstream in(cache_path, std::ios::binary);
    if (!in) {
        SNX_WARN("shader", "no shader cache at %s — every game shader will be harvested", cache_path.c_str());
        return false;
    }
    file_.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    if (file_.size() < 12 || load_le<uint32_t>(file_.data()) != kMagic ||
        load_le<uint32_t>(file_.data() + 4) != kVersion) {
        SNX_ERROR("shader", "%s: not a version %u shader cache (rebuild it with tools/latte)", cache_path.c_str(),
                  kVersion);
        file_.clear();
        return false;
    }
    const uint32_t count = load_le<uint32_t>(file_.data() + 8);
    entries_.reserve(count);
    size_t pos = 12;
    for (uint32_t i = 0; i < count && pos + 28 <= file_.size(); ++i) {
        const uint32_t meta_size = load_le<uint32_t>(file_.data() + pos + 20);
        const uint32_t dksh_size = load_le<uint32_t>(file_.data() + pos + 24);
        pos += 28;
        if (pos + meta_size + dksh_size > file_.size()) break;
        Entry e;
        if (!ParseShaderMeta({file_.data() + pos, meta_size}, e.meta)) {
            SNX_ERROR("shader", "%s: bad meta in entry %u", cache_path.c_str(), i);
            break;
        }
        e.dksh_offset = uint32_t(pos + meta_size);
        e.dksh_size = dksh_size;
        pos = (pos + meta_size + dksh_size + 3) & ~size_t(3);
        by_base_[IndexKey(e.meta.stage, e.meta.base)].push_back(uint32_t(entries_.size()));
        entries_.push_back(std::move(e));
    }
    SNX_INFO("shader", "shader cache: %zu shaders, %zu distinct base hashes (%zu MiB)", entries_.size(),
             by_base_.size(), file_.size() >> 20);
    return true;
}

bool ShaderCache::Upload(std::span<const uint8_t> dksh, DkShader& out) {
    if (dksh.size() < sizeof(DkshHeader)) return false;
    DkshHeader hdr;
    std::memcpy(&hdr, dksh.data(), sizeof(hdr));
    if (hdr.magic != 0x48534B44 /* 'DKSH' */ || hdr.control_sz + hdr.code_sz > dksh.size()) return false;

    const uint32_t offset = (code_used_ + DK_SHADER_CODE_ALIGNMENT - 1) & ~(DK_SHADER_CODE_ALIGNMENT - 1);
    if (offset + hdr.code_sz + DK_SHADER_CODE_UNUSABLE_SIZE > code_size_) {
        SNX_ERROR("shader", "shader code arena full (%u bytes)", code_size_);
        return false;
    }
    auto* code_cpu = static_cast<uint8_t*>(dkMemBlockGetCpuAddr(code_mem_));
    std::memcpy(code_cpu + offset, dksh.data() + hdr.control_sz, hdr.code_sz);
    code_used_ = offset + hdr.code_sz;

    // The control section must outlive the DkShader (deko3d keeps a pointer).
    auto control = std::make_unique<std::vector<uint8_t>>(dksh.begin(), dksh.begin() + hdr.control_sz);
    DkShaderMaker maker;
    dkShaderMakerDefaults(&maker, code_mem_, offset);
    maker.control = control->data();
    maker.programId = 0;
    dkShaderInitialize(&out, &maker);
    controls_.push_back(std::move(control));
    return true;
}

CachedShader ShaderCache::Find(ShaderStage stage, uint64_t base, const uint32_t* regs) {
    auto it = by_base_.find(IndexKey(stage, base));
    if (it == by_base_.end()) return {};
    for (uint32_t index : it->second) {
        Entry& e = entries_[index];
        if (e.bad) continue;
        const uint64_t aux = stage == ShaderStage::Vertex
                                 ? latte::VertexAuxHash(e.meta.streamout_mask, e.meta.texture_units, regs)
                                 : latte::PixelAuxHash(e.meta.texture_units, regs);
        if (aux != e.meta.aux) continue;
        if (!e.loaded) {
            auto shader = std::make_unique<DkShader>();
            if (!Upload(std::span<const uint8_t>(file_).subspan(e.dksh_offset, e.dksh_size), *shader)) {
                SNX_ERROR("shader", "DKSH upload failed for %016llx/%016llx", (unsigned long long)base,
                          (unsigned long long)aux);
                e.bad = true;
                return {};
            }
            e.loaded = std::move(shader);
        }
        return {&e.meta, e.loaded.get()};
    }
    return {};
}

bool ShaderCache::LoadDksh(const std::string& path, DkShader& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::vector<uint8_t> data{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    return Upload(data, out);
}

void ShaderCache::Harvest(ShaderStage stage, uint64_t base, const uint32_t* regs,
                          std::span<const uint8_t> fetch_program, std::span<const uint8_t> program) {
    if (harvest_dir_.empty()) return;
    // One harvest per state variant, not per base hash: the same program is
    // translated per combination of the state its aux hash covers (texture
    // types, alpha test, colour outputs, stream-out), and the first state seen
    // can be one the game only passes through. The variant key hashes those
    // registers (a superset of the aux inputs; the translator recomputes aux).
    const uint32_t res_base = 0xE000 + (stage == ShaderStage::Vertex ? 160u : 0u) * 7;
    uint64_t variant = 0xcbf29ce484222325ull;
    auto mix = [&](uint32_t v) { variant = (variant ^ v) * 0x100000001b3ull; };
    for (uint32_t unit = 0; unit < 18; ++unit) {
        mix(regs[res_base + unit * 7] & 7);                  // WORD0 DIM
        mix((regs[res_base + unit * 7 + 4] >> 8) & 3);       // WORD4 NUM_FORMAT_ALL (integer textures)
    }
    if (stage == ShaderStage::Pixel) {
        mix(regs[0xA104]);   // SX_ALPHA_TEST_CONTROL
        mix(regs[0xA08F]);   // CB_SHADER_MASK
    } else {
        mix(regs[0xA2AC]);   // VGT_STRMOUT_EN
    }
    variant ^= variant >> 32;
    if (!harvested_.insert(IndexKey(stage, base) ^ (variant << 16)).second) return;
    if (++harvest_variants_[IndexKey(stage, base)] > 16) return;   // runaway state: keep the first ones
    mkdir(harvest_dir_.c_str(), 0777);
    char name[80];
    std::snprintf(name, sizeof(name), "/%s_%016llx_%08x.lsh", stage == ShaderStage::Vertex ? "vs" : "ps",
                  (unsigned long long)base, uint32_t(variant));
    std::FILE* f = std::fopen((harvest_dir_ + name).c_str(), "wb");
    if (!f) return;
    // .lsh as written by tools/cemu_shader_cache.cpp; aux 0 = unknown (the
    // translator recomputes it from the decompiled shader).
    std::vector<uint32_t> compact(kCompactRegs);
    latte::CompactRegisters(regs, compact.data());
    auto put = [&](const void* p, size_t n) { std::fwrite(p, 1, n, f); };
    const uint32_t version = 1, type = uint32_t(stage), flags = 0, nregs = kCompactRegs;
    const uint64_t aux = 0;
    put("SNXL", 4);
    put(&version, 4);
    put(&type, 4);
    put(&base, 8);
    put(&aux, 8);
    put(&flags, 4);
    put(&nregs, 4);
    put(compact.data(), compact.size() * 4);
    const uint32_t nprog = stage == ShaderStage::Vertex ? 2 : 1;
    put(&nprog, 4);
    auto put_program = [&](uint32_t kind, std::span<const uint8_t> p) {
        const uint32_t size = uint32_t(p.size());
        put(&kind, 4);
        put(&size, 4);
        put(p.data(), p.size());
    };
    if (stage == ShaderStage::Vertex) put_program(0, fetch_program);
    put_program(1, program);
    std::fclose(f);
}

} // namespace splatnx::gfx
