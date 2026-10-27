// SPDX-License-Identifier: MIT
// Offline shader cache: Latte (R7xx) programs -> precompiled DKSH.
//
// deko3d only consumes DKSH binaries (Maxwell code + control section), so
// game shaders are translated ahead of time on a PC:
//
//   1. HARVEST  (console)  every R7xx program the game binds that is not in
//                          the cache is appended to shader_harvest.bin
//                          (key, stage, raw program bytes, size).
//   2. TRANSLATE (PC)      R7xx -> GLSL with Cemu's LatteDecompiler (MPL-2.0;
//                          the approach SwitchWakerHD/RebrewU use), then
//                          GLSL -> DKSH with devkitPro's `uam`.
//   3. PACK      (PC)      all DKSH blobs into shadercache.bin (format below)
//                          copied to sdmc:/switch/splatoon_nx/.
//
// File format (little-endian, host-written):
//   u32 magic 'SNXS', u32 version (1), u32 count
//   count x { u64 key, u32 stage (0 vertex, 1 pixel), u32 size, u8 dksh[size], pad to 4 }
//
// Keys are FNV-1a 64 over the program bytes, mixed with the stage. They are
// address-independent, so one harvest works across runs and game updates
// that keep shaders unchanged.
#pragma once

#include <deko3d.h>

#include <cstdint>
#include <cstdio>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace splatnx::gfx {

enum class ShaderStage : uint32_t { Vertex = 0, Pixel = 1 };

[[nodiscard]] uint64_t ShaderKey(std::span<const uint8_t> program, ShaderStage stage);

class ShaderCache {
public:
    /// `code_mem` must be a memblock created with DkMemBlockFlags_Code.
    ShaderCache(DkDevice device, uint32_t code_arena_size);
    ~ShaderCache();

    bool Load(const std::string& cache_path);
    void SetHarvestPath(std::string path) { harvest_path_ = std::move(path); }

    /// Lookup a translated shader; returns nullptr on a miss (and records the
    /// program for harvesting once).
    const DkShader* Get(std::span<const uint8_t> program, ShaderStage stage);

    /// Load a standalone .dksh (runtime's own shaders from RomFS).
    bool LoadDksh(const std::string& path, DkShader& out);

    [[nodiscard]] size_t Hits() const { return hits_; }
    [[nodiscard]] size_t Misses() const { return misses_.size(); }

private:
    bool Upload(std::span<const uint8_t> dksh, DkShader& out);
    void RecordMiss(uint64_t key, ShaderStage stage, std::span<const uint8_t> program);

    DkMemBlock code_mem_ = nullptr;
    uint32_t code_size_ = 0, code_used_ = 0;
    std::vector<uint8_t> file_;                                    // whole cache file
    std::unordered_map<uint64_t, std::pair<uint32_t, uint32_t>> index_;   // key -> (offset, size)
    std::unordered_map<uint64_t, std::unique_ptr<DkShader>> loaded_;
    std::vector<std::unique_ptr<std::vector<uint8_t>>> controls_;   // control sections must stay alive
    std::unordered_set<uint64_t> misses_;
    std::string harvest_path_;
    size_t hits_ = 0;
};

} // namespace splatnx::gfx
