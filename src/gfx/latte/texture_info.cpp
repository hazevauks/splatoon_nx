// SPDX-License-Identifier: MIT
// See texture_info.h. Register fields: Cemu's LatteReg.h (SQ_TEX_RESOURCE_WORD*,
// SQ_TEX_SAMPLER_WORD*); decoding rules as in Cemu's
// LatteTexture_updateTexturesForStage and its Vulkan sampler setup.
#include "gfx/latte/texture_info.h"

#include "glue/LatteTextureDetile.h"

#include <algorithm>
#include <bit>

namespace splatnx::gfx::latte {

namespace {
constexpr uint32_t Bits(uint32_t v, uint32_t shift, uint32_t count) { return (v >> shift) & ((1u << count) - 1); }

enum : uint32_t { kDim1D = 0, kDim2D = 1, kDim3D = 2, kDimCube = 3, kDim1DArray = 4, kDim2DArray = 5, kDim2DMsaa = 6,
                  kDim2DArrayMsaa = 7 };

bool IsMacroTiled(uint32_t tile_mode) { return tile_mode >= 4; }   // 2D/2B/3D/3B tiled

cemu_latte::DetileSurface ToDetile(const TextureInfo& t) {
    cemu_latte::DetileSurface s;
    s.physAddr = t.addr;
    s.physMipAddr = t.mip_addr;
    s.format = t.gx2_format;
    s.dim = t.dim;
    s.width = t.width;
    s.height = t.height;
    s.depth = t.depth;
    s.tileMode = t.tile_mode;
    s.swizzle = t.swizzle;
    return s;
}
} // namespace

TextureInfo DecodeTexture(const uint32_t w[7]) {
    TextureInfo t;
    t.addr = w[2] << 8;
    t.mip_addr = w[3] << 8;
    if (!t.addr) return t;

    t.dim = Bits(w[0], 0, 3);
    t.tile_mode = Bits(w[0], 3, 4);
    t.width = Bits(w[0], 19, 13) + 1;
    t.height = Bits(w[1], 0, 13) + 1;
    const uint32_t depth_field = Bits(w[1], 13, 13);
    if (t.dim == kDim2DArray || t.dim == kDim3D || t.dim == kDim2DArrayMsaa || t.dim == kDim1DArray)
        t.depth = depth_field + 1;
    else if (t.dim == kDimCube)
        t.depth = 6 * (depth_field + 1);
    else
        t.depth = 1;
    if (t.dim == kDim1D || t.dim == kDim1DArray) t.height = 1;

    // GX2 surface format: hardware format + number format / sign / sRGB
    // (LatteTexture_ReconstructGX2Format).
    const uint32_t hw_format = Bits(w[1], 26, 6);
    t.gx2_format = hw_format;
    const uint32_t nfa = Bits(w[4], 8, 2);
    if (nfa == 2) t.gx2_format |= 0x800;        // NUM_FORMAT_SCALED -> FLOAT
    else if (nfa == 1) t.gx2_format |= 0x100;   // NUM_FORMAT_INT
    if (Bits(w[4], 11, 1)) t.gx2_format |= 0x400;   // FORCE_DEGAMMA -> SRGB
    if (Bits(w[4], 0, 2) == 1) t.gx2_format |= 0x200;   // FORMAT_COMP_X signed

    for (uint32_t c = 0; c < 4; ++c) t.dst_sel[c] = uint8_t(Bits(w[4], 16 + 3 * c, 3));
    t.first_mip = Bits(w[4], 28, 4);
    const uint32_t last_level = Bits(w[5], 0, 4);
    t.first_layer = Bits(w[5], 4, 13);
    const uint32_t last_layer = Bits(w[5], 17, 13);
    if (t.dim == kDim2DMsaa || t.dim == kDim2DArrayMsaa) {
        // LAST_LEVEL holds the AA mode; only level 0 exists.
        t.first_mip = 0;
        t.mip_levels = 1;
    } else {
        t.mip_levels = last_level + 1;
    }
    const uint32_t max_levels = std::bit_width(std::max({t.width, t.height, t.dim == kDim3D ? t.depth : 1u}));
    t.mip_levels = std::clamp(t.mip_levels, 1u, max_levels);
    t.first_mip = std::min(t.first_mip, t.mip_levels - 1);
    t.num_mips = t.mip_levels - t.first_mip;
    t.first_layer = std::min(t.first_layer, t.depth - 1);
    t.num_layers = last_layer >= t.first_layer ? std::min(last_layer + 1, t.depth) - t.first_layer : 1;

    if (IsMacroTiled(t.tile_mode)) {
        t.swizzle = t.addr & 0x700;
        t.addr &= ~0x700u;
    }
    t.valid = t.width && t.height && t.depth;
    return t;
}

TextureLevel GetTextureLevel(const TextureInfo& tex, uint32_t level) {
    const auto info = cemu_latte::GetDetileLevelInfo(ToDetile(tex), level);
    return {info.blocksX, info.blocksY, info.bytesPerBlock, info.slices};
}

void DetileTextureLevel(const TextureInfo& tex, uint32_t level, const uint8_t* mem, uint64_t mem_size, uint8_t* out) {
    cemu_latte::DetileLevel(ToDetile(tex), level, mem, mem_size, out);
}

SamplerInfo DecodeSampler(const uint32_t w[3]) {
    SamplerInfo s;
    for (uint32_t i = 0; i < 3; ++i) s.clamp[i] = uint8_t(Bits(w[0], 3 * i, 3));
    s.mag_filter = uint8_t(Bits(w[0], 9, 3));
    s.min_filter = uint8_t(Bits(w[0], 12, 3));
    s.mip_filter = uint8_t(Bits(w[0], 17, 2));
    s.max_aniso_log2 = uint8_t(Bits(w[0], 19, 3));
    s.border_type = uint8_t(Bits(w[0], 22, 2));
    s.depth_compare = uint8_t(Bits(w[0], 26, 3));
    s.min_lod = float(Bits(w[1], 0, 10)) / 64.0f;
    s.max_lod = float(Bits(w[1], 10, 10)) / 64.0f;
    const int32_t bias = int32_t(Bits(w[1], 20, 12) << 20) >> 20;   // signed 12 bits, 6 fraction bits
    s.lod_bias = float(bias) / 64.0f;
    return s;
}

} // namespace splatnx::gfx::latte
