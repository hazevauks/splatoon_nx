// SPDX-License-Identifier: MIT
#include "gfx/gx2/gx2_formats.h"

#include "gfx/gx2/gx2_types.h"

namespace splatnx::gx2 {

SurfaceFormatInfo TranslateSurfaceFormat(uint32_t f) {
    switch (f) {
    // 8-bit
    case 0x001: return {DkImageFormat_R8_Unorm, 1, false, false};
    case 0x101: return {DkImageFormat_R8_Uint, 1, false, false};
    case 0x201: return {DkImageFormat_R8_Snorm, 1, false, false};
    case 0x301: return {DkImageFormat_R8_Sint, 1, false, false};
    case 0x007: return {DkImageFormat_RG8_Unorm, 2, false, false};
    case 0x107: return {DkImageFormat_RG8_Uint, 2, false, false};
    case 0x207: return {DkImageFormat_RG8_Snorm, 2, false, false};
    case 0x01A: return {DkImageFormat_RGBA8_Unorm, 4, false, false};
    case 0x11A: return {DkImageFormat_RGBA8_Uint, 4, false, false};
    case 0x21A: return {DkImageFormat_RGBA8_Snorm, 4, false, false};
    case 0x31A: return {DkImageFormat_RGBA8_Sint, 4, false, false};
    case 0x41A: return {DkImageFormat_RGBA8_Unorm_sRGB, 4, false, false};
    // packed 16-bit
    case 0x008: return {DkImageFormat_RGB565_Unorm, 2, false, false};
    case 0x00A: return {DkImageFormat_RGB5A1_Unorm, 2, false, false};
    case 0x00B: return {DkImageFormat_RGBA4_Unorm, 2, false, false};
    // 16-bit channels
    case 0x005: return {DkImageFormat_R16_Unorm, 2, false, false};
    case 0x105: return {DkImageFormat_R16_Uint, 2, false, false};
    case 0x205: return {DkImageFormat_R16_Snorm, 2, false, false};
    case 0x806: return {DkImageFormat_R16_Float, 2, false, false};
    case 0x00F: return {DkImageFormat_RG16_Unorm, 4, false, false};
    case 0x810: return {DkImageFormat_RG16_Float, 4, false, false};
    case 0x01F: return {DkImageFormat_RGBA16_Unorm, 8, false, false};
    case 0x820: return {DkImageFormat_RGBA16_Float, 8, false, false};
    // 32-bit channels
    case 0x10D: return {DkImageFormat_R32_Uint, 4, false, false};
    case 0x80E: return {DkImageFormat_R32_Float, 4, false, false};
    case 0x81E: return {DkImageFormat_RG32_Float, 8, false, false};
    case 0x823: return {DkImageFormat_RGBA32_Float, 16, false, false};
    case 0x122: return {DkImageFormat_RGBA32_Uint, 16, false, false};
    case 0x11D: return {DkImageFormat_RG32_Uint, 8, false, false};
    case 0x11F: return {DkImageFormat_RGBA16_Uint, 8, false, false};
    // packed float / 10-bit
    case 0x816: return {DkImageFormat_RG11B10_Float, 4, false, false};
    case 0x019: return {DkImageFormat_RGB10A2_Unorm, 4, false, false};
    case 0x119: return {DkImageFormat_RGB10A2_Uint, 4, false, false};
    // block compression
    case 0x031: return {DkImageFormat_RGBA_BC1, 8, true, false};
    case 0x431: return {DkImageFormat_RGBA_BC1_sRGB, 8, true, false};
    case 0x032: return {DkImageFormat_RGBA_BC2, 16, true, false};
    case 0x432: return {DkImageFormat_RGBA_BC2_sRGB, 16, true, false};
    case 0x033: return {DkImageFormat_RGBA_BC3, 16, true, false};
    case 0x433: return {DkImageFormat_RGBA_BC3_sRGB, 16, true, false};
    case 0x034: return {DkImageFormat_R_BC4_Unorm, 8, true, false};
    case 0x234: return {DkImageFormat_R_BC4_Snorm, 8, true, false};
    case 0x035: return {DkImageFormat_RG_BC5_Unorm, 16, true, false};
    case 0x235: return {DkImageFormat_RG_BC5_Snorm, 16, true, false};
    // depth
    case 0x011: return {DkImageFormat_Z24S8, 4, false, true};       // UNORM_R24_X8 / D24_S8
    case 0x81C: return {DkImageFormat_ZF32_X24S8, 8, false, true};  // FLOAT_D32_UINT_S8_X24
    default: return {DkImageFormat_None, 0, false, false};
    }
}

bool TranslateAttribFormat(uint32_t f, AttribFormatInfo& out) {
    const uint32_t base = f & 0xFF;
    const bool is_int = f & 0x100;
    const bool is_signed = f & 0x200;
    const bool is_float = f & 0x800;
    const DkVtxAttribType type = is_float ? DkVtxAttribType_Float
                               : is_int   ? (is_signed ? DkVtxAttribType_Sint : DkVtxAttribType_Uint)
                                          : (is_signed ? DkVtxAttribType_Snorm : DkVtxAttribType_Unorm);
    switch (base) {
    case 0x00: out = {DkVtxAttribSize_1x8, type, 1, 1}; return true;
    case 0x02: out = {DkVtxAttribSize_1x16, type, 2, 2}; return true;
    case 0x03: out = {DkVtxAttribSize_1x16, DkVtxAttribType_Float, 2, 2}; return true;
    case 0x04: out = {DkVtxAttribSize_2x8, type, 2, 1}; return true;
    case 0x05: out = {DkVtxAttribSize_1x32, type, 4, 4}; return true;
    case 0x06: out = {DkVtxAttribSize_1x32, DkVtxAttribType_Float, 4, 4}; return true;
    case 0x07: out = {DkVtxAttribSize_2x16, type, 4, 2}; return true;
    case 0x08: out = {DkVtxAttribSize_2x16, DkVtxAttribType_Float, 4, 2}; return true;
    case 0x09: out = {DkVtxAttribSize_11_11_10, DkVtxAttribType_Float, 4, 4}; return true;
    case 0x0A: out = {DkVtxAttribSize_4x8, type, 4, 1}; return true;
    case 0x0B: out = {DkVtxAttribSize_10_10_10_2, type, 4, 4}; return true;
    case 0x0C: out = {DkVtxAttribSize_2x32, type, 8, 4}; return true;
    case 0x0D: out = {DkVtxAttribSize_2x32, DkVtxAttribType_Float, 8, 4}; return true;
    case 0x0E: out = {DkVtxAttribSize_4x16, type, 8, 2}; return true;
    case 0x0F: out = {DkVtxAttribSize_4x16, DkVtxAttribType_Float, 8, 2}; return true;
    case 0x10: out = {DkVtxAttribSize_3x32, type, 12, 4}; return true;
    case 0x11: out = {DkVtxAttribSize_3x32, DkVtxAttribType_Float, 12, 4}; return true;
    case 0x12: out = {DkVtxAttribSize_4x32, type, 16, 4}; return true;
    case 0x13: out = {DkVtxAttribSize_4x32, DkVtxAttribType_Float, 16, 4}; return true;
    default: return false;
    }
}

DkPrimitive TranslatePrimitive(uint32_t mode, bool& needs_emulation) {
    needs_emulation = false;
    switch (PrimitiveMode(mode)) {
    case PrimitiveMode::Points: return DkPrimitive_Points;
    case PrimitiveMode::Lines: return DkPrimitive_Lines;
    case PrimitiveMode::LineStrip: return DkPrimitive_LineStrip;
    case PrimitiveMode::LineLoop: return DkPrimitive_LineLoop;
    case PrimitiveMode::Triangles: return DkPrimitive_Triangles;
    case PrimitiveMode::TriangleFan: return DkPrimitive_TriangleFan;
    case PrimitiveMode::TriangleStrip: return DkPrimitive_TriangleStrip;
    case PrimitiveMode::LinesAdjacency: return DkPrimitive_LinesAdjacency;
    case PrimitiveMode::LineStripAdjacency: return DkPrimitive_LineStripAdjacency;
    case PrimitiveMode::TrianglesAdjacency: return DkPrimitive_TrianglesAdjacency;
    case PrimitiveMode::TriangleStripAdjacency: return DkPrimitive_TriangleStripAdjacency;
    case PrimitiveMode::Quads: return DkPrimitive_Quads;            // Maxwell still has quads
    case PrimitiveMode::QuadStrip: return DkPrimitive_QuadStrip;
    case PrimitiveMode::Rects:   // 3-vertex screen-aligned rectangles: expand to 2 triangles
        needs_emulation = true;
        return DkPrimitive_Triangles;
    }
    needs_emulation = true;
    return DkPrimitive_Triangles;
}

} // namespace splatnx::gx2
