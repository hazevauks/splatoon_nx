// SPDX-License-Identifier: MIT
// PM4 command packets (Latte / R6xx-R7xx command processor format).
//
// Why PM4 and not plain API interception: Gambit.rpx imports
// GX2BeginDisplayListEx / GX2CallDisplayList / GX2CopyDisplayList /
// GX2PatchDisplayList / GX2SetContextState. Display lists are raw PM4 in guest
// memory that the game copies and *patches by byte offset* (shader pointers).
// So, like Cemu, our GX2 HLE *emits* PM4 and a single processor consumes it —
// for the main ring and for display lists alike.
//
// Packet header (one big-endian dword in memory):
//   type 0: [31:30]=0 [29:16]=count-1 [15:0]=first register (dword index)
//   type 2: 0x80000000 filler
//   type 3: [31:30]=3 [29:16]=count-1 [15:8]=opcode [0]=predicate
//
// Register indices below are dword indices into the GPU register space
// (byte address >> 2), taken from the R6xx/R7xx 3D register reference.
// The HLE writes and the processor reads the same constants, so internal
// consistency is guaranteed; fields marked (verify) still need cross-checking
// against Cemu's Latte headers before relying on externally produced PM4.
#pragma once

#include "common/bswap.h"

#include <cstdint>
#include <span>
#include <vector>

namespace splatnx::gx2::pm4 {

// --- Type-3 opcodes ----------------------------------------------------------
enum Opcode : uint8_t {
    kNop = 0x10,
    kDrawIndex2 = 0x27,
    kContextControl = 0x28,
    kIndexType = 0x2A,
    kDrawIndexAuto = 0x2D,
    kDrawIndexImmd = 0x2E,
    kNumInstances = 0x2F,
    kIndirectBufferPriv = 0x32,
    kWaitRegMem = 0x3C,
    kMemWrite = 0x3D,
    kSurfaceSync = 0x43,
    kLoadConfigReg = 0x60,     // shadow area addr, wait, (reg offset, count)...
    kLoadContextReg = 0x61,
    kLoadAluConst = 0x62,
    kLoadBoolConst = 0x63,
    kLoadLoopConst = 0x64,
    kLoadResource = 0x65,
    kLoadSampler = 0x66,
    kEventWrite = 0x46,
    kEventWriteEop = 0x47,
    kSetConfigReg = 0x68,
    kSetContextReg = 0x69,
    kSetAluConst = 0x6A,
    kSetBoolConst = 0x6B,
    kSetLoopConst = 0x6C,
    kSetResource = 0x6D,
    kSetSampler = 0x6E,
    kSetCtlConst = 0x6F,

