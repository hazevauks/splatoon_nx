// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0 (see ../../LICENSE.txt).
//
// GX2 texture register words (SQ_TEX_RESOURCE_WORD0..6), as GX2 computes
// them. Excerpted from Cemu-nx 4b465cf5 Cafe/OS/libs/gx2/GX2_Texture.cpp
// (GX2InitTextureRegs, _GX2SetTexture), working on the guest GX2Texture
// (0x9C bytes, big-endian) directly instead of Cemu's betype structs.
#pragma once

#include <cstdint>

namespace cemu_latte {

/// GX2InitTextureRegs: fill regTexWord0/1/4/5/6 (and the defaults GX2 patches
/// into the view/surface fields) of the guest GX2Texture at `texture`.
void InitTextureRegs(uint8_t* texture);

/// The 7 words GX2Set{Pixel,Vertex,Geometry}Texture writes with SET_RESOURCE:
/// stored words 0/1/4/5/6 plus base and mip addresses (>> 8, with the bank
/// swizzle folded in for macro-tiled levels).
void TextureResourceWords(const uint8_t* texture, uint32_t out[7]);

} // namespace cemu_latte
