// SPDX-License-Identifier: MIT
// Geometry-shader copy-shader parser: not vendored, Splatoon has no
// geometry shaders (its Cemu cache holds 0). Translating a GS fails cleanly.
#include "Cafe/HW/Latte/LegacyShaderDecompiler/LatteDecompiler.h"
#include "Cafe/HW/Latte/LegacyShaderDecompiler/LatteDecompilerInternal.h"

LatteParsedGSCopyShader* LatteGSCopyShaderParser_parse(uint8*, uint32) { return nullptr; }
bool LatteGSCopyShaderParser_getExportTypeByOffset(LatteParsedGSCopyShader*, uint32, uint32*, uint32*) { return false; }
