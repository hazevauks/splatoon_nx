// SPDX-License-Identifier: MIT
// Offline shader cache: Latte (R7xx) programs -> precompiled DKSH.
//
// deko3d only consumes DKSH binaries, so game shaders are translated ahead of
// time on a PC (tools/latte, docs/build.md "Shaders"):
//
//   Cemu transferable cache / our harvest (.lsh) -> latte_translate (Cemu's
//   decompiler: GLSL + .meta) -> uam (DKSH) -> pack_shader_cache.py
//   -> shadercache.bin, copied to sdmc:/switch/splatoon_nx/.
//
// Shaders are identified the way Cemu identifies them: stage + base hash +
// aux hash (gfx/latte/shader_identity.h). The base hash is computed per draw
// from the program and GPU state; entries sharing it are told apart by their
// aux hash, which depends on each entry's own texture list.
//
// shadercache.bin version 2 (little-endian):
//   u32 'SNXS', u32 2, u32 count
//   count x { u32 type (0 VS, 1 GS, 2 PS), u64 base, u64 aux, u32 meta size,
//             u32 dksh size, meta, dksh, pad to 4 }
// The meta block is ShaderMeta below (written by latte_translate's WriteMeta).
//
// Shaders missing from the cache are written to the harvest directory as
// .lsh files (the translator's input format), to be translated and packed.
#pragma once

#include <deko3d.h>

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace splatnx::gfx {

/// Cemu's shader types.
enum class ShaderStage : uint32_t { Vertex = 0, Geometry = 1, Pixel = 2 };

/// The runtime contract of a translated shader (Cemu's Vulkan resource mapping).
struct ShaderMeta {
    ShaderStage stage{};
    uint64_t base = 0, aux = 0;
    uint8_t uniform_mode = 0;          // LATTE_DECOMPILER_UNIFORM_MODE_*
    int8_t uf_block_binding = -1;      // uniform block with uf_* variables
    // Byte offsets inside the uf block (-1 = unused).
    int32_t off_remapped = -1, off_uniform_register = -1, count_uniform_register = 0, off_alpha_test_ref = -1,
            off_point_size = -1, off_frag_coord_scale = -1, off_window_to_clip = -1,
            off_vertices_per_instance = -1, uf_block_size = 0;
    std::array<int32_t, 18> off_tex_scale{};
    struct Remap {
        bool is_register;
        uint8_t bank;
        uint32_t index, mapped;
    };
    std::vector<Remap> remapped;
    std::array<int8_t, 16> uniform_buffer_binding{};
    struct Texture {
        uint8_t unit;
        int8_t binding;
        uint8_t dim;
        bool is_integer, depth_compare;
        uint16_t sampler;
    };
    std::vector<Texture> textures;
    std::vector<uint8_t> texture_units;   // in decompiler order (aux hash input)
    struct Attribute {
        uint8_t semantic, location;
    };
    std::vector<Attribute> attributes;
    uint32_t color_output_mask = 0, output_parameter_mask = 0, streamout_mask = 0;
};

bool ParseShaderMeta(std::span<const uint8_t> data, ShaderMeta& out);

struct CachedShader {
    const ShaderMeta* meta = nullptr;
    const DkShader* shader = nullptr;
    explicit operator bool() const { return shader != nullptr; }
};

class ShaderCache {
public:
    /// `code_mem` arena for DKSH code, created with DkMemBlockFlags_Code.
    ShaderCache(DkDevice device, uint32_t code_arena_size);
    ~ShaderCache();

    bool Load(const std::string& cache_path);
    void SetHarvestDir(std::string dir) { harvest_dir_ = std::move(dir); }

    /// Look up the shader of `stage` with base hash `base` for the current
    /// register state (`regs`, 0x10000 dwords). Misses return an empty result.
    CachedShader Find(ShaderStage stage, uint64_t base, const uint32_t* regs);

    /// Record a missing shader once per (stage, base, state variant): write its
    /// programs and compacted register state as <harvest dir>/<vs|ps>_<base>_<variant>.lsh.
    void Harvest(ShaderStage stage, uint64_t base, const uint32_t* regs, std::span<const uint8_t> fetch_program,
                 std::span<const uint8_t> program);

    /// Load a standalone .dksh (runtime's own shaders from RomFS).
    bool LoadDksh(const std::string& path, DkShader& out);

    [[nodiscard]] size_t Entries() const { return entries_.size(); }

private:
    struct Entry {
        ShaderMeta meta;
        uint32_t dksh_offset = 0, dksh_size = 0;   // into file_
        std::unique_ptr<DkShader> loaded;
        bool bad = false;
    };

    bool Upload(std::span<const uint8_t> dksh, DkShader& out);
    static uint64_t IndexKey(ShaderStage stage, uint64_t base) { return base ^ (uint64_t(stage) << 62); }

    DkMemBlock code_mem_ = nullptr;
    uint32_t code_size_ = 0, code_used_ = 0;
    std::vector<uint8_t> file_;
    std::vector<Entry> entries_;
    std::unordered_map<uint64_t, std::vector<uint32_t>> by_base_;   // IndexKey -> entry indices
    std::vector<std::unique_ptr<std::vector<uint8_t>>> controls_;   // control sections must stay alive
    std::unordered_set<uint64_t> harvested_;
    std::unordered_map<uint64_t, uint32_t> harvest_variants_;   // per (stage, base)
    std::string harvest_dir_;
};

} // namespace splatnx::gfx
