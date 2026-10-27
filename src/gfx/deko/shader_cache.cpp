// SPDX-License-Identifier: MIT
#include "gfx/deko/shader_cache.h"

#include "common/bswap.h"
#include "common/log.h"

#include <cstring>
#include <fstream>
#include <iterator>

namespace splatnx::gfx {

namespace {

constexpr uint32_t kMagic = 0x53584E53;   // 'SNXS' little-endian
constexpr uint32_t kVersion = 1;

// DKSH header (from deko3d's examples / uam output).
struct DkshHeader {
    uint32_t magic;          // 'DKSH'
    uint32_t header_sz;      // sizeof(DkshHeader)
    uint32_t control_sz;
    uint32_t code_sz;
    uint32_t programs_off;
    uint32_t num_programs;
};

} // namespace

uint64_t ShaderKey(std::span<const uint8_t> program, ShaderStage stage) {
    uint64_t h = 0xCBF29CE484222325ull;
    for (uint8_t b : program) {
        h ^= b;
        h *= 0x100000001B3ull;
    }
    return h ^ (uint64_t(stage) << 62);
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
        SNX_ERROR("shader", "%s: bad header", cache_path.c_str());
        file_.clear();
        return false;
    }
    const uint32_t count = load_le<uint32_t>(file_.data() + 8);
    size_t pos = 12;
    for (uint32_t i = 0; i < count && pos + 16 <= file_.size(); ++i) {
        const uint64_t key = load_le<uint64_t>(file_.data() + pos);
        const uint32_t size = load_le<uint32_t>(file_.data() + pos + 12);
        pos += 16;
        if (pos + size > file_.size()) break;
        index_[key] = {uint32_t(pos), size};
        pos += (size + 3) & ~3u;
    }
    SNX_INFO("shader", "shader cache: %zu programs", index_.size());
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

const DkShader* ShaderCache::Get(std::span<const uint8_t> program, ShaderStage stage) {
    const uint64_t key = ShaderKey(program, stage);
    if (auto it = loaded_.find(key); it != loaded_.end()) {
        ++hits_;
        return it->second.get();
    }
    auto idx = index_.find(key);
    if (idx == index_.end()) {
        RecordMiss(key, stage, program);
        return nullptr;
    }
    auto shader = std::make_unique<DkShader>();
    if (!Upload(std::span<const uint8_t>(file_).subspan(idx->second.first, idx->second.second), *shader)) {
        SNX_ERROR("shader", "corrupt DKSH for key %016llx", (unsigned long long)key);
        index_.erase(idx);
        return nullptr;
    }
    ++hits_;
    return (loaded_[key] = std::move(shader)).get();
}

bool ShaderCache::LoadDksh(const std::string& path, DkShader& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::vector<uint8_t> data{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    return Upload(data, out);
}

void ShaderCache::RecordMiss(uint64_t key, ShaderStage stage, std::span<const uint8_t> program) {
    if (!misses_.insert(key).second) return;
    SNX_DEBUG("shader", "miss %016llx (%s, %zu bytes)", (unsigned long long)key,
              stage == ShaderStage::Vertex ? "VS" : "PS", program.size());
    if (harvest_path_.empty()) return;
    std::FILE* f = std::fopen(harvest_path_.c_str(), "ab");
    if (!f) return;
    // Same entry layout as the cache, but the payload is the raw R7xx program
    // (big-endian, as in guest memory) for the PC-side translator.
    const uint32_t stage_u = uint32_t(stage), size = uint32_t(program.size());
    std::fwrite(&key, 8, 1, f);
    std::fwrite(&stage_u, 4, 1, f);
    std::fwrite(&size, 4, 1, f);
    std::fwrite(program.data(), 1, program.size(), f);
    std::fclose(f);
}

} // namespace splatnx::gfx
