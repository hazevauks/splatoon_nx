// SPDX-License-Identifier: MIT
// GX2 HLE: every function translates its arguments into PM4 on the current
// command target (main ring or an open display list). Nothing here talks to
// deko3d directly — see gx2_state.cpp (processor) and gfx/deko (backend).
//
// Implemented: the subset Gambit.rpx imports that matters for getting a
// frame on screen. Everything else falls through to the logging stub.
#include "gfx/gx2/gx2_api.h"

#include "common/log.h"
#include "gfx/gx2/gx2_state.h"
#include "gfx/gx2/gx2_types.h"
#include "gfx/gx2/pm4.h"
#include "gfx/latte/shader_identity.h"
#include "os/hle/hle.h"
#include "os/memory/guest_memory.h"

#include <algorithm>
#include <cmath>
#include <atomic>
#include <bit>
#include <cstring>
#include <memory>
#include <mutex>

namespace splatnx::gx2 {

using namespace pm4;
using os::Mem;

namespace {

struct Gx2Context {
    std::mutex mutex;                        // guards writer + processor (one GPU)
    Writer writer;
    std::unique_ptr<Processor> processor;
    GpuBackend* backend = nullptr;
    PresentHook present_hook = nullptr;
    uint32_t swap_count = 0;
    uint32_t swap_interval = 1;
    // TV/DRC scan buffers registered by the game (guest memory we never read:
    // the backend keeps the real images).
    uint32_t tv_buffer = 0, drc_buffer = 0;
};

Gx2Context& Ctx() {
    static Gx2Context c;
    return c;
}

/// Display-list recording state of the calling thread. GX2 keeps the
/// "current display list" per core, and Splatoon records lists on several
/// cores at once (Prepare Thread + workers); one shared writer let one
/// thread's commands land in another thread's list. A Cafe thread never
/// changes core mid-list, so per thread is equivalent here.
Writer& ListWriter() {
    thread_local Writer w;
    return w;
}

uint32_t F2U(float f) { return std::bit_cast<uint32_t>(f); }

/// HLE emitters write into the calling thread's open display list (guest
/// memory owned by that thread, no lock needed) or else into the shared ring
/// under the context lock.
template <typename Fn>
void Emit(Fn&& fn) {
    if (Writer& list = ListWriter(); list.InGuestList()) {
        fn(list);
        return;
    }
    auto& c = Ctx();
    std::lock_guard lock(c.mutex);
    fn(c.writer);
}

void NoteProgram(uint32_t addr, uint32_t size) {
    auto& c = Ctx();
    std::lock_guard lock(c.mutex);
    if (c.processor) c.processor->State().NoteProgram(addr, size);
}

void SubmitLocked(Gx2Context& c) {
    if (c.writer.RingEmpty() || !c.processor) return;
    const auto ring = c.writer.TakeRing();
    c.processor->Execute(ring);
}

} // namespace

void SetBackend(GpuBackend* backend) {
    auto& c = Ctx();
    std::lock_guard lock(c.mutex);
    c.backend = backend;
    c.processor = backend ? std::make_unique<Processor>(*backend) : nullptr;
}

void SetPresentHook(PresentHook hook) { Ctx().present_hook = hook; }

void FlushRing() {
    auto& c = Ctx();
    std::lock_guard lock(c.mutex);
    SubmitLocked(c);
}

// ===========================================================================
// Init / presentation
// ===========================================================================
SNX_HLE("gx2", GX2Init) {
    SNX_INFO("gx2", "GX2Init");
    // GX2's default viewport-transform control (every Splatoon shader in
    // Cemu's cache was created with it; it is part of the VS identity hash).
    Emit([](Writer& w) { w.SetContextReg(reg::PA_CL_VTE_CNTL, 0x43F); });
}
SNX_HLE("gx2", GX2Shutdown) {}
SNX_HLE("gx2", GX2TempGetGPUVersion) { hle::Return(cpu, 2); }

// void GX2CalcTVSize(GX2TVRenderMode, GX2SurfaceFormat, GX2BufferingMode, uint32* size, BOOL* scaleNeeded)
// Scan buffer sizes. Contents are never read back, but the game allocates
// exactly this from its own fixed-size heaps, so it must not be oversized
// (a flat 1920x1080 answer used to starve later heaps at boot).
namespace {
uint32_t ScanBufferSize(uint32_t width, uint32_t height, uint32_t format, uint32_t buffering) {
    const uint32_t base = format & 0x3F;
    const uint32_t bpp = (base == 0x1F || base == 0x20) ? 8 : 4;   // FP16 x4 / 16-bit x4, else 32-bit
    const uint32_t buffers = buffering == 4 ? 3 : std::max(1u, buffering);   // GX2_BUFFERING_{SINGLE=1,DOUBLE=2,TRIPLE=4}
    const uint32_t pitch = (width + 127) & ~127u;                            // 2D macro-tile pitch at 32 bpp
    return pitch * ((height + 15) & ~15u) * bpp * buffers;
}
} // namespace

// void GX2CalcTVSize(GX2TVRenderMode, GX2SurfaceFormat, GX2BufferingMode, uint32* size, BOOL* scaleNeeded)
SNX_HLE("gx2", GX2CalcTVSize) {
    uint32_t w = 1280, h = 720;
    switch (hle::ArgU32(cpu, 0)) {
    case 1: w = 640; h = 480; break;    // 480p 4:3
    case 2: w = 854; h = 480; break;    // 480p 16:9
    case 3: w = 1280; h = 720; break;   // 720p
    case 5: w = 1920; h = 1080; break;  // 1080p
    default: break;
    }
    const uint32_t size = ScanBufferSize(w, h, hle::ArgU32(cpu, 1), hle::ArgU32(cpu, 2));
    SNX_INFO("gx2", "GX2CalcTVSize(mode %u, fmt 0x%x, buffering %u) -> %u bytes", hle::ArgU32(cpu, 0),
             hle::ArgU32(cpu, 1), hle::ArgU32(cpu, 2), size);
    Mem().Write<uint32_t>(hle::ArgU32(cpu, 3), size);
    if (hle::ArgU32(cpu, 4)) Mem().Write<uint32_t>(hle::ArgU32(cpu, 4), 0);
}
SNX_HLE("gx2", GX2CalcDRCSize) {
    const uint32_t size = ScanBufferSize(854, 480, hle::ArgU32(cpu, 1), hle::ArgU32(cpu, 2));
    SNX_INFO("gx2", "GX2CalcDRCSize(fmt 0x%x, buffering %u) -> %u bytes", hle::ArgU32(cpu, 1), hle::ArgU32(cpu, 2),
             size);
    Mem().Write<uint32_t>(hle::ArgU32(cpu, 3), size);
    if (hle::ArgU32(cpu, 4)) Mem().Write<uint32_t>(hle::ArgU32(cpu, 4), 0);
}
SNX_HLE("gx2", GX2SetTVBuffer) { Ctx().tv_buffer = hle::ArgU32(cpu, 0); }
SNX_HLE("gx2", GX2SetDRCBuffer) { Ctx().drc_buffer = hle::ArgU32(cpu, 0); }
SNX_HLE("gx2", GX2SetTVEnable) {}
SNX_HLE("gx2", GX2SetDRCEnable) {}
SNX_HLE("gx2", GX2SetTVScale) {}
SNX_HLE("gx2", GX2SetDRCScale) {}
SNX_HLE("gx2", GX2SetTVGamma) {}
SNX_HLE("gx2", GX2SetDRCGamma) {}
SNX_HLE("gx2", GX2SetSwapInterval) { Ctx().swap_interval = hle::ArgU32(cpu, 0); }

// void GX2CopyColorBufferToScanBuffer(GX2ColorBuffer*, GX2ScanTarget)
SNX_HLE("gx2", GX2CopyColorBufferToScanBuffer) {
    const uint32_t cb = hle::ArgU32(cpu, 0), target = hle::ArgU32(cpu, 1);
    Emit([&](Writer& w) { w.Packet3(kHleCopyToScanBuffer, {cb, target}); });
}

SNX_HLE("gx2", GX2SwapScanBuffers) {
    auto& c = Ctx();
    std::lock_guard lock(c.mutex);
    c.writer.Packet3(kHleSwapScanBuffers, {0});
    SubmitLocked(c);   // present happens inside the backend's SwapScanBuffers
    ++c.swap_count;
    if (c.present_hook) c.present_hook();
}

// Vsync pacing is done by the swapchain present (dkQueuePresentImage blocks
// on the next free image), so these only need to flush.
SNX_HLE("gx2", GX2WaitForVsync) { FlushRing(); }
SNX_HLE("gx2", GX2DrawDone) { FlushRing(); }
SNX_HLE("gx2", GX2Flush) { FlushRing(); }

// void GX2GetSwapStatus(uint32* swapCount, uint32* flipCount, OSTime* lastFlip, OSTime* lastVsync)
SNX_HLE("gx2", GX2GetSwapStatus) {
    const uint32_t n = Ctx().swap_count;
    if (hle::ArgU32(cpu, 0)) Mem().Write<uint32_t>(hle::ArgU32(cpu, 0), n);
    if (hle::ArgU32(cpu, 1)) Mem().Write<uint32_t>(hle::ArgU32(cpu, 1), n);
    if (hle::ArgU32(cpu, 2)) Mem().Write<uint64_t>(hle::ArgU32(cpu, 2), 0);
    if (hle::ArgU32(cpu, 3)) Mem().Write<uint64_t>(hle::ArgU32(cpu, 3), 0);
}
SNX_HLE("gx2", GX2GetLastFrame) { hle::Return(cpu, 0); }

// ===========================================================================
// Render targets & clears
// ===========================================================================
// void GX2SetColorBuffer(GX2ColorBuffer*, GX2RenderTarget)
SNX_HLE("gx2", GX2SetColorBuffer) {
    const auto* cb = hle::ArgPtr<const ColorBuffer>(cpu, 0);
    const uint32_t target = hle::ArgU32(cpu, 1) & 7;
    if (!cb) return;
    const Surface& s = cb->surface;
    const uint32_t pitch = s.pitch ? uint32_t(s.pitch) : uint32_t(s.width);
    const uint32_t regs_base[] = {uint32_t(s.image) >> 8};
    const uint32_t regs_size[] = {GpuState::EncodeSize(pitch, s.height)};
    const uint32_t regs_info[] = {GpuState::EncodeColorInfo(s.format, TileMode(uint32_t(s.tile_mode)))};
    Emit([&](Writer& w) {
        w.SetRegs(kSetContextReg, kContextBase, reg::CB_COLOR0_BASE + target, regs_base);
        w.SetRegs(kSetContextReg, kContextBase, reg::CB_COLOR0_SIZE + target, regs_size);
        w.SetRegs(kSetContextReg, kContextBase, reg::CB_COLOR0_INFO + target, regs_info);
    });
}

SNX_HLE("gx2", GX2SetDepthBuffer) {
    const auto* db = hle::ArgPtr<const DepthBuffer>(cpu, 0);
    if (!db) return;
    const Surface& s = db->surface;
    const uint32_t pitch = s.pitch ? uint32_t(s.pitch) : uint32_t(s.width);
    Emit([&](Writer& w) {
        w.SetContextReg(reg::DB_DEPTH_BASE, uint32_t(s.image) >> 8);
        w.SetContextReg(reg::DB_DEPTH_SIZE, GpuState::EncodeSize(pitch, s.height));
        w.SetContextReg(reg::DB_DEPTH_INFO, GpuState::EncodeDepthFormat(s.format));
    });
}

SNX_HLE("gx2", GX2InitColorBufferRegs) {}   // registers are derived from the struct at Set time
SNX_HLE("gx2", GX2InitDepthBufferRegs) {}
SNX_HLE("gx2", GX2InitDepthBufferHiZEnable) {}
SNX_HLE("gx2", GX2CalcColorBufferAuxInfo) {
    if (hle::ArgU32(cpu, 1)) Mem().Write<uint32_t>(hle::ArgU32(cpu, 1), 0);   // no MSAA aux buffer
    if (hle::ArgU32(cpu, 2)) Mem().Write<uint32_t>(hle::ArgU32(cpu, 2), 0x800);
}
SNX_HLE("gx2", GX2CalcDepthBufferHiZInfo) {
    if (hle::ArgU32(cpu, 1)) Mem().Write<uint32_t>(hle::ArgU32(cpu, 1), 0x1000);   // dummy HiZ size
    if (hle::ArgU32(cpu, 2)) Mem().Write<uint32_t>(hle::ArgU32(cpu, 2), 0x800);
}

// void GX2ClearColor(GX2ColorBuffer*, float r, float g, float b, float a)
SNX_HLE("gx2", GX2ClearColor) {
    const uint32_t cb = hle::ArgU32(cpu, 0);
    const uint32_t r = F2U(hle::ArgF32(cpu, 0)), g = F2U(hle::ArgF32(cpu, 1));
    const uint32_t b = F2U(hle::ArgF32(cpu, 2)), a = F2U(hle::ArgF32(cpu, 3));
    Emit([&](Writer& w) { w.Packet3(kHleClearColor, {cb, r, g, b, a}); });
}

// void GX2ClearDepthStencilEx(GX2DepthBuffer*, float depth, uint8 stencil, GX2ClearFlags)
SNX_HLE("gx2", GX2ClearDepthStencilEx) {
    const uint32_t db = hle::ArgU32(cpu, 0);
    const uint32_t depth = F2U(hle::ArgF32(cpu, 0));
    const uint32_t stencil = hle::ArgU32(cpu, 1), flags = hle::ArgU32(cpu, 2);
    Emit([&](Writer& w) { w.Packet3(kHleClearDepthStencil, {db, flags, depth, stencil}); });
}

// void GX2ClearBuffersEx(GX2ColorBuffer*, GX2DepthBuffer*, r, g, b, a, depth, uint8 stencil, flags)
SNX_HLE("gx2", GX2ClearBuffersEx) {
    const uint32_t cb = hle::ArgU32(cpu, 0), db = hle::ArgU32(cpu, 1);
    const uint32_t r = F2U(hle::ArgF32(cpu, 0)), g = F2U(hle::ArgF32(cpu, 1));
    const uint32_t b = F2U(hle::ArgF32(cpu, 2)), a = F2U(hle::ArgF32(cpu, 3));
    const uint32_t depth = F2U(hle::ArgF32(cpu, 4));
    const uint32_t stencil = hle::ArgU32(cpu, 2), flags = hle::ArgU32(cpu, 3);
    Emit([&](Writer& w) {
        w.Packet3(kHleClearColor, {cb, r, g, b, a});
        w.Packet3(kHleClearDepthStencil, {db, flags, depth, stencil});
    });
}

// ===========================================================================
// Viewport / scissor / fixed-function state
// ===========================================================================
// void GX2SetViewport(float x, y, w, h, near, far)
SNX_HLE("gx2", GX2SetViewport) {
    const float x = hle::ArgF32(cpu, 0), y = hle::ArgF32(cpu, 1);
    const float w = hle::ArgF32(cpu, 2), h = hle::ArgF32(cpu, 3);
    const float n = hle::ArgF32(cpu, 4), f = hle::ArgF32(cpu, 5);
    // GX2InitViewportReg: y is scaled by -h/2 (window y grows downwards).
    const uint32_t vp[6] = {F2U(w * 0.5f), F2U(x + w * 0.5f), F2U(h * -0.5f), F2U(y + h * 0.5f),
                            F2U((f - n) * 0.5f), F2U((f + n) * 0.5f)};
    const uint32_t z[2] = {F2U(std::min(n, f)), F2U(std::max(n, f))};
    Emit([&](Writer& wr) {
        wr.SetRegs(kSetContextReg, kContextBase, reg::PA_CL_VPORT_XSCALE, vp);
        wr.SetRegs(kSetContextReg, kContextBase, reg::PA_SC_VPORT_ZMIN_0, z);
    });
}

// void GX2SetScissor(uint32 x, y, w, h)
SNX_HLE("gx2", GX2SetScissor) {
    const uint32_t x = hle::ArgU32(cpu, 0), y = hle::ArgU32(cpu, 1);
    const uint32_t w = hle::ArgU32(cpu, 2), h = hle::ArgU32(cpu, 3);
    const uint32_t regs[2] = {(x & 0x3FFF) | ((y & 0x3FFF) << 16), ((x + w) & 0x3FFF) | (((y + h) & 0x3FFF) << 16)};
    Emit([&](Writer& wr) { wr.SetRegs(kSetContextReg, kContextBase, reg::PA_SC_GENERIC_SCISSOR_TL, regs); });
}

// void GX2SetBlendControl(target, colorSrc, colorDst, colorComb, useAlphaBlend, alphaSrc, alphaDst, alphaComb)
SNX_HLE("gx2", GX2SetBlendControl) {
    const uint32_t target = hle::ArgU32(cpu, 0) & 7;
    uint32_t v = (hle::ArgU32(cpu, 1) & 0x1F) | ((hle::ArgU32(cpu, 3) & 7) << 5) | ((hle::ArgU32(cpu, 2) & 0x1F) << 8);
    if (hle::ArgU32(cpu, 4)) {
        v |= ((hle::ArgU32(cpu, 5) & 0x1F) << 16) | ((hle::ArgU32(cpu, 7) & 7) << 21) |
             ((hle::ArgU32(cpu, 6) & 0x1F) << 24) | (1u << 29);   // SEPARATE_ALPHA_BLEND
    }
    Emit([&](Writer& w) { w.SetContextReg(reg::CB_BLEND0_CONTROL + target, v); });
}

// void GX2SetColorControl(GX2LogicOp, uint8 blendEnableMask, BOOL multiWrite, BOOL colorBufferEnable)
SNX_HLE("gx2", GX2SetColorControl) {
    const uint32_t rop = hle::ArgU32(cpu, 0) & 0xFF;
    const uint32_t blend_mask = hle::ArgU32(cpu, 1) & 0xFF;
    const uint32_t multiwrite = hle::ArgU32(cpu, 2) ? 1u : 0u;
    const uint32_t special_op = hle::ArgU32(cpu, 3) ? 0u : 1u;   // 1 = DISABLE color writes
    const uint32_t v = (multiwrite << 1) | (special_op << 4) | (blend_mask << 8) | (rop << 16);
    Emit([&](Writer& w) { w.SetContextReg(reg::CB_COLOR_CONTROL, v); });
}

// void GX2SetDepthStencilControl(depthTest, depthWrite, depthCompare, stencilTest, backfaceStencil,
//     frontCompare, frontPass, frontZFail, frontFail, backCompare, backPass, backZFail, backFail)
// Args 8+ are passed on the guest stack (r1 + 8 + 4*n): only 8 GPRs are used for arguments.
SNX_HLE("gx2", GX2SetDepthStencilControl) {
    auto stack_arg = [&](int n) { return Mem().Read<uint32_t>(cpu->r[1] + 8 + 4 * n); };
    uint32_t v = 0;
    v |= hle::ArgU32(cpu, 3) ? 1u : 0u;                 // STENCIL_ENABLE
    v |= hle::ArgU32(cpu, 0) ? 2u : 0u;                 // Z_ENABLE
    v |= hle::ArgU32(cpu, 1) ? 4u : 0u;                 // Z_WRITE_ENABLE
    v |= (hle::ArgU32(cpu, 2) & 7) << 4;                // ZFUNC
    v |= hle::ArgU32(cpu, 4) ? (1u << 7) : 0u;          // BACKFACE_ENABLE
    v |= (hle::ArgU32(cpu, 5) & 7) << 8;                // STENCILFUNC
    v |= (hle::ArgU32(cpu, 6) & 7) << 14;               // STENCILZPASS
    v |= (hle::ArgU32(cpu, 7) & 7) << 17;               // STENCILZFAIL
    v |= (stack_arg(0) & 7) << 11;                      // STENCILFAIL
    v |= (stack_arg(1) & 7) << 20;                      // STENCILFUNC_BF
    v |= (stack_arg(2) & 7) << 26;                      // STENCILZPASS_BF
    v |= (stack_arg(3) & 7) << 29;                      // STENCILZFAIL_BF
    v |= (stack_arg(4) & 7) << 23;                      // STENCILFAIL_BF
    Emit([&](Writer& w) { w.SetContextReg(reg::DB_DEPTH_CONTROL, v); });
}

// void GX2SetPolygonControl(frontFace, cullFront, cullBack, polyMode, modeFront, modeBack,
//                           offsetFront, offsetBack, offsetPointLine)
SNX_HLE("gx2", GX2SetPolygonControl) {
    auto stack_arg = [&](int n) { return Mem().Read<uint32_t>(cpu->r[1] + 8 + 4 * n); };
    uint32_t v = 0;
    v |= hle::ArgU32(cpu, 1) ? 1u : 0u;                 // CULL_FRONT
    v |= hle::ArgU32(cpu, 2) ? 2u : 0u;                 // CULL_BACK
    v |= (hle::ArgU32(cpu, 0) & 1) << 2;                // FACE (0 = CCW)
    v |= (hle::ArgU32(cpu, 3) & 1) << 3;                // POLY_MODE
    v |= (hle::ArgU32(cpu, 4) & 7) << 5;                // POLYMODE_FRONT_PTYPE
    v |= (hle::ArgU32(cpu, 5) & 7) << 8;                // POLYMODE_BACK_PTYPE
    v |= (hle::ArgU32(cpu, 6) & 1) << 11;               // POLY_OFFSET_FRONT_ENABLE
    v |= (hle::ArgU32(cpu, 7) & 1) << 12;               // POLY_OFFSET_BACK_ENABLE
    v |= (stack_arg(0) & 1) << 13;                      // POLY_OFFSET_PARA_ENABLE
    Emit([&](Writer& w) { w.SetContextReg(reg::PA_SU_SC_MODE_CNTL, v); });
}

// void GX2SetPolygonControlReg(const GX2PolygonControlReg*) — { u32 pa_su_sc_mode_cntl; }
SNX_HLE("gx2", GX2SetPolygonControlReg) {
    if (!hle::ArgU32(cpu, 0)) return;
    const uint32_t v = Mem().Read<uint32_t>(hle::ArgU32(cpu, 0));
    Emit([&](Writer& w) { w.SetContextReg(reg::PA_SU_SC_MODE_CNTL, v); });
}

SNX_HLE("gx2", GX2SetCullOnlyControl) {
    const uint32_t v = (hle::ArgU32(cpu, 1) ? 1u : 0u) | (hle::ArgU32(cpu, 2) ? 2u : 0u) |
                       ((hle::ArgU32(cpu, 0) & 1) << 2);
    Emit([&](Writer& w) { w.SetContextReg(reg::PA_SU_SC_MODE_CNTL, v); });
}

// void GX2SetDepthOnlyControl(depthTest, depthWrite, depthCompare)
SNX_HLE("gx2", GX2SetDepthOnlyControl) {
    const uint32_t v = (hle::ArgU32(cpu, 0) ? 2u : 0u) | (hle::ArgU32(cpu, 1) ? 4u : 0u) |
                       ((hle::ArgU32(cpu, 2) & 7) << 4);
    Emit([&](Writer& w) { w.SetContextReg(reg::DB_DEPTH_CONTROL, v); });
}

// void GX2SetTargetChannelMasks(t0..t7) — 4-bit RGBA write mask per target
SNX_HLE("gx2", GX2SetTargetChannelMasks) {
    uint32_t v = 0;
    for (int i = 0; i < 8; ++i) v |= (hle::ArgU32(cpu, i) & 0xF) << (i * 4);   // r3..r10
    Emit([&](Writer& w) { w.SetContextReg(reg::CB_TARGET_MASK, v); });
}

// void GX2SetAlphaTest(BOOL enable, GX2CompareFunction func, float ref)
SNX_HLE("gx2", GX2SetAlphaTest) {
    const uint32_t ctl = (hle::ArgU32(cpu, 1) & 7) | (hle::ArgU32(cpu, 0) ? 8u : 0u);
    const uint32_t ref = F2U(hle::ArgF32(cpu, 0));
    Emit([&](Writer& w) {
        w.SetContextReg(reg::SX_ALPHA_TEST_CONTROL, ctl);
        w.SetContextReg(reg::SX_ALPHA_REF, ref);
    });
}

// void GX2SetStencilMask(maskFront, writeMaskFront, refFront, maskBack, writeMaskBack, refBack)
// DB_STENCILREFMASK[_BF]: STENCILREF 7:0, STENCILMASK 15:8, STENCILWRITEMASK 23:16
SNX_HLE("gx2", GX2SetStencilMask) {
    auto pack = [&](int first) {
        return (hle::ArgU32(cpu, first + 2) & 0xFF) | ((hle::ArgU32(cpu, first) & 0xFF) << 8) |
               ((hle::ArgU32(cpu, first + 1) & 0xFF) << 16);
    };
    const uint32_t front = pack(0), back = pack(3);
    Emit([&](Writer& w) {
        w.SetContextReg(reg::DB_STENCILREFMASK, front);
        w.SetContextReg(reg::DB_STENCILREFMASK_BF, back);
    });
}

// void GX2SetAlphaToMask(BOOL enable, GX2AlphaToMaskMode mode)
// DB_ALPHA_TO_MASK: ENABLE bit 0, OFFSET0..3 in 2-bit fields from bit 8. Mode 0 is
// non-dithered (all offsets 2); modes 1-4 rotate one dither pattern by 0/90/180/270°.
SNX_HLE("gx2", GX2SetAlphaToMask) {
    static constexpr uint32_t kDither[4] = {3, 1, 0, 2};
    const uint32_t mode = hle::ArgU32(cpu, 1);
    uint32_t v = hle::ArgU32(cpu, 0) ? 1u : 0u;
    for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t offset = (mode == 0 || mode > 4) ? 2u : kDither[(i + mode - 1) & 3];
        v |= offset << (8 + 2 * i);
    }
    if (mode != 0) v |= 1u << 16;   // OFFSET_ROUND
    Emit([&](Writer& w) { w.SetContextReg(reg::DB_ALPHA_TO_MASK, v); });
}