    // Host-only opcodes (outside the R7xx set) carrying HLE operations that
    // the real GX2 library performs with multi-packet sequences or CPU work.
    // Payload words are listed next to each.
    kHleClearColor = 0xE0,          // colorbuffer ptr, r, g, b, a (f32 bits)
    kHleClearDepthStencil = 0xE1,   // depthbuffer ptr, flags, depth (f32), stencil
    kHleCopyToScanBuffer = 0xE2,    // colorbuffer ptr, scan target
    kHleSwapScanBuffers = 0xE3,     // -
    kHleInvalidate = 0xE4,          // mode, addr, size
    kHleSetAttribStreams = 0xE5,    // fetch shader program ptr (streams recorded host-side)
    kHleCopySurface = 0xE6,         // src surface ptr, src mip, src slice, dst surface ptr, dst mip, dst slice
};

// --- Register space bases (dword index) ----------------------------------------
inline constexpr uint32_t kConfigBase = 0x2000;      // SET_CONFIG_REG
inline constexpr uint32_t kContextBase = 0xA000;     // SET_CONTEXT_REG
inline constexpr uint32_t kAluConstBase = 0xC000;    // SET_ALU_CONST
inline constexpr uint32_t kResourceBase = 0xE000;    // SET_RESOURCE (7 dwords / resource)
inline constexpr uint32_t kSamplerBase = 0xF000;     // SET_SAMPLER  (3 dwords / sampler)
inline constexpr uint32_t kCtlConstBase = 0xF3FC;    // SET_CTL_CONST
inline constexpr uint32_t kLoopConstBase = 0xF880;   // SET_LOOP_CONST
inline constexpr uint32_t kBoolConstBase = 0xF900;   // SET_BOOL_CONST

// --- Registers (dword index) ---------------------------------------------------
namespace reg {
inline constexpr uint32_t VGT_PRIMITIVE_TYPE = 0x2256;
inline constexpr uint32_t VGT_DMA_INDEX_TYPE = 0x229F;      // host-side: last INDEX_TYPE value
inline constexpr uint32_t VGT_DMA_NUM_INSTANCES = 0x22A2;   // host-side: last NUM_INSTANCES value

inline constexpr uint32_t DB_DEPTH_SIZE = 0xA000;
inline constexpr uint32_t DB_DEPTH_VIEW = 0xA001;
inline constexpr uint32_t DB_DEPTH_BASE = 0xA003;
inline constexpr uint32_t DB_DEPTH_INFO = 0xA004;
inline constexpr uint32_t DB_STENCIL_CLEAR = 0xA00A;
inline constexpr uint32_t DB_DEPTH_CLEAR = 0xA00B;
inline constexpr uint32_t PA_SC_SCREEN_SCISSOR_TL = 0xA00C;
inline constexpr uint32_t PA_SC_SCREEN_SCISSOR_BR = 0xA00D;
inline constexpr uint32_t CB_COLOR0_BASE = 0xA010;          // +n, n < 8
inline constexpr uint32_t CB_COLOR0_SIZE = 0xA018;
inline constexpr uint32_t CB_COLOR0_VIEW = 0xA020;
inline constexpr uint32_t CB_COLOR0_INFO = 0xA028;
inline constexpr uint32_t CB_TARGET_MASK = 0xA08E;
inline constexpr uint32_t CB_SHADER_MASK = 0xA08F;
inline constexpr uint32_t PA_SC_GENERIC_SCISSOR_TL = 0xA090;
inline constexpr uint32_t PA_SC_GENERIC_SCISSOR_BR = 0xA091;
inline constexpr uint32_t PA_SC_VPORT_ZMIN_0 = 0xA0B4;
inline constexpr uint32_t PA_SC_VPORT_ZMAX_0 = 0xA0B5;
inline constexpr uint32_t CB_BLEND_RED = 0xA105;            // RED, GREEN, BLUE, ALPHA
inline constexpr uint32_t DB_STENCILREFMASK = 0xA10C;
inline constexpr uint32_t DB_STENCILREFMASK_BF = 0xA10D;
inline constexpr uint32_t SX_ALPHA_REF = 0xA10E;
inline constexpr uint32_t PA_CL_VPORT_XSCALE = 0xA10F;      // XSCALE, XOFFSET, YSCALE, YOFFSET, ZSCALE, ZOFFSET
inline constexpr uint32_t CB_BLEND0_CONTROL = 0xA1E0;       // +n
inline constexpr uint32_t DB_DEPTH_CONTROL = 0xA200;
inline constexpr uint32_t CB_COLOR_CONTROL = 0xA202;
inline constexpr uint32_t PA_CL_CLIP_CNTL = 0xA204;
inline constexpr uint32_t PA_SU_SC_MODE_CNTL = 0xA205;
inline constexpr uint32_t PA_SU_POINT_SIZE = 0xA280;
inline constexpr uint32_t PA_SU_POLY_OFFSET_CLAMP = 0xA37F;   // then FRONT_SCALE/OFFSET, BACK_SCALE/OFFSET
inline constexpr uint32_t SQ_PGM_START_PS = 0xA210;
inline constexpr uint32_t SQ_PGM_RESOURCES_PS = 0xA214;
inline constexpr uint32_t SQ_PGM_EXPORTS_PS = 0xA215;
inline constexpr uint32_t SQ_PGM_START_VS = 0xA216;
inline constexpr uint32_t SQ_PGM_RESOURCES_VS = 0xA21A;
inline constexpr uint32_t SQ_PGM_START_GS = 0xA21B;
inline constexpr uint32_t SQ_PGM_START_FS = 0xA225;
inline constexpr uint32_t SQ_PGM_RESOURCES_FS = 0xA229;
inline constexpr uint32_t SX_ALPHA_TEST_CONTROL = 0xA104;   // 0x28410
inline constexpr uint32_t DB_ALPHA_TO_MASK = 0xA351;        // 0x28D44
inline constexpr uint32_t VGT_PRIMITIVEID_EN = 0xA2A1;
// Shader-linking registers written by GX2Set{Vertex,Pixel,Fetch}Shader
// (addresses as in Cemu's RegDefines.h / LatteReg.h).
inline constexpr uint32_t PA_CL_VTE_CNTL = 0xA206;
inline constexpr uint32_t PA_CL_VS_OUT_CNTL = 0xA207;
inline constexpr uint32_t SQ_PGM_START_ES = 0xA220;
inline constexpr uint32_t SQ_VTX_SEMANTIC_0 = 0xA0E0;
inline constexpr uint32_t SQ_VTX_SEMANTIC_CLEAR = 0xA238;
inline constexpr uint32_t SPI_VS_OUT_ID_0 = 0xA185;
inline constexpr uint32_t SPI_PS_INPUT_CNTL_0 = 0xA191;
inline constexpr uint32_t SPI_VS_OUT_CONFIG = 0xA1B1;
inline constexpr uint32_t SPI_PS_IN_CONTROL_0 = 0xA1B3;
inline constexpr uint32_t SPI_INPUT_Z = 0xA1B6;
inline constexpr uint32_t DB_SHADER_CONTROL = 0xA203;
inline constexpr uint32_t CB_SHADER_CONTROL = 0xA1E8;
inline constexpr uint32_t VGT_INSTANCE_STEP_RATE_0 = 0xA2A8;
inline constexpr uint32_t VGT_STRMOUT_EN = 0xA2AC;
inline constexpr uint32_t VGT_STRMOUT_VTX_STRIDE_0 = 0xA2B5;
inline constexpr uint32_t VGT_STRMOUT_VTX_STRIDE_1 = 0xA2B9;
inline constexpr uint32_t VGT_STRMOUT_VTX_STRIDE_2 = 0xA2BD;
inline constexpr uint32_t VGT_STRMOUT_VTX_STRIDE_3 = 0xA2C1;
inline constexpr uint32_t PA_SU_POLY_OFFSET_FRONT_SCALE = 0xA380;
inline constexpr uint32_t SQ_VTX_BASE_VTX_LOC = kCtlConstBase + 0;   // first vertex for DRAW_INDEX_AUTO
inline constexpr uint32_t SQ_VTX_START_INST_LOC = kCtlConstBase + 1;
} // namespace reg

// --- Resource / sampler slot convention ----------------------------------------
// R7xx: per-stage resource ranges. Textures at +0..17, uniform blocks at
// +128..141 (GX2 "uniform block" mode). Vertex buffers use a host-only range.
inline constexpr uint32_t kResourceDwords = 7;
inline constexpr uint32_t kResPsBase = 0;
inline constexpr uint32_t kResVsBase = 160;
inline constexpr uint32_t kResGsBase = 336;
inline constexpr uint32_t kResUniformOffset = 128;
inline constexpr uint32_t kResVertexBufferBase = 512;   // host-only, 16 slots
inline constexpr uint32_t kSamplerDwords = 3;
inline constexpr uint32_t kSamplerPsBase = 0, kSamplerVsBase = 18, kSamplerGsBase = 36;
inline constexpr uint32_t kAluConstPsBase = 0, kAluConstVsBase = 256 * 4;   // in dwords

// --- Header helpers -------------------------------------------------------------
constexpr uint32_t Type3(Opcode op, uint32_t body_dwords) {
    return (3u << 30) | (((body_dwords - 1) & 0x3FFF) << 16) | (uint32_t(op) << 8);
}
constexpr uint32_t PacketType(uint32_t header) { return header >> 30; }
constexpr uint32_t PacketCount(uint32_t header) { return ((header >> 16) & 0x3FFF) + 1; }
constexpr uint8_t PacketOpcode(uint32_t header) { return uint8_t((header >> 8) & 0xFF); }

/// Writes big-endian PM4 dwords either into a host vector (main ring) or into
/// a guest-memory display list (GX2BeginDisplayList).
class Writer {
public:
    void BeginGuestList(uint8_t* host_ptr, uint32_t guest_addr, uint32_t capacity_bytes);
    /// Returns bytes written; switches back to the host ring.
    uint32_t EndGuestList();
    [[nodiscard]] bool InGuestList() const { return list_ptr_ != nullptr; }
    [[nodiscard]] uint32_t GuestListAddr() const { return list_guest_; }
    [[nodiscard]] uint32_t GuestListSize() const { return list_used_ * 4; }

    void Dword(uint32_t v);
    void Packet3(Opcode op, std::initializer_list<uint32_t> body);
    void Packet3(Opcode op, std::span<const uint32_t> body);
    /// SET_*_REG / SET_*_CONST: `first` is an absolute dword index.
    void SetRegs(Opcode op, uint32_t space_base, uint32_t first, std::span<const uint32_t> values);
    void SetContextReg(uint32_t reg, uint32_t value);
    void SetConfigReg(uint32_t reg, uint32_t value);

    /// Raw bytes (already big-endian) — GX2CopyDisplayList.
    void Raw(const void* be_words, uint32_t bytes);

    /// Host ring contents (big-endian words) and reset.
    std::vector<uint32_t> TakeRing();
    [[nodiscard]] bool RingEmpty() const { return ring_.empty(); }

private:
    std::vector<uint32_t> ring_;
    uint8_t* list_ptr_ = nullptr;
    uint32_t list_guest_ = 0;
    uint32_t list_capacity_ = 0;   // dwords
    uint32_t list_used_ = 0;       // dwords
    bool overflow_warned_ = false;
};

} // namespace splatnx::gx2::pm4
