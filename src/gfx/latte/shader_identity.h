// SPDX-License-Identifier: MIT
// Cemu-compatible shader identity at draw time.
//
// The offline shader cache (tools/latte, shadercache.bin v2) is keyed the way
// Cemu keys its shaders: a base hash (program + fetch-shader layout + PS input
// linking + a few state bits) and an aux hash (texture types, alpha test,
// output mask...). This bridge computes them from our GPU register file with
// Cemu's own code (third_party/cemu_latte, MPL-2.0), so cache hits mean the
// GX2 HLE produced exactly the state the shader was translated for.
//
// Plain types only: Cemu's headers stay inside the bridge library.
#pragma once

#include <cstdint>
#include <span>

namespace splatnx::gfx::latte {

/// One vertex fetch of the fetch shader, as Cemu parses it. Translated vertex
/// shaders read attributes raw (`uvec4 attrDataSemN`) and byte-swap them
/// themselves, so the host format is an unsigned integer one of this shape.
struct VertexAttrib {
    uint8_t buffer = 0;       // GX2 attribute buffer index (0..15)
    uint8_t semantic = 0;
    uint8_t components = 0;   // 0: format not fetchable
    uint8_t bits = 0;         // per component: 8, 16 or 32
    bool instanced = false;
    uint32_t offset = 0;
};

struct BaseHashes {
    uint64_t vertex = 0, pixel = 0;
    // The fetch shader's attributes (cached per fetch shader, stable pointer).
    std::span<const VertexAttrib> attribs;
    // Components, for diagnosing misses.
    uint64_t vs_program = 0, ps_program = 0;   // program hash1 + hash2
    uint64_t fetch_key = 0, ps_input_key = 0;
    bool ok = false;   // programs present and readable
};

/// `regs`: full register file (0x10000 dwords, host values). `mem`: guest
/// memory base (program addresses in the registers are guest addresses).
BaseHashes ComputeBaseHashes(const uint32_t* regs, const uint8_t* mem);

uint64_t VertexAuxHash(uint32_t streamout_write_mask, std::span<const uint8_t> texture_units, const uint32_t* regs);
uint64_t PixelAuxHash(std::span<const uint8_t> texture_units, const uint32_t* regs);

/// GX2InitFetchShaderEx's code generator (Cemu's reproduction of GX2): the
/// real R600 fetch shader program for guest GX2AttribDescription entries.
/// The program is part of the shader identity, so it must not be a stub.
uint32_t FetchShaderSize(uint32_t attribute_count);
uint32_t BuildFetchShader(uint8_t* program_out, uint32_t attribute_count, const uint8_t* attribute_descriptions,
                          uint32_t& divisor_count, uint32_t divisors[2]);
uint32_t FetchShaderResources();

/// GX2InitTextureRegs on a guest GX2Texture, and the 7 SQ_TEX_RESOURCE words
/// GX2Set*Texture writes for it (Cemu's reproduction of GX2).
void InitTextureRegs(uint8_t* texture);

/// GX2CalcSurfaceSizeAndAlignment on a guest GX2Surface (tile mode, levels,
/// swizzle stop level, sizes, pitch, mip offsets) with Cemu's AddrLib.
void CalcSurfaceSizeAndAlignment(uint8_t* surface);

/// GX2ContextState (0xA100 bytes): PM4 that enables register shadowing and
/// loads the state's shadowed register areas (host-order dwords, at most
/// kContextStateLoadDLCapacity / 4). Layout and lists: Cemu's GX2 port.
inline constexpr uint32_t kContextStateSize = 0xA100, kContextStateLoadDLSizeOffset = 0x9804,
                          kContextStateLoadDLOffset = 0x9E00, kContextStateLoadDLCapacity = 0x300;
uint32_t BuildContextStateRestore(uint32_t state_addr, uint32_t* out);
void TextureResourceWords(const uint8_t* texture, uint32_t out[7]);

/// Cemu's compacted register state (1854 words, the .lsh format) for the
/// harvest of shaders missing from the cache.
void CompactRegisters(const uint32_t* regs, uint32_t* out_1854);

} // namespace splatnx::gfx::latte