// void GX2SetBlendConstantColor(float r, g, b, a)
SNX_HLE("gx2", GX2SetBlendConstantColor) {
    const uint32_t c[4] = {F2U(hle::ArgF32(cpu, 0)), F2U(hle::ArgF32(cpu, 1)), F2U(hle::ArgF32(cpu, 2)),
                           F2U(hle::ArgF32(cpu, 3))};
    Emit([&](Writer& w) { w.SetRegs(kSetContextReg, kContextBase, reg::CB_BLEND_RED, c); });
}

// ===========================================================================
// Shaders
// ===========================================================================
// The three setters write the same registers as GX2 (as reproduced by Cemu's
// GX2_Shader.cpp / GX2_shader_legacy.cpp): shader identity — the hashes the
// offline shader cache is keyed by — and the decompiled code's input/output
// linking both depend on them, not just on the program bytes.
namespace {
void SetContextRegs(Writer& w, uint32_t first, std::initializer_list<uint32_t> values) {
    w.SetRegs(kSetContextReg, kContextBase, first, std::span<const uint32_t>(values.begin(), values.size()));
}

/// A shader's program address: its program pointer, or the memory of its
/// GX2RBuffer (pointer in word 3) when that is null (Cemu's GetProgramAddr).
template <typename Shader>
uint32_t ProgramAddr(const Shader& s) {
    return uint32_t(s.program) ? uint32_t(s.program) : uint32_t(s.gx2r_buffer[3]);
}
} // namespace

