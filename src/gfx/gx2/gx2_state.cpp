// SPDX-License-Identifier: MIT
#include "gfx/gx2/gx2_state.h"

#include "common/log.h"
#include "os/memory/guest_memory.h"

#include <algorithm>
#include <bit>
#include <cstring>

namespace splatnx::gx2 {

using namespace pm4;

namespace {

// R7xx CB_COLOR*_INFO number types vs GX2 format "class" nibble (bits 8..11).
//   GX2:  0 UNORM, 1 UINT, 2 SNORM, 3 SINT, 4 SRGB, 8 FLOAT
//   R7xx: 0 UNORM, 1 SNORM, 4 UINT, 5 SINT, 6 SRGB, 7 FLOAT
constexpr uint32_t kGx2ToNumberType[16] = {0, 4, 1, 5, 6, 0, 0, 0, 7, 0, 0, 0, 0, 0, 0, 0};
constexpr uint32_t kNumberTypeToGx2[8] = {0, 2, 0, 0, 1, 3, 4, 8};

std::span<const uint32_t> Words(std::span<const uint32_t> be, size_t off, size_t n) {
    return be.subspan(off, n);
}

uint32_t W(std::span<const uint32_t> body, size_t i) { return from_be(body[i]); }

} // namespace

// ---------------------------------------------------------------------------
// GpuState
// ---------------------------------------------------------------------------
GpuState::GpuState() : regs_(0x10000, 0) {}

float GpuState::RegF(uint32_t index) const { return std::bit_cast<float>(Reg(index)); }

uint32_t GpuState::EncodeColorInfo(uint32_t gx2_format, TileMode tile) {
    // [1:0] ENDIAN (0: none — guest surfaces are GPU-native), [7:2] FORMAT,
    // [11:8] ARRAY_MODE (tile mode), [14:12] NUMBER_TYPE
    return ((gx2_format & 0x3F) << 2) | ((uint32_t(tile) & 0xF) << 8) |
           (kGx2ToNumberType[(gx2_format >> 8) & 0xF] << 12);
}

uint32_t GpuState::EncodeSize(uint32_t pitch, uint32_t height) {
    // [9:0] PITCH_TILE_MAX = pitch/8 - 1, [29:10] SLICE_TILE_MAX = pitch*height/64 - 1
    // Tiles are 8x8: tiny surfaces (4x4 mips) still take one tile row.
    const uint32_t pitch_tile_max = (std::max(pitch, 8u) / 8) - 1;
    const uint32_t slice_tile_max = (std::max(pitch, 8u) * ((std::max(height, 1u) + 7) & ~7u) / 64) - 1;
    return (pitch_tile_max & 0x3FF) | ((slice_tile_max & 0xFFFFF) << 10);
}

// DB FORMAT: 1 DEPTH_16, 3 DEPTH_8_24, 5 DEPTH_8_24_FLOAT, 6 DEPTH_32_FLOAT,
// 7 DEPTH_X24_8_32_FLOAT; GX2: UNORM_D16, UNORM_D24_S8, FLOAT_D24_S8,
// FLOAT_D32, FLOAT_D32_UINT_S8_X24.
uint32_t GpuState::EncodeDepthFormat(uint32_t gx2_format) {
    switch (gx2_format) {
    case 0x005: return 1;
    case 0x811: return 5;
    case 0x80E: return 6;
    case 0x81C: return 7;
    default: return 3;
    }
}

uint32_t GpuState::DecodeDepthFormat(uint32_t db_format) {
    switch (db_format) {
    case 1: return 0x005;
    case 5: return 0x811;
    case 6: return 0x80E;
    case 7: return 0x81C;
    default: return 0x011;
    }
}

ColorTarget GpuState::DecodeColorTarget(uint32_t index) const {
    ColorTarget t;
    const uint32_t base = Reg(reg::CB_COLOR0_BASE + index);
    const uint32_t size = Reg(reg::CB_COLOR0_SIZE + index);
    const uint32_t info = Reg(reg::CB_COLOR0_INFO + index);
    const uint32_t mask = (Reg(reg::CB_TARGET_MASK) >> (index * 4)) & 0xF;
    t.base = base << 8;
    t.pitch = ((size & 0x3FF) + 1) * 8;
    t.height = (((size >> 10) & 0xFFFFF) + 1) * 64 / t.pitch;
    t.format = ((info >> 2) & 0x3F) | (kNumberTypeToGx2[(info >> 12) & 7] << 8);
    t.enabled = base != 0 && mask != 0;
    return t;
}

DepthTarget GpuState::DecodeDepthTarget() const {
    DepthTarget t;
    const uint32_t base = Reg(reg::DB_DEPTH_BASE);
    const uint32_t size = Reg(reg::DB_DEPTH_SIZE);
    const uint32_t info = Reg(reg::DB_DEPTH_INFO);
    t.base = base << 8;
    t.pitch = ((size & 0x3FF) + 1) * 8;
    t.height = (((size >> 10) & 0xFFFFF) + 1) * 64 / t.pitch;
    t.format = DecodeDepthFormat(info & 0x7);   // GX2 surface format
    t.enabled = base != 0 && (Reg(reg::DB_DEPTH_CONTROL) & 0x7) != 0;
    return t;
}

Viewport GpuState::DecodeViewport() const {
    // Latte viewport transform: win = ndc * SCALE + OFFSET, window y growing
    // downwards (GX2 writes YSCALE = -height/2). The deko3d device keeps its
    // default upper-left origin, which maps ndc +1 to the top edge (v.y), so a
    // positive height reproduces the transform: y = YOFFSET + YSCALE.
    const float xs = RegF(reg::PA_CL_VPORT_XSCALE + 0), xo = RegF(reg::PA_CL_VPORT_XSCALE + 1);
    const float ys = RegF(reg::PA_CL_VPORT_XSCALE + 2), yo = RegF(reg::PA_CL_VPORT_XSCALE + 3);
    const float zs = RegF(reg::PA_CL_VPORT_XSCALE + 4), zo = RegF(reg::PA_CL_VPORT_XSCALE + 5);
    Viewport v;
    v.width = xs * 2.0f;
    v.x = xo - xs;
    v.height = ys * -2.0f;
    v.y = yo + ys;
    // Depth range [0,1] device: the translated vertex shaders already map
    // GL clip z to [0,1] unless HalfZ (DX_CLIP_SPACE_DEF) is set (Cemu's
    // LatteRenderTarget_updateViewport).
    const bool half_z = (Reg(reg::PA_CL_CLIP_CNTL) >> 19) & 1;
    v.near_z = half_z ? zo : zo - zs;
    v.far_z = zo + zs;
    return v;
}

std::array<uint32_t, 4> GpuState::DecodeScissor() const {
    const uint32_t tl = Reg(reg::PA_SC_GENERIC_SCISSOR_TL), br = Reg(reg::PA_SC_GENERIC_SCISSOR_BR);
    return {tl & 0x3FFF, (tl >> 16) & 0x3FFF, br & 0x3FFF, (br >> 16) & 0x3FFF};
}

std::span<const uint32_t> GpuState::Resource(uint32_t slot) const {
    return std::span<const uint32_t>(regs_).subspan(kResourceBase + slot * kResourceDwords, kResourceDwords);
}

std::span<const uint32_t> GpuState::Sampler(uint32_t slot) const {
    return std::span<const uint32_t>(regs_).subspan(kSamplerBase + slot * kSamplerDwords, kSamplerDwords);
}

std::span<const uint32_t> GpuState::AluConsts(uint32_t first_dword, uint32_t count) const {
    return std::span<const uint32_t>(regs_).subspan(kAluConstBase + first_dword, count);
}

// ---------------------------------------------------------------------------
// Processor
// ---------------------------------------------------------------------------
void Processor::RecordFetchLayout(uint32_t fetch_program, FetchLayout layout) {
    fetch_layouts_[fetch_program] = std::move(layout);
}

void Processor::SetRange(uint32_t base, std::span<const uint32_t> body) {
    if (body.empty()) return;
    const uint32_t first = base + W(body, 0);
    const bool shadow = context_control_ == 0x80000077;
    for (size_t i = 1; i < body.size(); ++i) {
        const uint32_t reg = (first + uint32_t(i - 1)) & 0xFFFF, value = W(body, i);
        state_.SetReg(reg, value);
        if (shadow && shadow_addr_[reg]) os::Mem().Write<uint32_t>(shadow_addr_[reg], value);
    }
}

// IT_LOAD_*: area address, wait-for-idle, then (offset, count) pairs; the
// registers of all pairs are packed one after the other in the area (Cemu's
// LatteCP_itLoadReg).
void Processor::LoadRange(uint32_t base, std::span<const uint32_t> body) {
    if (body.size() < 2 || (body.size() & 1)) return;
    auto& mem = os::Mem();
    uint32_t shadow = W(body, 0);
    for (size_t e = 2; e + 1 < body.size(); e += 2) {
        uint32_t reg = base + W(body, e);
        const uint32_t count = W(body, e + 1);
        for (uint32_t k = 0; k < count; ++k, ++reg, shadow += 4) {
            shadow_addr_[reg & 0xFFFF] = shadow;
            state_.SetReg(reg, mem.Read<uint32_t>(shadow));
        }
    }
}

void Processor::Execute(std::span<const uint32_t> be_words, int depth) {
    size_t i = 0;
    while (i < be_words.size()) {
        const uint32_t header = from_be(be_words[i]);
        switch (PacketType(header)) {
        case 0: {   // consecutive register writes
            const uint32_t count = PacketCount(header);
            const uint32_t first = header & 0xFFFF;
            for (uint32_t k = 0; k < count && i + 1 + k < be_words.size(); ++k)
                state_.SetReg(first + k, from_be(be_words[i + 1 + k]));
            i += 1 + count;
            break;
        }
        case 2:   // filler
            ++i;
            break;
        case 3: {
            const uint32_t count = PacketCount(header);
            if (i + 1 + count > be_words.size()) {
                SNX_ERROR("pm4", "truncated packet (opcode 0x%02x)", PacketOpcode(header));
                return;
            }
            ExecType3(PacketOpcode(header), Words(be_words, i + 1, count), depth);
            i += 1 + count;
            break;
        }
        default:
            SNX_ERROR("pm4", "unsupported packet type %u (header 0x%08x)", PacketType(header), header);
            return;
        }
    }
}

void Processor::ExecType3(uint8_t opcode, std::span<const uint32_t> body, int depth) {
    auto& mem = os::Mem();
    switch (opcode) {
    case kContextControl:
        if (!body.empty()) context_control_ = W(body, 0);
        if (g_trace_pm4.load(std::memory_order_relaxed))
            SNX_INFO("dump", "context control %08x", context_control_);
        break;
    case kLoadConfigReg: LoadRange(kConfigBase, body); break;
    case kLoadContextReg:
        if (g_trace_pm4.load(std::memory_order_relaxed) && !body.empty())
            SNX_INFO("dump", "context state load (context area %08x)", W(body, 0));
        LoadRange(kContextBase, body);
        break;
    case kLoadAluConst: LoadRange(kAluConstBase, body); break;
    case kLoadBoolConst: LoadRange(kBoolConstBase, body); break;
    case kLoadLoopConst: LoadRange(kLoopConstBase, body); break;
    case kLoadResource: LoadRange(kResourceBase, body); break;
    case kLoadSampler: LoadRange(kSamplerBase, body); break;

    case kNop:
    case kSurfaceSync:
    case kEventWrite:
    case kWaitRegMem:
        break;

    case kSetConfigReg: SetRange(kConfigBase, body); break;
    case kSetContextReg: SetRange(kContextBase, body); break;
    case kSetAluConst: SetRange(kAluConstBase, body); break;
    case kSetResource: SetRange(kResourceBase, body); break;
    case kSetSampler: SetRange(kSamplerBase, body); break;
    case kSetCtlConst: SetRange(kCtlConstBase, body); break;
    case kSetLoopConst: SetRange(kLoopConstBase, body); break;
    case kSetBoolConst: SetRange(kBoolConstBase, body); break;

    case kIndexType: state_.SetReg(reg::VGT_DMA_INDEX_TYPE, W(body, 0)); break;
    case kNumInstances: state_.SetReg(reg::VGT_DMA_NUM_INSTANCES, W(body, 0)); break;

    case kIndirectBufferPriv: {   // display list call: addr lo, addr hi, size (dwords)
        if (depth > 4) {
            SNX_ERROR("pm4", "display list nesting too deep");
            break;
        }
        const uint32_t addr = W(body, 0);
        const uint32_t dwords = W(body, 2) & 0xFFFFF;
        const auto* words = mem.Ptr<const uint32_t>(addr);
        if (words) Execute(std::span<const uint32_t>(words, dwords), depth + 1);
        break;
    }

    case kDrawIndexAuto: {   // count, draw initiator
        DrawCall d{};
        d.mode = PrimitiveMode(state_.Reg(reg::VGT_PRIMITIVE_TYPE));
        d.count = W(body, 0);
        d.instances = std::max<uint32_t>(1, state_.Reg(reg::VGT_DMA_NUM_INSTANCES));
        d.first_vertex = state_.Reg(reg::SQ_VTX_BASE_VTX_LOC);
        auto it = fetch_layouts_.find(state_.FetchProgram());
        backend_.Draw(state_, d, it == fetch_layouts_.end() ? nullptr : &it->second);
        break;
    }

    case kDrawIndex2: {   // max size, addr lo, addr hi, count, initiator
        DrawCall d{};
        d.mode = PrimitiveMode(state_.Reg(reg::VGT_PRIMITIVE_TYPE));
        d.indexed = true;
        d.index_addr = W(body, 1);
        d.count = W(body, 3);
        d.instances = std::max<uint32_t>(1, state_.Reg(reg::VGT_DMA_NUM_INSTANCES));
        d.first_vertex = state_.Reg(reg::SQ_VTX_BASE_VTX_LOC);
        const uint32_t index_type = state_.Reg(reg::VGT_DMA_INDEX_TYPE);
        d.index_32bit = index_type & 1;
        d.index_big_endian = (index_type >> 2) != 0;   // SWAP_MODE field
        auto it = fetch_layouts_.find(state_.FetchProgram());
        backend_.Draw(state_, d, it == fetch_layouts_.end() ? nullptr : &it->second);
        break;
    }

    // --- Host HLE ops ---------------------------------------------------------
    case kHleClearColor: {
        const auto* cb = mem.Ptr<const ColorBuffer>(W(body, 0));
        const float rgba[4] = {std::bit_cast<float>(W(body, 1)), std::bit_cast<float>(W(body, 2)),
                               std::bit_cast<float>(W(body, 3)), std::bit_cast<float>(W(body, 4))};
        if (cb) backend_.ClearColor(*cb, rgba);
        break;
    }
    case kHleClearDepthStencil: {
        const auto* db = mem.Ptr<const DepthBuffer>(W(body, 0));
        if (db) backend_.ClearDepthStencil(*db, W(body, 1), std::bit_cast<float>(W(body, 2)), uint8_t(W(body, 3)));
        break;
    }
    case kHleCopyToScanBuffer: {
        const auto* cb = mem.Ptr<const ColorBuffer>(W(body, 0));
        if (cb) backend_.CopyToScanBuffer(*cb, ScanTarget(W(body, 1)));
        break;
    }
    case kHleCopySurface: {
        const auto* src = mem.Ptr<const Surface>(W(body, 0));
        const auto* dst = mem.Ptr<const Surface>(W(body, 3));
        if (src && dst) backend_.CopySurface(*src, W(body, 1), W(body, 2), *dst, W(body, 4), W(body, 5));
        break;
    }
    case kHleSwapScanBuffers: backend_.SwapScanBuffers(); break;
    case kHleInvalidate: backend_.Invalidate(W(body, 0), W(body, 1), W(body, 2)); break;

    default:
        SNX_DEBUG("pm4", "unhandled opcode 0x%02x (%zu dwords)", opcode, body.size());
        break;
    }
}

} // namespace splatnx::gx2
