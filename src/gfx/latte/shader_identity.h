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

struct BaseHashes {
    uint64_t vertex = 0, pixel = 0;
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

/// Cemu's compacted register state (1854 words, the .lsh format) for the
/// harvest of shaders missing from the cache.
void CompactRegisters(const uint32_t* regs, uint32_t* out_1854);

} // namespace splatnx::gfx::latte
