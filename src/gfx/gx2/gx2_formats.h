// SPDX-License-Identifier: MIT
// GX2 surface / attribute formats -> deko3d (Maxwell) formats.
//
// GX2 format codes = R7xx base format (low 6 bits) | class flags:
//   0x000 UNORM, 0x100 UINT, 0x200 SNORM, 0x300 SINT, 0x400 SRGB, 0x800 FLOAT
// Maxwell natively supports every format Splatoon uses (RGBA8, sRGB, BC1-5,
// R11G11B10F, RGBA16F, D24S8, D32F), so no CPU conversion is needed — only
// detiling (Latte macro tiling -> linear/block-linear) and, for vertex data,
// byte swapping.
#pragma once

#include <deko3d.h>

#include <cstdint>

namespace splatnx::gx2 {

struct SurfaceFormatInfo {
    DkImageFormat dk;
    uint8_t bytes_per_block;   // per pixel, or per 4x4 block when compressed
    bool compressed;
    bool depth;
};

/// Translation for a GX2 surface format, or {DkImageFormat_None, ...}.
[[nodiscard]] SurfaceFormatInfo TranslateSurfaceFormat(uint32_t gx2_format);

struct AttribFormatInfo {
    DkVtxAttribSize size;
    DkVtxAttribType type;
    uint8_t bytes;            // total element size
    uint8_t swap_unit;        // 1 (none), 2 or 4: byte-swap granularity for BE data
};

[[nodiscard]] bool TranslateAttribFormat(uint32_t gx2_attrib_format, AttribFormatInfo& out);

[[nodiscard]] DkPrimitive TranslatePrimitive(uint32_t gx2_mode, bool& needs_emulation);

} // namespace splatnx::gx2
