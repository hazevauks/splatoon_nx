// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0 (see ../../LICENSE.txt).
//
// GX2InitFetchShaderEx's fetch shader code generator (see the .cpp).
#pragma once

#include <cstdint>

namespace cemu_latte {

/// GX2CalcFetchShaderSizeEx for non-tessellated fetch shaders.
uint32_t FetchShaderSize(uint32_t attribute_count);

/// Write the fetch shader program for `attribute_count` guest
/// GX2AttribDescription entries (0x20 bytes each, big-endian) into
/// `program_out` (FetchShaderSize bytes, guest memory). Instance divisors
/// other than 1 are collected into `divisors` (GX2FetchShader::divisors).
/// Returns the program size.
uint32_t BuildFetchShader(uint8_t* program_out, uint32_t attribute_count, const uint8_t* attribute_descriptions,
                          uint32_t& divisor_count, uint32_t divisors[2]);

/// GX2FetchShader::reg_SQ_PGM_RESOURCES_FS for those programs.
uint32_t FetchShaderResources();

} // namespace cemu_latte