// void GX2SetVertexShader(const GX2VertexShader*)
// regs: [0] SQ_PGM_RESOURCES_VS, [1] VGT_PRIMITIVEID_EN, [2] SPI_VS_OUT_CONFIG,
// [3] out-id count, [4..13] SPI_VS_OUT_ID_n, [14] PA_CL_VS_OUT_CNTL,
// [16] semantic count, [17..48] SQ_VTX_SEMANTIC_n.
SNX_HLE("gx2", GX2SetVertexShader) {
    const auto* vs = hle::ArgPtr<const VertexShader>(cpu, 0);
    if (!vs) return;
    const uint32_t vs_program = ProgramAddr(*vs);
    NoteProgram(vs_program, vs->size);
    const uint32_t out_ids = std::min<uint32_t>(vs->regs[3], 10);
    const uint32_t semantics = std::min<uint32_t>(vs->regs[16], 32);
    const bool geometry_mode = uint32_t(vs->mode) == 3;   // GX2_SHADER_MODE_GEOMETRY_SHADER
    Emit([&](Writer& w) {
        if (geometry_mode) {   // VS runs as ES; the GS setter owns the VS control registers
            SetContextRegs(w, reg::SQ_PGM_START_ES,
                           {vs_program >> 8, uint32_t(vs->size) >> 3, 0x100000, 0x100000, vs->regs[0]});
            return;
        }
        SetContextRegs(w, reg::SQ_PGM_START_VS,
                       {vs_program >> 8, uint32_t(vs->size) >> 3, 0x100000, 0x100000, vs->regs[0]});
        w.SetContextReg(reg::VGT_PRIMITIVEID_EN, vs->regs[1]);
        w.SetContextReg(reg::SPI_VS_OUT_CONFIG, vs->regs[2]);
        w.SetContextReg(reg::PA_CL_VS_OUT_CNTL, vs->regs[14]);
        uint32_t ids[10];
        for (uint32_t i = 0; i < out_ids; ++i) ids[i] = vs->regs[4 + i];
        if (out_ids) w.SetRegs(kSetContextReg, kContextBase, reg::SPI_VS_OUT_ID_0, std::span<const uint32_t>(ids, out_ids));
        if (vs->has_stream_out) {
            static constexpr uint32_t kStride[4] = {reg::VGT_STRMOUT_VTX_STRIDE_0, reg::VGT_STRMOUT_VTX_STRIDE_1,
                                                    reg::VGT_STRMOUT_VTX_STRIDE_2, reg::VGT_STRMOUT_VTX_STRIDE_3};
            for (uint32_t i = 0; i < 4; ++i) w.SetContextReg(kStride[i], uint32_t(vs->stream_out_stride[i]) >> 2);
        }
        if (semantics) {
            w.SetContextReg(reg::SQ_VTX_SEMANTIC_CLEAR, 0xFFFFFFFFu);
            uint32_t table[32];
            for (uint32_t i = 0; i < semantics; ++i) table[i] = vs->regs[17 + i];
            w.SetRegs(kSetContextReg, kContextBase, reg::SQ_VTX_SEMANTIC_0, std::span<const uint32_t>(table, semantics));
        }
    });
}

