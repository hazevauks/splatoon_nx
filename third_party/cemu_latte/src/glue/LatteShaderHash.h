// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0 (see ../../LICENSE.txt).
//
// Cemu's shader identity: the base and aux hashes its shader caches are keyed
// by. Excerpted from Cemu-nx 4b465cf5 Cafe/HW/Latte/Core/LatteShader.cpp
// (LatteSHRC_Update*BaseHash, LatteSHRC_Calc*AuxHash), with the global GPU
// state, hash caches and active shader turned into parameters so both the
// offline translator and the Switch runtime can compute them. The Metal-only
// parts are dropped (they are compiled out for every other backend).
#pragma once

#include <cstdint>

namespace cemu_latte {

/// Hash of a raw shader program as stored in guest memory (big-endian words
/// read as host words, exactly like Cemu on a little-endian host).
void CalcProgramHash(const uint32_t* program, uint32_t size_bytes, uint64_t& hash1, uint64_t& hash2);

/// Vertex shader base hash. `regs`: full register file (0x10000 dwords);
/// `fetch_key`: LatteFetchShader::key of the bound fetch shader;
/// `ps_input_key`: LatteShaderPSInputTable::key for the current state.
uint64_t VertexBaseHash(const uint32_t* program, uint32_t size_bytes, bool uses_geometry_shader, uint64_t fetch_key,
                        uint64_t ps_input_key, const uint32_t* regs);

/// Pixel shader base hash (`gs_hash1`: first program hash of the geometry
/// shader when one is used, else ignored).
uint64_t PixelBaseHash(const uint32_t* program, uint32_t size_bytes, bool uses_geometry_shader, uint64_t gs_hash1,
                       uint64_t ps_input_key);

/// Aux hashes. Texture units are the shader's (decompiler) texture unit list.
uint64_t VertexAuxHash(uint32_t streamout_write_mask, const uint8_t* texture_units, uint32_t texture_unit_count,
                       const uint32_t* regs);
uint64_t PixelAuxHash(const uint8_t* texture_units, uint32_t texture_unit_count, const uint32_t* regs);

} // namespace cemu_latte
