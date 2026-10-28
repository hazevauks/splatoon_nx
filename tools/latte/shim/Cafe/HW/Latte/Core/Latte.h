// SPDX-License-Identifier: MIT
// Shim for Cemu's Latte.h: the decompiler reads the GPU register file (set
// per shader by the translator), the GL vendor and the frame counter.
#pragma once
#include "Cafe/HW/Latte/Core/LatteConst.h"
#include "Cafe/HW/Latte/ISA/LatteReg.h"

struct LatteGPUState_t {
    union {
        uint32 contextRegister[LATTE_MAX_REGISTER];
        LatteContextRegister contextNew;
    };
    uint32 frameCounter = 0;
    uint32 glVendor = GLVENDOR_NVIDIA;   // Switch: NVIDIA Maxwell
    LatteGPUState_t() : contextRegister{} {}
};
extern LatteGPUState_t LatteGPUState;

// Maximum size of a uniform block in vec4s (64 KiB / 16 on NVIDIA).
#define LATTE_GLSL_DYNAMIC_UNIFORM_BLOCK_SIZE (4096)

struct LatteDecompilerShader;
/// Render-target queries the analyzer makes (implemented in
/// third_party/cemu_latte/src/glue/LatteShaderGlue.cpp, from Cemu).
class LatteMRT {
public:
    static uint8 GetActiveColorBufferMask(const LatteDecompilerShader* pixelShader, const LatteContextRegister& lcr);
    static bool GetActiveDepthBufferMask(const LatteContextRegister& lcr);
    static Latte::E_GX2SURFFMT GetColorBufferFormat(const uint32 index, const LatteContextRegister& lcr);
};

// Guest memory is not mapped offline; only the (unused) runtime fetch-shader
// lookup in FetchShader.cpp references this.
inline void* memory_getPointerFromPhysicalOffset(uint32) { return nullptr; }
// Runtime shader-state cache eviction (FetchShader.cpp destructor): nothing to evict offline.
inline void LatteSHRC_RemoveShaderStateCacheEntryByKey(uint64) {}