// void GX2SetPixelShader(const GX2PixelShader*)
// regs: [0] SQ_PGM_RESOURCES_PS, [1] SQ_PGM_EXPORTS_PS, [2..3] SPI_PS_IN_CONTROL_0/1,
// [4] input count, [5..36] SPI_PS_INPUT_CNTL_n, [37] CB_SHADER_MASK,
// [38] CB_SHADER_CONTROL, [39] DB_SHADER_CONTROL, [40] SPI_INPUT_Z.
SNX_HLE("gx2", GX2SetPixelShader) {
    const auto* ps = hle::ArgPtr<const PixelShader>(cpu, 0);
    if (!ps) return;
    const uint32_t ps_program = ProgramAddr(*ps);
    NoteProgram(ps_program, ps->size);
    const uint32_t inputs = std::min<uint32_t>(ps->regs[4], 32);
    Emit([&](Writer& w) {
        SetContextRegs(w, reg::SQ_PGM_START_PS,
                       {ps_program >> 8, uint32_t(ps->size) >> 3, 0x100000, 0x100000, ps->regs[0]});
        w.SetContextReg(reg::SQ_PGM_EXPORTS_PS, ps->regs[1]);
        SetContextRegs(w, reg::SPI_PS_IN_CONTROL_0, {ps->regs[2], ps->regs[3]});
        uint32_t cntl[32];
        for (uint32_t i = 0; i < inputs; ++i) cntl[i] = ps->regs[5 + i];
        if (inputs) w.SetRegs(kSetContextReg, kContextBase, reg::SPI_PS_INPUT_CNTL_0, std::span<const uint32_t>(cntl, inputs));
        w.SetContextReg(reg::CB_SHADER_MASK, ps->regs[37]);
        w.SetContextReg(reg::CB_SHADER_CONTROL, ps->regs[38]);
        w.SetContextReg(reg::DB_SHADER_CONTROL, ps->regs[39]);
        w.SetContextReg(reg::SPI_INPUT_Z, ps->regs[40]);
    });
}

// void GX2SetFetchShader(const GX2FetchShader*) — program + instance step rates
SNX_HLE("gx2", GX2SetFetchShader) {
    const auto* fs = hle::ArgPtr<const FetchShader>(cpu, 0);
    if (!fs) return;
    Emit([&](Writer& w) {
        SetContextRegs(w, reg::SQ_PGM_START_FS, {uint32_t(fs->program) >> 8, uint32_t(fs->size) >> 3, 0x10000, 0x10000,
                                                 uint32_t(fs->sq_pgm_resources_fs)});
        SetContextRegs(w, reg::VGT_INSTANCE_STEP_RATE_0, {uint32_t(fs->divisors[0]), uint32_t(fs->divisors[1])});
    });
}

SNX_HLE("gx2", GX2SetGeometryShader) {}   // Splatoon: unused at runtime as far as known (verify)

// Register usage queries. Word 0 of every GX2*Shader struct is its
// SQ_PGM_RESOURCES_{VS,PS,GS}: NUM_GPRS 7:0, STACK_SIZE 15:8.
namespace {
uint32_t ShaderResources(const GuestCPU* cpu) {
    const uint32_t shader = hle::ArgU32(cpu, 0);
    return shader ? Mem().Read<uint32_t>(shader) : 0;
}
} // namespace
SNX_HLE("gx2", GX2GetVertexShaderGPRs) { hle::Return(cpu, ShaderResources(cpu) & 0xFF); }
SNX_HLE("gx2", GX2GetVertexShaderStackEntries) { hle::Return(cpu, (ShaderResources(cpu) >> 8) & 0xFF); }
SNX_HLE("gx2", GX2GetPixelShaderGPRs) { hle::Return(cpu, ShaderResources(cpu) & 0xFF); }
SNX_HLE("gx2", GX2GetPixelShaderStackEntries) { hle::Return(cpu, (ShaderResources(cpu) >> 8) & 0xFF); }
SNX_HLE("gx2", GX2GetGeometryShaderGPRs) { hle::Return(cpu, ShaderResources(cpu) & 0xFF); }
SNX_HLE("gx2", GX2GetGeometryShaderStackEntries) { hle::Return(cpu, (ShaderResources(cpu) >> 8) & 0xFF); }

