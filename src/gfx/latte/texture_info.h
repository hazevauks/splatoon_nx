// SPDX-License-Identifier: MIT
// Latte texture and sampler registers, decoded for the deko3d renderer.
//
// A draw's textures are fully described by the SQ_TEX_RESOURCE words of the
// units its shaders sample (written by GX2Set*Texture or display lists) and
// its samplers by SQ_TEX_SAMPLER words, so the renderer reads them from the
// register file at draw time, as Cemu does (LatteTexture_updateTexturesForStage).
// Guest texture memory is tiled (R7xx AddrLib layouts); DetileTextureLevel
// turns one mip level into tightly packed rows using Cemu's AddrLib
// (third_party/cemu_latte, MPL-2.0). Texel data is GPU-native (little-endian)
// and copied as is.
#pragma once

#include <cstdint>

namespace splatnx::gfx::latte {

struct TextureInfo {
    // Memory layout (identifies the texture data).
    uint32_t addr = 0, mip_addr = 0;   // guest; swizzle bits removed from addr
    uint32_t swizzle = 0;              // pipe/bank swizzle of macro-tiled levels
    uint32_t width = 0, height = 0;
    uint32_t depth = 1;                // array layers (cube: 6 per cube) or 3D depth
    uint32_t mip_levels = 1;           // levels stored (view's last level + 1)
    uint32_t gx2_format = 0;           // GX2SurfaceFormat incl. UINT/SNORM/SRGB/FLOAT bits
    uint32_t dim = 0;                  // Latte E_DIM: 0 1D, 1 2D, 2 3D, 3 cube, 4 1D array, 5 2D array, 6/7 MSAA
    uint32_t tile_mode = 0;            // hardware tile mode
    // View.
    uint32_t first_mip = 0, num_mips = 1, first_layer = 0, num_layers = 1;
    uint8_t dst_sel[4] = {0, 1, 2, 3};   // per output channel: 0..3 = R..A, 4 = 0, 5 = 1
    bool valid = false;
};

/// `words`: the 7 SQ_TEX_RESOURCE words of one texture unit.
TextureInfo DecodeTexture(const uint32_t words[7]);

struct TextureLevel {
    uint32_t blocks_x = 0, blocks_y = 0;   // texels, or 4x4 blocks for BC formats
    uint32_t bytes_per_block = 0;
    uint32_t layers = 0;                   // array layers, or depth of this 3D level
    [[nodiscard]] uint64_t Size() const { return uint64_t(blocks_x) * blocks_y * bytes_per_block * layers; }
};

TextureLevel GetTextureLevel(const TextureInfo& tex, uint32_t level);

/// Write `level` (layer-major, rows of blocks) to `out` (GetTextureLevel().Size() bytes).
void DetileTextureLevel(const TextureInfo& tex, uint32_t level, const uint8_t* mem, uint64_t mem_size, uint8_t* out);

struct SamplerInfo {
    uint8_t clamp[3] = {};        // E_CLAMP: 0 wrap, 1 mirror, 2 clamp, 3 mirror once, 6 border, ...
    uint8_t mag_filter = 0, min_filter = 0;   // E_XY_FILTER: 0 point, 1 bilinear, 4/5 aniso point/bilinear
    uint8_t mip_filter = 0;       // E_Z_FILTER: 0 none, 1 point, 2 linear
    uint8_t max_aniso_log2 = 0;
    uint8_t border_type = 0;      // 0 transparent black, 1 opaque black, 2 opaque white, 3 register
    uint8_t depth_compare = 0;    // E_DEPTH_COMPARE: 0 never .. 7 always
    float min_lod = 0, max_lod = 0, lod_bias = 0;
};

/// `words`: the 3 SQ_TEX_SAMPLER words of one sampler slot.
SamplerInfo DecodeSampler(const uint32_t words[3]);

} // namespace splatnx::gfx::latte
