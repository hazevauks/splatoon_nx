// SPDX-License-Identifier: MIT
// Latte GPU state (register file) + PM4 processor + backend interface.
//
//   GX2 HLE (gx2_api.cpp) --PM4--> Processor --decoded state--> GpuBackend
//                                                                 (deko3d)
//
// The processor is backend-agnostic and runs on the GPU thread. It owns the
// register file; the backend reads it through the decode helpers below when
// a draw/clear/copy arrives, and is responsible for caching translated
// objects (images, shaders, pipelines) so that per-draw work stays small.
#pragma once

#include "gfx/gx2/gx2_types.h"
#include "gfx/gx2/pm4.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <span>
#include <unordered_map>
#include <vector>

namespace splatnx::gx2 {

/// Set by the renderer while it captures a frame: the processor then logs
/// context state switches (CONTEXT_CONTROL, IT_LOAD_*).
inline std::atomic<bool> g_trace_pm4{false};

/// Vertex attribute streams recorded by GX2InitFetchShaderEx, keyed by the
/// fetch shader program address. Saves parsing the R7xx VTX clause the GX2
/// library generated from exactly this information.
struct FetchLayout {
    std::vector<AttribStream> streams;   // host copy (fields still big-endian)
};

struct ColorTarget {
    uint32_t base = 0;       // guest address of the image
    uint32_t pitch = 0;      // in pixels
    uint32_t height = 0;
    uint32_t format = 0;     // GX2 SurfaceFormat
    bool enabled = false;
};

struct DepthTarget {
    uint32_t base = 0;
    uint32_t pitch = 0;
    uint32_t height = 0;
    uint32_t format = 0;
    bool enabled = false;
};

struct Viewport {
    float x, y, width, height, near_z, far_z;
};

struct DrawCall {
    PrimitiveMode mode;
    uint32_t count;
    uint32_t instances;
    uint32_t first_vertex;
    bool indexed;
    uint32_t index_addr;     // guest address (indexed only)
    bool index_32bit;
    bool index_big_endian;
};

class GpuState {
public:
    GpuState();

    [[nodiscard]] uint32_t Reg(uint32_t index) const { return regs_[index & 0xFFFF]; }
    void SetReg(uint32_t index, uint32_t value) { regs_[index & 0xFFFF] = value; }
    /// Whole register file (0x10000 dwords), the layout Cemu's shader code reads.
    [[nodiscard]] const uint32_t* RawRegs() const { return regs_.data(); }
    [[nodiscard]] float RegF(uint32_t index) const;

    // Decoders -------------------------------------------------------------
    [[nodiscard]] ColorTarget DecodeColorTarget(uint32_t index) const;
    [[nodiscard]] DepthTarget DecodeDepthTarget() const;
    [[nodiscard]] Viewport DecodeViewport() const;
    [[nodiscard]] std::array<uint32_t, 4> DecodeScissor() const;   // x0, y0, x1, y1
    [[nodiscard]] uint32_t VertexProgram() const { return Reg(pm4::reg::SQ_PGM_START_VS) << 8; }
    [[nodiscard]] uint32_t PixelProgram() const { return Reg(pm4::reg::SQ_PGM_START_PS) << 8; }
    [[nodiscard]] uint32_t FetchProgram() const { return Reg(pm4::reg::SQ_PGM_START_FS) << 8; }
    [[nodiscard]] std::span<const uint32_t> Resource(uint32_t slot) const;
    [[nodiscard]] std::span<const uint32_t> Sampler(uint32_t slot) const;
    [[nodiscard]] std::span<const uint32_t> AluConsts(uint32_t first_dword, uint32_t count) const;

    /// Shader program sizes: SQ_PGM_START_* only carries the address, but the
    /// shader cache hashes the whole program. Recorded by the GX2 HLE
    /// whenever it sees the GX2*Shader struct (Set*Shader, PatchDisplayList).
    void NoteProgram(uint32_t addr, uint32_t size) { program_sizes_[addr] = size; }
    [[nodiscard]] uint32_t ProgramSize(uint32_t addr) const {
        auto it = program_sizes_.find(addr);
        return it == program_sizes_.end() ? 0 : it->second;
    }

    // Register encoders used by the HLE (kept next to the decoders so they
    // can never drift apart).
    static uint32_t EncodeColorInfo(uint32_t gx2_format, TileMode tile);
    static uint32_t EncodeSize(uint32_t pitch, uint32_t height);
    /// DB_DEPTH_INFO FORMAT for a GX2 depth surface format, and back.
    static uint32_t EncodeDepthFormat(uint32_t gx2_format);
    static uint32_t DecodeDepthFormat(uint32_t db_format);

private:
    std::vector<uint32_t> regs_;   // 64K dwords = full Latte register space
    std::unordered_map<uint32_t, uint32_t> program_sizes_;
};

/// Implemented by the renderer. Called on the GPU thread, in command order.
class GpuBackend {
public:
    virtual ~GpuBackend() = default;
    virtual void Draw(const GpuState& state, const DrawCall& draw, const FetchLayout* fetch) = 0;
    virtual void ClearColor(const ColorBuffer& cb, const float rgba[4]) = 0;
    virtual void ClearDepthStencil(const DepthBuffer& db, uint32_t flags, float depth, uint8_t stencil) = 0;
    virtual void CopyToScanBuffer(const ColorBuffer& cb, ScanTarget target) = 0;
    virtual void CopySurface(const Surface& src, uint32_t src_mip, uint32_t src_slice, const Surface& dst,
                             uint32_t dst_mip, uint32_t dst_slice) = 0;
    virtual void SwapScanBuffers() = 0;
    virtual void Invalidate(uint32_t mode, uint32_t addr, uint32_t size) = 0;
};

class Processor {
public:
    explicit Processor(GpuBackend& backend) : backend_(backend) {}

    /// Execute big-endian PM4 dwords (main ring or a display list).
    void Execute(std::span<const uint32_t> be_words, int depth = 0);

    void RecordFetchLayout(uint32_t fetch_program, FetchLayout layout);
    [[nodiscard]] GpuState& State() { return state_; }

private:
    void ExecType3(uint8_t opcode, std::span<const uint32_t> body, int depth);
    void SetRange(uint32_t base, std::span<const uint32_t> body);
    void LoadRange(uint32_t base, std::span<const uint32_t> body);

    GpuBackend& backend_;
    // Register shadowing (GX2ContextState): CONTEXT_CONTROL 0x80000077 makes
    // SET_* writes also land in the shadow memory IT_LOAD_* assigned to each
    // register, so switching context states restores the whole register set.
    uint32_t context_control_ = 0;
    std::vector<uint32_t> shadow_addr_ = std::vector<uint32_t>(0x10000, 0);
    GpuState state_;
    std::unordered_map<uint32_t, FetchLayout> fetch_layouts_;
};

} // namespace splatnx::gx2