// Geometry-shader ring buffers (ESGS / GSVS) only exist on Latte; the game
// allocates them, so report a plausible size (4 dwords per item x 4096
// items, not bit-exact) and ignore the buffers.
SNX_HLE("gx2", GX2CalcGeometryShaderInputRingBufferSize) {
    const uint32_t size = hle::ArgU32(cpu, 0) * 4 * 0x1000;
    SNX_INFO("gx2", "GS input ring: item %u -> %u bytes", hle::ArgU32(cpu, 0), size);
    hle::Return(cpu, size);
}
SNX_HLE("gx2", GX2CalcGeometryShaderOutputRingBufferSize) {
    const uint32_t size = hle::ArgU32(cpu, 0) * 4 * 0x1000;
    SNX_INFO("gx2", "GS output ring: item %u -> %u bytes", hle::ArgU32(cpu, 0), size);
    hle::Return(cpu, size);
}
SNX_HLE("gx2", GX2SetGeometryShaderInputRingBuffer) {}
SNX_HLE("gx2", GX2SetGeometryShaderOutputRingBuffer) {}
SNX_HLE("gx2", GX2SetShaderModeEx) {}

// uint32 GX2CalcFetchShaderSizeEx(uint32 attribCount, GX2FetchShaderType, GX2TessellationMode)
SNX_HLE("gx2", GX2CalcFetchShaderSizeEx) { hle::Return(cpu, gfx::latte::FetchShaderSize(hle::ArgU32(cpu, 0))); }

// void GX2InitFetchShaderEx(GX2FetchShader*, uint8* buffer, uint32 count, const GX2AttribStream*, type, tess)
SNX_HLE("gx2", GX2InitFetchShaderEx) {
    auto* fs = hle::ArgPtr<FetchShader>(cpu, 0);
    const uint32_t buffer = hle::ArgU32(cpu, 1);
    const uint32_t count = hle::ArgU32(cpu, 2);
    const auto* streams = hle::ArgPtr<const AttribStream>(cpu, 3);
    if (!fs) return;
    // The real program, as GX2 generates it: shader identity (the fetch-shader
    // key) and the decompiled vertex shaders' attribute layout come from it.
    std::memset(static_cast<void*>(fs), 0, sizeof(FetchShader));
    uint32_t divisor_count = 0, divisors[2] = {};
    const uint32_t size = streams ? gfx::latte::BuildFetchShader(Mem().Ptr<uint8_t>(buffer), count,
                                                             hle::ArgPtr<const uint8_t>(cpu, 3), divisor_count, divisors)
                                  : 0;
    fs->type = hle::ArgU32(cpu, 4);
    fs->sq_pgm_resources_fs = gfx::latte::FetchShaderResources();
    fs->size = size;
    fs->program = buffer;
    fs->attrib_count = count;
    fs->num_divisors = divisor_count;
    fs->divisors[0] = divisors[0];
    fs->divisors[1] = divisors[1];

    FetchLayout layout;
    if (streams) layout.streams.assign(streams, streams + count);
    auto& c = Ctx();
    std::lock_guard lock(c.mutex);
    if (c.processor) c.processor->RecordFetchLayout(buffer, std::move(layout));
}

// ===========================================================================
// Buffers, uniforms, textures, samplers
// ===========================================================================
// void GX2SetAttribBuffer(uint32 index, uint32 size, uint32 stride, void* buffer)
SNX_HLE("gx2", GX2SetAttribBuffer) {
    const uint32_t index = hle::ArgU32(cpu, 0) & 15;
    const uint32_t res[1 + kResourceDwords] = {(kResVertexBufferBase + index) * kResourceDwords,
                                               hle::ArgU32(cpu, 3), hle::ArgU32(cpu, 1), hle::ArgU32(cpu, 2),
                                               0, 0, 0, 0};
    Emit([&](Writer& w) { w.Packet3(kSetResource, res); });
}

namespace {
void SetUniformBlock(GuestCPU* cpu, uint32_t stage_base) {
    const uint32_t location = hle::ArgU32(cpu, 0) & 15;
    const uint32_t size = hle::ArgU32(cpu, 1), data = hle::ArgU32(cpu, 2);
    const uint32_t res[1 + kResourceDwords] = {(stage_base + kResUniformOffset + location) * kResourceDwords,
                                               data, size, 0, 0, 0, 0, 0};
    Emit([&](Writer& w) { w.Packet3(kSetResource, res); });
}

void SetUniformReg(GuestCPU* cpu, uint32_t alu_base) {
    const uint32_t offset = hle::ArgU32(cpu, 0), count = hle::ArgU32(cpu, 1);
    const uint8_t* src = hle::ArgPtr<const uint8_t>(cpu, 2);
    if (!src || !count) return;
    Emit([&](Writer& w) {
        w.Dword(Type3(kSetAluConst, count + 1));
        w.Dword(alu_base + offset);
        for (uint32_t i = 0; i < count; ++i) w.Dword(load_be<uint32_t>(src + i * 4));
    });
}

void SetTexture(GuestCPU* cpu, uint32_t stage_base) {
    const uint32_t tex = hle::ArgU32(cpu, 0);
    const uint32_t unit = hle::ArgU32(cpu, 1) & 31;
    if (!tex) return;
    // Real SQ_TEX_RESOURCE words (GX2InitTextureRegs stored most of them in
    // the GX2Texture): shader identity hashes the texture dimension and the
    // decompiled shaders' texture types come from these registers.
    uint32_t res[1 + kResourceDwords];
    res[0] = (stage_base + unit) * kResourceDwords;
    gfx::latte::TextureResourceWords(Mem().Ptr<const uint8_t>(tex), res + 1);
    Emit([&](Writer& w) { w.Packet3(kSetResource, res); });
}

void SetSampler(GuestCPU* cpu, uint32_t sampler_base) {
    const auto* smp = hle::ArgPtr<const Sampler>(cpu, 0);
    const uint32_t unit = hle::ArgU32(cpu, 1) & 31;
    if (!smp) return;
    const uint32_t body[1 + kSamplerDwords] = {(sampler_base + unit) * kSamplerDwords, smp->regs[0], smp->regs[1],
                                               smp->regs[2]};
    Emit([&](Writer& w) { w.Packet3(kSetSampler, body); });
}
} // namespace

SNX_HLE("gx2", GX2SetVertexUniformBlock) { SetUniformBlock(cpu, kResVsBase); }
SNX_HLE("gx2", GX2SetPixelUniformBlock) { SetUniformBlock(cpu, kResPsBase); }
SNX_HLE("gx2", GX2SetGeometryUniformBlock) { SetUniformBlock(cpu, kResGsBase); }
SNX_HLE("gx2", GX2SetVertexUniformReg) { SetUniformReg(cpu, kAluConstVsBase); }
SNX_HLE("gx2", GX2SetPixelUniformReg) { SetUniformReg(cpu, kAluConstPsBase); }
SNX_HLE("gx2", GX2SetPixelTexture) { SetTexture(cpu, kResPsBase); }
SNX_HLE("gx2", GX2SetVertexTexture) { SetTexture(cpu, kResVsBase); }
SNX_HLE("gx2", GX2SetGeometryTexture) { SetTexture(cpu, kResGsBase); }
SNX_HLE("gx2", GX2SetPixelSampler) { SetSampler(cpu, kSamplerPsBase); }
SNX_HLE("gx2", GX2SetVertexSampler) { SetSampler(cpu, kSamplerVsBase); }
SNX_HLE("gx2", GX2SetGeometrySampler) { SetSampler(cpu, kSamplerGsBase); }
// void GX2InitTextureRegs(GX2Texture*) — compute the texture's register words
SNX_HLE("gx2", GX2InitTextureRegs) {
    if (const uint32_t tex = hle::ArgU32(cpu, 0)) gfx::latte::InitTextureRegs(Mem().Ptr<uint8_t>(tex));
}

// --- Sampler words (SQ_TEX_SAMPLER_WORD0..2) -----------------------------------
// The draw path reads these registers as GX2 builds them (field layout:
// Cemu's LatteReg.h; defaults and rounding as GX2/Cemu's GX2_Texture.cpp).
// WORD0: [2:0] CLAMP_X [5:3] CLAMP_Y [8:6] CLAMP_Z [11:9] XY_MAG_FILTER
//        [14:12] XY_MIN_FILTER [16:15] Z_FILTER [18:17] MIP_FILTER
//        [21:19] MAX_ANISO_RATIO [23:22] BORDER_COLOR_TYPE [25] TEX_ARRAY_OVERRIDE
//        [28:26] DEPTH_COMPARE_FUNCTION
// WORD1: [9:0] MIN_LOD [19:10] MAX_LOD [31:20] LOD_BIAS (signed, 6 fraction bits)
// WORD2: [31] TYPE
namespace {
void PatchWord(Sampler* s, int word, uint32_t shift, uint32_t bits, uint32_t value) {
    if (!s) return;
    const uint32_t mask = ((1u << bits) - 1) << shift;
    s->regs[word] = (uint32_t(s->regs[word]) & ~mask) | ((value << shift) & mask);
}
} // namespace

