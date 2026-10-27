// SPDX-License-Identifier: MIT
// GX2 structures as they live in guest memory (big-endian), plus enums.
// Layouts follow the Cafe SDK headers as documented by wut/decaf-emu.
#pragma once

#include "common/bswap.h"

#include <cstddef>
#include <cstdint>

namespace splatnx::gx2 {

// --- Enums (values are what the game passes; most equal Latte register fields)
enum class SurfaceDim : uint32_t { Tex1D = 0, Tex2D = 1, Tex3D = 2, Cube = 3, Tex1DArray = 4, Tex2DArray = 5, Tex2DMSAA = 6, Tex2DMSAAArray = 7 };

enum class TileMode : uint32_t {
    Default = 0, LinearAligned = 1, Tiled1DThin1 = 2, Tiled1DThick = 3, Tiled2DThin1 = 4, Tiled2DThin2 = 5,
    Tiled2DThin4 = 6, Tiled2DThick = 7, Tiled2BThin1 = 8, Tiled2BThin2 = 9, Tiled2BThin4 = 10, Tiled2BThick = 11,
    Tiled3DThin1 = 12, Tiled3DThick = 13, Tiled3BThin1 = 14, Tiled3BThick = 15, LinearSpecial = 16,
};

enum class PrimitiveMode : uint32_t {
    Points = 0x01, Lines = 0x02, LineStrip = 0x03, Triangles = 0x04, TriangleFan = 0x05, TriangleStrip = 0x06,
    LinesAdjacency = 0x0A, LineStripAdjacency = 0x0B, TrianglesAdjacency = 0x0C, TriangleStripAdjacency = 0x0D,
    Rects = 0x11, LineLoop = 0x12, Quads = 0x13, QuadStrip = 0x14,
};

enum class IndexType : uint32_t { U16LE = 0, U32LE = 1, U16 = 4, U32 = 9 };   // non-LE variants are big-endian

enum class ScanTarget : uint32_t { TV = 1, DRC = 4 };

enum InvalidateMode : uint32_t {
    kInvalidateAttribBuffer = 1 << 0, kInvalidateTexture = 1 << 1, kInvalidateUniformBlock = 1 << 2,
    kInvalidateShader = 1 << 3, kInvalidateColorBuffer = 1 << 4, kInvalidateDepthBuffer = 1 << 5,
    kInvalidateCpu = 1 << 6, kInvalidateStreamOut = 1 << 7, kInvalidateExportBuffer = 1 << 8,
};

enum ClearFlags : uint32_t { kClearDepth = 1, kClearStencil = 2 };

// --- Structures --------------------------------------------------------------
struct Surface {                    // 0x74
    be<uint32_t> dim;
    be<uint32_t> width;
    be<uint32_t> height;
    be<uint32_t> depth;
    be<uint32_t> mip_levels;
    be<uint32_t> format;            // SurfaceFormat (gx2_formats.h)
    be<uint32_t> aa;
    be<uint32_t> use;
    be<uint32_t> image_size;
    be<uint32_t> image;             // guest ptr
    be<uint32_t> mipmap_size;
    be<uint32_t> mipmaps;           // guest ptr
    be<uint32_t> tile_mode;
    be<uint32_t> swizzle;
    be<uint32_t> alignment;
    be<uint32_t> pitch;
    be<uint32_t> mip_level_offset[13];
};
static_assert(sizeof(Surface) == 0x74);

struct ColorBuffer {                // 0x9C
    Surface surface;
    be<uint32_t> view_mip;
    be<uint32_t> view_first_slice;
    be<uint32_t> view_num_slices;
    be<uint32_t> aa_buffer;
    be<uint32_t> aa_size;
    be<uint32_t> regs[5];
};
static_assert(sizeof(ColorBuffer) == 0x9C);

struct DepthBuffer {                // 0xAC
    Surface surface;
    be<uint32_t> view_mip;
    be<uint32_t> view_first_slice;
    be<uint32_t> view_num_slices;
    be<uint32_t> hiz_ptr;
    be<uint32_t> hiz_size;
    be<float> depth_clear;
    be<uint32_t> stencil_clear;
    be<uint32_t> regs[7];
};
static_assert(sizeof(DepthBuffer) == 0xAC);

struct Texture {                    // 0x9C
    Surface surface;
    be<uint32_t> view_first_mip;
    be<uint32_t> view_num_mips;
    be<uint32_t> view_first_slice;
    be<uint32_t> view_num_slices;
    be<uint32_t> comp_map;          // channel swizzle, 4 x 8 bits (R,G,B,A)
    be<uint32_t> regs[5];
};
static_assert(sizeof(Texture) == 0x9C);

struct Sampler {                    // 0x0C — raw SQ_TEX_SAMPLER_WORD0..2
    be<uint32_t> regs[3];
};

struct AttribStream {               // 0x20
    be<uint32_t> location;
    be<uint32_t> buffer;
    be<uint32_t> offset;
    be<uint32_t> format;            // AttribFormat
    be<uint32_t> index_type;        // 0 per-vertex, 1 per-instance
    be<uint32_t> alu_divisor;
    be<uint32_t> mask;              // component selector
    be<uint32_t> endian_swap;       // 0 none, 1 8in16, 2 8in32, 3 default (by format)
};
static_assert(sizeof(AttribStream) == 0x20);

struct FetchShader {                // 0x20
    be<uint32_t> type;
    be<uint32_t> sq_pgm_resources_fs;
    be<uint32_t> size;
    be<uint32_t> program;           // guest ptr
    be<uint32_t> attrib_count;
    be<uint32_t> num_divisors;
    be<uint32_t> divisors[2];
};
static_assert(sizeof(FetchShader) == 0x20);

struct VertexShader {               // 0x134
    be<uint32_t> regs[52];          // sq_pgm_resources_vs, ..., spi_vs_out_id[10], sq_vtx_semantic[32], ...
    be<uint32_t> size;              // 0xD0
    be<uint32_t> program;           // 0xD4
    be<uint32_t> mode;              // 0xD8 ShaderMode (uniform registers vs blocks)
    be<uint32_t> uniform_block_count;
    be<uint32_t> uniform_blocks;
    be<uint32_t> uniform_var_count;
    be<uint32_t> uniform_vars;
    be<uint32_t> initial_value_count;
    be<uint32_t> initial_values;
    be<uint32_t> loop_var_count;
    be<uint32_t> loop_vars;
    be<uint32_t> sampler_var_count;
    be<uint32_t> sampler_vars;
    be<uint32_t> attrib_var_count;
    be<uint32_t> attrib_vars;
    be<uint32_t> ring_item_size;
    be<uint32_t> has_stream_out;
    be<uint32_t> stream_out_stride[4];
    be<uint32_t> gx2r_buffer[4];
};
static_assert(offsetof(VertexShader, size) == 0xD0);
static_assert(sizeof(VertexShader) == 0x134);

struct PixelShader {                // 0xE8
    be<uint32_t> regs[41];          // sq_pgm_resources_ps, sq_pgm_exports_ps, spi_ps_in_control_0/1, ...
    be<uint32_t> size;              // 0xA4
    be<uint32_t> program;           // 0xA8
    be<uint32_t> mode;
    be<uint32_t> uniform_block_count;
    be<uint32_t> uniform_blocks;
    be<uint32_t> uniform_var_count;
    be<uint32_t> uniform_vars;
    be<uint32_t> initial_value_count;
    be<uint32_t> initial_values;
    be<uint32_t> loop_var_count;
    be<uint32_t> loop_vars;
    be<uint32_t> sampler_var_count;
    be<uint32_t> sampler_vars;
    be<uint32_t> gx2r_buffer[4];
};
static_assert(offsetof(PixelShader, size) == 0xA4);
static_assert(sizeof(PixelShader) == 0xE8);

struct DisplayListOverrun {         // GX2BeginDisplayListEx bookkeeping (host side only)
    uint32_t base, size;
};

} // namespace splatnx::gx2