// void GX2InitSampler(GX2Sampler*, GX2TexClampMode, GX2TexXYFilterMode)
SNX_HLE("gx2", GX2InitSampler) {
    auto* s = hle::ArgPtr<Sampler>(cpu, 0);
    if (!s) return;
    const uint32_t clamp = hle::ArgU32(cpu, 1) & 7, filter = hle::ArgU32(cpu, 2) & 7;
    // Z and mip filters POINT, TEX_ARRAY_OVERRIDE; LOD 0..MAX; sampler TYPE 1.
    s->regs[0] = clamp | (clamp << 3) | (clamp << 6) | (filter << 9) | (filter << 12) | (1u << 15) | (1u << 17) |
                 (1u << 25);
    s->regs[1] = 0x3FFu << 10;
    s->regs[2] = 1u << 31;
}
SNX_HLE("gx2", GX2InitSamplerClamping) {
    auto* s = hle::ArgPtr<Sampler>(cpu, 0);
    PatchWord(s, 0, 0, 3, hle::ArgU32(cpu, 1));
    PatchWord(s, 0, 3, 3, hle::ArgU32(cpu, 2));
    PatchWord(s, 0, 6, 3, hle::ArgU32(cpu, 3));
}
// void GX2InitSamplerXYFilter(GX2Sampler*, mag, min, GX2TexAnisoRatio)
SNX_HLE("gx2", GX2InitSamplerXYFilter) {
    auto* s = hle::ArgPtr<Sampler>(cpu, 0);
    uint32_t mag = hle::ArgU32(cpu, 1) & 7, min = hle::ArgU32(cpu, 2) & 7;
    const uint32_t aniso = hle::ArgU32(cpu, 3) & 7;
    if (aniso) {   // POINT/BILINEAR -> ANISO_POINT/ANISO_BILINEAR
        mag = mag == 0 ? 4 : 5;
        min = min == 0 ? 4 : 5;
    }
    PatchWord(s, 0, 9, 3, mag);
    PatchWord(s, 0, 12, 3, min);
    PatchWord(s, 0, 19, 3, aniso);
}
SNX_HLE("gx2", GX2InitSamplerZMFilter) {
    auto* s = hle::ArgPtr<Sampler>(cpu, 0);
    PatchWord(s, 0, 15, 2, hle::ArgU32(cpu, 1));
    PatchWord(s, 0, 17, 2, hle::ArgU32(cpu, 2));
}
SNX_HLE("gx2", GX2InitSamplerBorderType) { PatchWord(hle::ArgPtr<Sampler>(cpu, 0), 0, 22, 2, hle::ArgU32(cpu, 1)); }
SNX_HLE("gx2", GX2InitSamplerDepthCompare) { PatchWord(hle::ArgPtr<Sampler>(cpu, 0), 0, 26, 3, hle::ArgU32(cpu, 1)); }
// void GX2InitSamplerLOD(GX2Sampler*, float minLod, float maxLod, float lodBias)
SNX_HLE("gx2", GX2InitSamplerLOD) {
    auto* s = hle::ArgPtr<Sampler>(cpu, 0);
    const float min_lod = std::max(hle::ArgF32(cpu, 0), 0.0f), max_lod = std::min(hle::ArgF32(cpu, 1), 16.0f);
    const auto fixed = [](float v) { return int32_t(std::floor(v * 64.0f)); };
    PatchWord(s, 1, 0, 10, uint32_t(std::clamp(fixed(min_lod), 0, 1023)));
    PatchWord(s, 1, 10, 10, uint32_t(std::clamp(fixed(max_lod), 0, 1023)));
    PatchWord(s, 1, 20, 12, uint32_t(std::clamp(fixed(hle::ArgF32(cpu, 2)), -2048, 2047)) & 0xFFF);
}

// ===========================================================================
// Draws
// ===========================================================================
// void GX2DrawEx(GX2PrimitiveMode, uint32 count, uint32 firstVertex, uint32 numInstances)
SNX_HLE("gx2", GX2DrawEx) {
    const uint32_t mode = hle::ArgU32(cpu, 0), count = hle::ArgU32(cpu, 1);
    const uint32_t first = hle::ArgU32(cpu, 2), instances = hle::ArgU32(cpu, 3);
    Emit([&](Writer& w) {
        w.SetConfigReg(reg::VGT_PRIMITIVE_TYPE, mode);
        const uint32_t base[2] = {reg::SQ_VTX_BASE_VTX_LOC - kCtlConstBase, first};
        w.Packet3(kSetCtlConst, base);
        w.Packet3(kNumInstances, {instances});
        w.Packet3(kDrawIndexAuto, {count, 2 /* DI_SRC_SEL_AUTO_INDEX */});
    });
}

namespace {
void DrawIndexed(GuestCPU* cpu, uint32_t base_instance) {
    const uint32_t mode = hle::ArgU32(cpu, 0), count = hle::ArgU32(cpu, 1);
    const uint32_t index_type = hle::ArgU32(cpu, 2), indices = hle::ArgU32(cpu, 3);
    const uint32_t first = hle::ArgU32(cpu, 4), instances = hle::ArgU32(cpu, 5);
    // GX2IndexType: bit0 = 32-bit, value >= 4 = big-endian (needs swapping).
    const uint32_t vgt_index_type = (index_type & 1) | (index_type >= 4 ? (index_type & 1 ? 2u : 1u) << 2 : 0u);
    Emit([&](Writer& w) {
        w.SetConfigReg(reg::VGT_PRIMITIVE_TYPE, mode);
        const uint32_t base[3] = {reg::SQ_VTX_BASE_VTX_LOC - kCtlConstBase, first, base_instance};
        w.Packet3(kSetCtlConst, base);
        w.Packet3(kIndexType, {vgt_index_type});
        w.Packet3(kNumInstances, {instances});
        w.Packet3(kDrawIndex2, {0xFFFFFFFFu, indices, 0, count, 0 /* DI_SRC_SEL_DMA */});
    });
}
} // namespace

// void GX2DrawIndexedEx(mode, count, GX2IndexType, const void* indices, firstVertex, numInstances)
SNX_HLE("gx2", GX2DrawIndexedEx) { DrawIndexed(cpu, 0); }
SNX_HLE("gx2", GX2DrawIndexedEx2) { DrawIndexed(cpu, hle::ArgU32(cpu, 6)); }

SNX_HLE("gx2", GX2SetPrimitiveRestartIndex) {}   // TODO: VGT_MULTI_PRIM_IB_RESET_INDX

// ===========================================================================
// Display lists
// ===========================================================================
// void GX2BeginDisplayListEx(void* list, uint32 bytes, BOOL profiling)
SNX_HLE("gx2", GX2BeginDisplayListEx) {
    ListWriter().BeginGuestList(hle::ArgPtr<uint8_t>(cpu, 0), hle::ArgU32(cpu, 0), hle::ArgU32(cpu, 1));
}
SNX_HLE("gx2", GX2BeginDisplayList) {
    ListWriter().BeginGuestList(hle::ArgPtr<uint8_t>(cpu, 0), hle::ArgU32(cpu, 0), hle::ArgU32(cpu, 1));
}

// uint32 GX2EndDisplayList(void* list) -> bytes used
SNX_HLE("gx2", GX2EndDisplayList) { hle::Return(cpu, ListWriter().EndGuestList()); }

// BOOL GX2GetCurrentDisplayList(void** list, uint32* size)
SNX_HLE("gx2", GX2GetCurrentDisplayList) {
    const Writer& list = ListWriter();
    if (!list.InGuestList()) {
        hle::Return(cpu, 0);
        return;
    }
    if (hle::ArgU32(cpu, 0)) Mem().Write<uint32_t>(hle::ArgU32(cpu, 0), list.GuestListAddr());
    if (hle::ArgU32(cpu, 1)) Mem().Write<uint32_t>(hle::ArgU32(cpu, 1), list.GuestListSize());
    hle::Return(cpu, 1);
}

// void GX2CallDisplayList(const void* list, uint32 bytes)
SNX_HLE("gx2", GX2CallDisplayList) {
    const uint32_t addr = hle::ArgU32(cpu, 0), bytes = hle::ArgU32(cpu, 1);
    Emit([&](Writer& w) { w.Packet3(kIndirectBufferPriv, {addr, 0, bytes / 4}); });
}
SNX_HLE("gx2", GX2DirectCallDisplayList) {
    const uint32_t addr = hle::ArgU32(cpu, 0), bytes = hle::ArgU32(cpu, 1);
    Emit([&](Writer& w) { w.Packet3(kIndirectBufferPriv, {addr, 0, bytes / 4}); });
}

// void GX2CopyDisplayList(const void* list, uint32 bytes) — inline copy into the current target
SNX_HLE("gx2", GX2CopyDisplayList) {
    const void* src = hle::ArgPtr<const void>(cpu, 0);
    const uint32_t bytes = hle::ArgU32(cpu, 1);
    if (src) Emit([&](Writer& w) { w.Raw(src, bytes); });
}

// void GX2PatchDisplayList(void* list, GX2PatchShaderType, uint32 byteOffset, void* shader)
// `byteOffset` is the header of the SET_CONTEXT_REG packet that starts with
// the shader-start register: the value to replace is two dwords further
// (header, register offset, value; Cemu's GX2_Command.cpp).
// (The game records its model display lists before the shader programs are
// placed and patches them in afterwards.)
SNX_HLE("gx2", GX2PatchDisplayList) {
    const uint32_t list = hle::ArgU32(cpu, 0), type = hle::ArgU32(cpu, 1);
    const uint32_t offset = hle::ArgU32(cpu, 2);
    uint32_t program = 0, size = 0;
    switch (type) {
    case 1:
        if (const auto* fs = hle::ArgPtr<const FetchShader>(cpu, 3)) program = fs->program, size = fs->size;
        break;
    case 2:
        if (const auto* vs = hle::ArgPtr<const VertexShader>(cpu, 3)) program = ProgramAddr(*vs), size = vs->size;
        break;
    case 5:
        if (const auto* ps = hle::ArgPtr<const PixelShader>(cpu, 3)) program = ProgramAddr(*ps), size = ps->size;
        break;
    default:   // 3 = geometry copy shader, 4 = geometry shader: not translated yet
        SNX_WARN("gx2", "GX2PatchDisplayList: unsupported patch type %u", type);
        return;
    }
    if (!list) return;
    NoteProgram(program, size);
    Mem().Write<uint32_t>(list + (offset & ~3u) + 8, program >> 8);
}

// --- Context states (GX2ContextState) -------------------------------------------
// GX2 keeps whole register sets in context states: CONTEXT_CONTROL turns on
// register shadowing and IT_LOAD_* loads a state's shadow areas, so every
// later register write is mirrored into the current state and switching
// states restores textures, samplers, render state and constants (the PM4
// processor implements both). Packets as Cemu's GX2_ContextState.cpp.
namespace {
void EmitDwords(const uint32_t* dwords, uint32_t count) {
    Emit([&](Writer& w) {
        for (uint32_t i = 0; i < count; ++i) w.Dword(dwords[i]);
    });
}

// GX2SetDefaultState (Cemu's GX2_ContextState.cpp values).
void SetDefaultState() {
    Emit([](Writer& w) {
        w.SetContextReg(reg::PA_CL_VTE_CNTL, 0x43F);
        w.SetContextReg(reg::DB_DEPTH_CONTROL, (1u << 4) | 0x6);   // LESS, test + write, no stencil
        w.SetContextReg(reg::SX_ALPHA_TEST_CONTROL, 1);            // disabled, LESS
        w.SetContextReg(reg::SX_ALPHA_REF, 0);
        w.SetContextReg(reg::PA_SU_SC_MODE_CNTL, 0);
        const uint32_t poly_offset[4] = {0, 0, 0, 0};
        w.SetRegs(kSetContextReg, kContextBase, reg::PA_SU_POLY_OFFSET_FRONT_SCALE, poly_offset);
        w.SetContextReg(reg::PA_SU_POLY_OFFSET_CLAMP, 0);
        w.SetContextReg(reg::CB_TARGET_MASK, 0xFFFFFFFFu);
        const uint32_t blend_const[4] = {0, 0, 0, 0};
        w.SetRegs(kSetContextReg, kContextBase, reg::CB_BLEND_RED, blend_const);
        w.SetContextReg(reg::PA_SU_POINT_SIZE, (8u << 16) | 8u);   // 1.0 x 1.0
        w.SetContextReg(reg::CB_COLOR_CONTROL, 0xCCu << 16);       // ROP3 copy, no blending, writes on
        w.SetContextReg(reg::PA_CL_CLIP_CNTL, 1u << 24);           // rasterizer + z clip on, no HalfZ
        w.SetContextReg(reg::DB_DEPTH_CLEAR, F2U(1.0f));
    });
}
} // namespace

// void GX2SetupContextStateEx(GX2ContextState*, BOOL profiling)
SNX_HLE("gx2", GX2SetupContextStateEx) {
    const uint32_t state = hle::ArgU32(cpu, 0);
    if (!state) return;
    std::memset(Mem().Ptr<uint8_t>(state), 0, gfx::latte::kContextStateSize);
    Mem().Write<uint32_t>(state + 0x9800, hle::ArgU32(cpu, 1) & 1);
    uint32_t restore[gfx::latte::kContextStateLoadDLCapacity / 4];
    const uint32_t n = gfx::latte::BuildContextStateRestore(state, restore);
    EmitDwords(restore, n);   // all shadowed registers start at zero, as on GX2
    SetDefaultState();        // ...and are then set to the defaults, mirrored into the state
    // The restore packets also live in the state as a display list
    // (GX2GetContextStateDisplayList).
    for (uint32_t i = 0; i < n; ++i)
        Mem().Write<uint32_t>(state + gfx::latte::kContextStateLoadDLOffset + i * 4, restore[i]);
    Mem().Write<uint32_t>(state + gfx::latte::kContextStateLoadDLSizeOffset, n * 4);
}

// void GX2SetContextState(GX2ContextState*): NULL disables shadowing.
SNX_HLE("gx2", GX2SetContextState) {
    const uint32_t state = hle::ArgU32(cpu, 0);
    if (!state) {
        const uint32_t off[3] = {Type3(kContextControl, 2), 0x80000000u, 0x80000000u};
        EmitDwords(off, 3);
        return;
    }
    uint32_t restore[gfx::latte::kContextStateLoadDLCapacity / 4];
    EmitDwords(restore, gfx::latte::BuildContextStateRestore(state, restore));
}

// void GX2GetContextStateDisplayList(GX2ContextState*, void** list, uint32* size)
SNX_HLE("gx2", GX2GetContextStateDisplayList) {
    const uint32_t state = hle::ArgU32(cpu, 0);
    if (hle::ArgU32(cpu, 1)) Mem().Write<uint32_t>(hle::ArgU32(cpu, 1), state ? state + gfx::latte::kContextStateLoadDLOffset : 0);
    if (hle::ArgU32(cpu, 2))
        Mem().Write<uint32_t>(hle::ArgU32(cpu, 2), state ? Mem().Read<uint32_t>(state + gfx::latte::kContextStateLoadDLSizeOffset) : 0);
}

SNX_HLE("gx2", GX2SetDefaultState) { SetDefaultState(); }

// ===========================================================================
// Cache invalidation: the only signal we get that the CPU changed GPU data
// ===========================================================================
// void GX2Invalidate(GX2InvalidateMode, void* buffer, uint32 size)
SNX_HLE("gx2", GX2Invalidate) {
    const uint32_t mode = hle::ArgU32(cpu, 0), addr = hle::ArgU32(cpu, 1), size = hle::ArgU32(cpu, 2);
    Emit([&](Writer& w) { w.Packet3(kHleInvalidate, {mode, addr, size}); });
}

// --- Misc --------------------------------------------------------------------
SNX_HLE("gx2", GX2SetAAMode) {}
// void GX2SetSurfaceSwizzle(GX2Surface*, uint32 swizzle): bits 8.. of the
// surface swizzle word (GX2 does not mask the value).
SNX_HLE("gx2", GX2SetSurfaceSwizzle) {
    auto* s = hle::ArgPtr<Surface>(cpu, 0);
    if (!s) return;
    s->swizzle = (uint32_t(s->swizzle) & ~0xFF00u) | (hle::ArgU32(cpu, 1) << 8);
}
SNX_HLE("gx2", GX2DebugTagUserString) {}
SNX_HLE("gx2", GX2DebugTagUserStringVA) {}
SNX_HLE("gx2", GX2SetSpecialState) {}
namespace {
// PA_CL_CLIP_CNTL as GX2SetRasterizerClipControlEx writes it. HalfZ
// (DX_CLIP_SPACE_DEF) is part of the vertex shader identity.
void SetClipControl(bool rasterizer, bool z_clip, bool half_z) {
    const uint32_t v = (z_clip ? 0 : (3u << 26)) | (rasterizer ? 0 : (1u << 22)) | (half_z ? (1u << 19) : 0) | (1u << 24);
    Emit([&](Writer& w) { w.SetContextReg(reg::PA_CL_CLIP_CNTL, v); });
}
} // namespace

// --- Pre-built register state (GX2Set*Reg) -----------------------------------
// Splatoon builds these structs itself (it imports no GX2Init*Reg): the words
// are Latte register values, written as GX2 does (Cemu's GX2_State.cpp).
namespace {
uint32_t RegWord(GuestCPU* cpu, uint32_t offset) { return load_be<uint32_t>(hle::ArgPtr<const uint8_t>(cpu, 0) + offset); }
} // namespace
// GX2ColorControlReg { CB_COLOR_CONTROL }
SNX_HLE("gx2", GX2SetColorControlReg) {
    const uint32_t v = RegWord(cpu, 0);
    Emit([&](Writer& w) { w.SetContextReg(reg::CB_COLOR_CONTROL, v); });
}
// GX2BlendControlReg { u32 target, CB_BLENDn_CONTROL }
SNX_HLE("gx2", GX2SetBlendControlReg) {
    const uint32_t target = RegWord(cpu, 0) & 7, v = RegWord(cpu, 4);
    Emit([&](Writer& w) { w.SetContextReg(reg::CB_BLEND0_CONTROL + target, v); });
}
// GX2DepthStencilControlReg { DB_DEPTH_CONTROL }
SNX_HLE("gx2", GX2SetDepthStencilControlReg) {
    const uint32_t v = RegWord(cpu, 0);
    Emit([&](Writer& w) { w.SetContextReg(reg::DB_DEPTH_CONTROL, v); });
}
// GX2AlphaTestReg { SX_ALPHA_TEST_CONTROL, SX_ALPHA_REF }
SNX_HLE("gx2", GX2SetAlphaTestReg) {
    const uint32_t control = RegWord(cpu, 0), ref = RegWord(cpu, 4);
    Emit([&](Writer& w) {
        w.SetContextReg(reg::SX_ALPHA_TEST_CONTROL, control);
        w.SetContextReg(reg::SX_ALPHA_REF, ref);
    });
}
// GX2PolygonOffsetReg { FRONT_SCALE, FRONT_OFFSET, BACK_SCALE, BACK_OFFSET, CLAMP }
SNX_HLE("gx2", GX2SetPolygonOffsetReg) {
    const uint32_t v[4] = {RegWord(cpu, 0), RegWord(cpu, 4), RegWord(cpu, 8), RegWord(cpu, 12)};
    const uint32_t clamp = RegWord(cpu, 16);
    Emit([&](Writer& w) {
        w.SetRegs(kSetContextReg, kContextBase, reg::PA_SU_POLY_OFFSET_FRONT_SCALE, v);
        w.SetContextReg(reg::PA_SU_POLY_OFFSET_CLAMP, clamp);
    });
}
// GX2StencilMaskReg { DB_STENCILREFMASK, DB_STENCILREFMASK_BF }
SNX_HLE("gx2", GX2SetStencilMaskReg) {
    const uint32_t front = RegWord(cpu, 0), back = RegWord(cpu, 4);
    Emit([&](Writer& w) {
        w.SetContextReg(reg::DB_STENCILREFMASK, front);
        w.SetContextReg(reg::DB_STENCILREFMASK_BF, back);
    });
}
// GX2TargetChannelMaskReg { CB_TARGET_MASK }
SNX_HLE("gx2", GX2SetTargetChannelMasksReg) {
    const uint32_t v = RegWord(cpu, 0);
    Emit([&](Writer& w) { w.SetContextReg(reg::CB_TARGET_MASK, v); });
}
// GX2BlendConstantColorReg { CB_BLEND_RED, GREEN, BLUE, ALPHA }
SNX_HLE("gx2", GX2SetBlendConstantColorReg) {
    const uint32_t v[4] = {RegWord(cpu, 0), RegWord(cpu, 4), RegWord(cpu, 8), RegWord(cpu, 12)};
    Emit([&](Writer& w) { w.SetRegs(kSetContextReg, kContextBase, reg::CB_BLEND_RED, v); });
}
// void GX2SetClearDepthStencil(GX2DepthBuffer*, float depth, uint8 stencil): the
// values GX2ClearBuffers* use later live in the depth buffer struct.
SNX_HLE("gx2", GX2SetClearDepthStencil) {
    auto* db = hle::ArgPtr<DepthBuffer>(cpu, 0);
    if (!db) return;
    db->depth_clear = hle::ArgF32(cpu, 0);
    db->stencil_clear = hle::ArgU32(cpu, 1) & 0xFF;
}

// void GX2CopySurface(GX2Surface* src, uint32 srcMip, uint32 srcSlice, GX2Surface* dst, uint32 dstMip, uint32 dstSlice)
SNX_HLE("gx2", GX2CopySurface) {
    const uint32_t body[6] = {hle::ArgU32(cpu, 0), hle::ArgU32(cpu, 1), hle::ArgU32(cpu, 2),
                              hle::ArgU32(cpu, 3), hle::ArgU32(cpu, 4), hle::ArgU32(cpu, 5)};
    Emit([&](Writer& w) { w.Packet3(kHleCopySurface, body); });
}

// void GX2ConvertDepthBufferToTextureSurface(GX2DepthBuffer*, GX2Surface* dst, uint32 mip, uint32 slice):
// a copy of the depth buffer's view (Cemu: GX2_Surface_Copy.cpp); nothing to
// do when the texture aliases the depth buffer itself.
SNX_HLE("gx2", GX2ConvertDepthBufferToTextureSurface) {
    const uint32_t db = hle::ArgU32(cpu, 0), dst = hle::ArgU32(cpu, 1);
    const auto* depth = hle::ArgPtr<const DepthBuffer>(cpu, 0);
    const auto* surface = hle::ArgPtr<const Surface>(cpu, 1);
    if (!depth || !surface || uint32_t(depth->surface.image) == uint32_t(surface->image)) return;
    const uint32_t slices = std::max(1u, uint32_t(depth->view_num_slices));
    for (uint32_t i = 0; i < slices; ++i) {
        const uint32_t body[6] = {db, uint32_t(depth->view_mip), uint32_t(depth->view_first_slice) + i, dst,
                                  hle::ArgU32(cpu, 2), hle::ArgU32(cpu, 3) + i};
        Emit([&](Writer& w) { w.Packet3(kHleCopySurface, body); });
    }
}

SNX_HLE("gx2", GX2SetRasterizerClipControl) { SetClipControl(hle::ArgU32(cpu, 0), hle::ArgU32(cpu, 1), false); }
SNX_HLE("gx2", GX2SetRasterizerClipControlHalfZ) {
    SetClipControl(hle::ArgU32(cpu, 0), hle::ArgU32(cpu, 1), hle::ArgU32(cpu, 2));
}
SNX_HLE("gx2", GX2SetRasterizerClipControlEx) {
    SetClipControl(hle::ArgU32(cpu, 0), hle::ArgU32(cpu, 1), hle::ArgU32(cpu, 2));
}
SNX_HLE("gx2", GX2SetLineWidth) {}
// void GX2SetPointSize(float width, float height): 12.4 fixed point
SNX_HLE("gx2", GX2SetPointSize) {
    const uint32_t v = (uint32_t(hle::ArgF32(cpu, 1) * 8.0f) & 0xFFFF) | (uint32_t(hle::ArgF32(cpu, 0) * 8.0f) << 16);
    Emit([&](Writer& w) { w.SetContextReg(reg::PA_SU_POINT_SIZE, v); });
}
SNX_HLE("gx2", GX2GPUTimeToCPUTime) { hle::Return64(cpu, hle::ArgU64(cpu, 0)); }
SNX_HLE("gx2", GX2QueryBegin) {}
SNX_HLE("gx2", GX2QueryEnd) {}
// BOOL GX2QueryGetOcclusionResult(GX2QueryData*, uint64* result): report "visible"
SNX_HLE("gx2", GX2QueryGetOcclusionResult) {
    if (hle::ArgU32(cpu, 1)) Mem().Write<uint64_t>(hle::ArgU32(cpu, 1), 1000);
    hle::Return(cpu, 1);
}

// void GX2CalcSurfaceSizeAndAlignment(GX2Surface*)
// GX2's own computation (AddrLib, via gfx/latte): the game allocates exactly
// what this reports, and the texture path detiles with the same tile mode and
// swizzle (the swizzle stop level written here decides whether
// GX2Set*Texture folds the bank/pipe swizzle into the address).
SNX_HLE("gx2", GX2CalcSurfaceSizeAndAlignment) {
    auto* s = hle::ArgPtr<Surface>(cpu, 0);
    if (!s) return;
    gfx::latte::CalcSurfaceSizeAndAlignment(reinterpret_cast<uint8_t*>(s));

    // Bring-up: the game allocates these sizes from its own heaps — log the
    // big ones and a running total.
    static std::atomic<uint64_t> total{0};
    const uint64_t bytes = uint64_t(s->image_size) + s->mipmap_size;
    const uint64_t sum = total.fetch_add(bytes) + bytes;
    static std::atomic<uint32_t> logged{0};
    if (bytes >= 0x100000 && logged.fetch_add(1) < 64)
        SNX_INFO("gx2", "surface %ux%ux%u fmt 0x%x tile %u mips %u -> %u + %u bytes (total %llu KiB, lr=0x%08x)",
                 uint32_t(s->width), uint32_t(s->height), uint32_t(s->depth), uint32_t(s->format),
                 uint32_t(s->tile_mode), uint32_t(s->mip_levels), uint32_t(s->image_size), uint32_t(s->mipmap_size),
                 static_cast<unsigned long long>(sum >> 10), cpu->lr);
}

} // namespace splatnx::gx2
