// SPDX-License-Identifier: MIT
// splatoon_nx implementation of the runtime interface RebrewU-generated code
// compiles against (`#include <rebrewu_runtime.h>`).
//
// Written from the PowerPC 750CL / Espresso architecture manuals, not copied
// from any port: the generated code only depends on the *names* below
// (CPUState fields r/f/ps1/cr/lr/ctr/xer/mem and the rbrew_* helpers), so
// the layout and implementation are ours.
//
// Conventions the generated code relies on:
//   * Guest memory is big-endian at `mem + addr` (flat 4 GiB window).
//   * cr[n] holds CR field n in its low 4 bits: LT=8, GT=4, EQ=2, SO=1.
//   * xer is the architectural 32-bit XER (SO=bit31, OV=bit30, CA=bit29),
//     manipulated inline by the generated code.
//   * f[n] is the FPR / paired-single slot 0, ps1[n] is slot 1.
//   * Calls: direct C calls between recompiled functions; rbrew_dispatch /
//     rbrew_call_indirect for computed targets and import trampolines.
#pragma once

#include <math.h>
#include <stdint.h>
#include <string.h>

#include <bit>
#include <cmath>
#include <limits>

struct CPUState;
typedef void (*HostFunc)(CPUState* cpu);

struct CPUState {
    uint32_t r[32];          // GPRs
    double f[32];            // FPRs / paired-single slot 0
    double ps1[32];          // paired-single slot 1
    uint32_t cr[8];          // CR fields, 4 bits each
    uint32_t lr;
    uint32_t ctr;
    uint32_t xer;
    uint32_t fpscr;
    uint8_t* mem;            // guest memory base (rebrewu_mem_base)
    uint32_t gqr[8];         // graphics quantization registers (psq_l / psq_st)
    uint32_t reserve_addr;   // lwarx/stwcx. reservation
    uint32_t reserve_value;
    bool reserve_valid;
};

extern "C" {
extern uint8_t* rebrewu_mem_base;
extern size_t rebrewu_mem_size;

void rbrew_register_func(CPUState* cpu, uint32_t guest_addr, HostFunc fn);
/// Computed jump/call (bctr/bctrl/blrl, tail calls into unknown addresses,
/// import trampolines). Returns when the callee returns.
void rbrew_dispatch(CPUState* cpu, uint32_t guest_addr);
void rbrew_call_indirect(CPUState* cpu, uint32_t guest_addr);
uint32_t rbrew_lwarx(CPUState* cpu, uint32_t addr);
void rbrew_stwcx(CPUState* cpu, uint32_t addr, uint32_t value);
/// tw/twi whose condition the generated code could not prove false.
void rbrew_trap(CPUState* cpu, uint32_t word, uint32_t pc);
/// Paired-single instruction the inline decoder does not implement.
void rbrew_ps_unimplemented(CPUState* cpu, uint32_t word);
}

/// Thread start values Cafe's OSCreateThread puts in GQR2-5 (u8, u16, s8,
/// s16 for both load and store, scale 0); the rest are 0 (float).
static inline void rbrew_init_gqrs(CPUState* cpu) {
    for (uint32_t& g : cpu->gqr) g = 0;
    cpu->gqr[2] = 0x00040004u;
    cpu->gqr[3] = 0x00050005u;
    cpu->gqr[4] = 0x00060006u;
    cpu->gqr[5] = 0x00070007u;
}

// ---------------------------------------------------------------------------
// Memory (big-endian guest)
// ---------------------------------------------------------------------------
static inline uint8_t rbrew_read8(uint8_t* mem, uint32_t a) { return mem[a]; }
static inline uint16_t rbrew_read16(uint8_t* mem, uint32_t a) {
    uint16_t v;
    memcpy(&v, mem + a, 2);
    return __builtin_bswap16(v);
}
static inline uint32_t rbrew_read32(uint8_t* mem, uint32_t a) {
    uint32_t v;
    memcpy(&v, mem + a, 4);
    return __builtin_bswap32(v);
}
static inline uint64_t rbrew_read64(uint8_t* mem, uint32_t a) {
    uint64_t v;
    memcpy(&v, mem + a, 8);
    return __builtin_bswap64(v);
}
static inline double rbrew_read_f32(uint8_t* mem, uint32_t a) {
    return double(std::bit_cast<float>(rbrew_read32(mem, a)));
}
static inline double rbrew_read_f64(uint8_t* mem, uint32_t a) { return std::bit_cast<double>(rbrew_read64(mem, a)); }

static inline void rbrew_write8(uint8_t* mem, uint32_t a, uint8_t v) { mem[a] = v; }
static inline void rbrew_write16(uint8_t* mem, uint32_t a, uint16_t v) {
    v = __builtin_bswap16(v);
    memcpy(mem + a, &v, 2);
}
static inline void rbrew_write32(uint8_t* mem, uint32_t a, uint32_t v) {
    v = __builtin_bswap32(v);
    memcpy(mem + a, &v, 4);
}
static inline void rbrew_write64(uint8_t* mem, uint32_t a, uint64_t v) {
    v = __builtin_bswap64(v);
    memcpy(mem + a, &v, 8);
}
static inline void rbrew_write_f32(uint8_t* mem, uint32_t a, double d) {
    rbrew_write32(mem, a, std::bit_cast<uint32_t>(float(d)));
}
static inline void rbrew_write_f64(uint8_t* mem, uint32_t a, double d) {
    rbrew_write64(mem, a, std::bit_cast<uint64_t>(d));
}

// ---------------------------------------------------------------------------
// Integer helpers
// ---------------------------------------------------------------------------
static inline uint32_t rbrew_cmp_s32(uint32_t a, uint32_t b) {
    const int32_t x = int32_t(a), y = int32_t(b);
    return x < y ? 8u : x > y ? 4u : 2u;
}
static inline uint32_t rbrew_cmp_u32(uint32_t a, uint32_t b) { return a < b ? 8u : a > b ? 4u : 2u; }
static inline uint32_t rbrew_cmp_f64(double a, double b) {
    if (std::isnan(a) || std::isnan(b)) return 1u;   // unordered (FU)
    return a < b ? 8u : a > b ? 4u : 2u;
}

/// rlwinm: rotate left, then AND with MASK(mb, me) in IBM bit numbering
/// (bit 0 = MSB); mb > me produces a wrapped mask.
static inline uint32_t rbrew_rlwinm(uint32_t v, uint32_t sh, uint32_t mb, uint32_t me) {
    const uint32_t rot = (v << (sh & 31)) | (v >> ((32 - sh) & 31));
    const uint32_t from_mb = 0xFFFFFFFFu >> (mb & 31);
    const uint32_t to_me = 0xFFFFFFFFu << (31 - (me & 31));
    return rot & (mb <= me ? (from_mb & to_me) : (from_mb | to_me));
}

static inline uint32_t rbrew_clz32(uint32_t v) { return v ? uint32_t(__builtin_clz(v)) : 32u; }

/// divw: the 750 leaves the result undefined for /0 and INT_MIN/-1; match
/// the hardware-observed behaviour (sign-fill) used by Cafe emulators.
static inline uint32_t rbrew_divw(uint32_t a, uint32_t b) {
    const int32_t x = int32_t(a), y = int32_t(b);
    if (y == 0 || (x == INT32_MIN && y == -1)) return x < 0 ? 0xFFFFFFFFu : 0u;
    return uint32_t(x / y);
}
static inline uint32_t rbrew_divwu(uint32_t a, uint32_t b) { return b ? a / b : 0u; }

// ---------------------------------------------------------------------------
// Floating point helpers
// ---------------------------------------------------------------------------
static inline uint32_t rbrew_fpr_low_word(double v) { return uint32_t(std::bit_cast<uint64_t>(v)); }

/// fctiwz: convert to int32 rounding toward zero, saturating; the result
/// lives in the low word of the FPR (high word 0xFFF80000 on the 750).
static inline void rbrew_fctiwz(CPUState* cpu, double& dst, double src, bool record) {
    int32_t i;
    if (std::isnan(src)) i = INT32_MIN;
    else if (src >= 2147483647.0) i = INT32_MAX;
    else if (src <= -2147483648.0) i = INT32_MIN;
    else i = int32_t(src);
    dst = std::bit_cast<double>(0xFFF8000000000000ull | uint32_t(i));
    if (record) cpu->cr[1] = 0;   // FPSCR exception summary not modelled
}

// ---------------------------------------------------------------------------
// Paired singles (Espresso). The instruction word is a template parameter so
// every use site decodes at compile time into a few inline FP operations.
// ---------------------------------------------------------------------------
namespace rbrew_ps_detail {

static inline double Single(double v) { return double(float(v)); }

/// Dequantize one element of `type` (GQR LD_TYPE) at `addr`.
static inline double Load(uint8_t* mem, uint32_t addr, uint32_t type, int32_t scale) {
    switch (type) {
    case 4: return std::ldexp(double(rbrew_read8(mem, addr)), -scale);
    case 5: return std::ldexp(double(rbrew_read16(mem, addr)), -scale);
    case 6: return std::ldexp(double(int8_t(rbrew_read8(mem, addr))), -scale);
    case 7: return std::ldexp(double(int16_t(rbrew_read16(mem, addr))), -scale);
    default: return rbrew_read_f32(mem, addr);   // 0 (and reserved 1-3): float
    }
}

template <typename T>
static inline T Quantize(double v, int32_t scale) {
    v = std::ldexp(v, scale);
    if (std::isnan(v)) return T(0);
    const double lo = double(std::numeric_limits<T>::min()), hi = double(std::numeric_limits<T>::max());
    return T(v < lo ? lo : v > hi ? hi : v);   // truncation toward zero, clamped
}

static inline void Store(uint8_t* mem, uint32_t addr, double v, uint32_t type, int32_t scale) {
    switch (type) {
    case 4: rbrew_write8(mem, addr, Quantize<uint8_t>(v, scale)); break;
    case 5: rbrew_write16(mem, addr, Quantize<uint16_t>(v, scale)); break;
    case 6: rbrew_write8(mem, addr, uint8_t(Quantize<int8_t>(v, scale))); break;
    case 7: rbrew_write16(mem, addr, uint16_t(Quantize<int16_t>(v, scale))); break;
    default: rbrew_write_f32(mem, addr, v); break;
    }
}

static inline uint32_t ElementSize(uint32_t type) { return type == 4 || type == 6 ? 1u : type == 5 || type == 7 ? 2u : 4u; }
static inline int32_t Scale(uint32_t bits6) { return int32_t(bits6 << 26) >> 26; }   // signed 6-bit

static inline void QuantLoad(CPUState* cpu, uint32_t fd, uint32_t ea, bool one, uint32_t gqr_index) {
    const uint32_t gqr = cpu->gqr[gqr_index];
    const uint32_t type = (gqr >> 16) & 7;
    const int32_t scale = Scale((gqr >> 24) & 0x3F);
    const double v0 = Load(cpu->mem, ea, type, scale);
    const double v1 = one ? 1.0 : Load(cpu->mem, ea + ElementSize(type), type, scale);
    cpu->f[fd] = v0;
    cpu->ps1[fd] = v1;
}

static inline void QuantStore(CPUState* cpu, uint32_t fs, uint32_t ea, bool one, uint32_t gqr_index) {
    const uint32_t gqr = cpu->gqr[gqr_index];
    const uint32_t type = gqr & 7;
    const int32_t scale = Scale((gqr >> 8) & 0x3F);
    Store(cpu->mem, ea, cpu->f[fs], type, scale);
    if (!one) Store(cpu->mem, ea + ElementSize(type), cpu->ps1[fs], type, scale);
}

} // namespace rbrew_ps_detail

template <uint32_t W>
static inline void rbrew_ps_constant(CPUState* cpu) {
    using namespace rbrew_ps_detail;
    constexpr uint32_t op = W >> 26;
    constexpr uint32_t d = (W >> 21) & 31, a = (W >> 16) & 31, b = (W >> 11) & 31, c = (W >> 6) & 31;

    if constexpr (op == 56 || op == 57 || op == 60 || op == 61) {
        // psq_l / psq_lu / psq_st / psq_stu: EA = (rA|0) + sext12(d)
        constexpr bool one = (W >> 15) & 1;
        constexpr uint32_t gqr = (W >> 12) & 7;
        constexpr int32_t disp = int32_t(W << 20) >> 20;
        const uint32_t ea = (a == 0 && (op == 56 || op == 60) ? 0u : cpu->r[a]) + uint32_t(disp);
        if constexpr (op == 56 || op == 57) QuantLoad(cpu, d, ea, one, gqr);
        else QuantStore(cpu, d, ea, one, gqr);
        if constexpr (op == 57 || op == 61) cpu->r[a] = ea;
    } else if constexpr (op == 4) {
        constexpr uint32_t xo5 = (W >> 1) & 31, xo10 = (W >> 1) & 0x3FF;
        const double a0 = cpu->f[a], a1 = cpu->ps1[a];
        const double b0 = cpu->f[b], b1 = cpu->ps1[b];
        const double c0 = cpu->f[c], c1 = cpu->ps1[c];
        double r0, r1;
        // A-form arithmetic (results rounded to single precision per slot).
        if constexpr (xo5 == 10) { r0 = Single(a0 + b1); r1 = c1; }                       // ps_sum0
        else if constexpr (xo5 == 11) { r0 = c0; r1 = Single(a0 + b1); }                  // ps_sum1
        else if constexpr (xo5 == 12) { r0 = Single(a0 * c0); r1 = Single(a1 * c0); }     // ps_muls0
        else if constexpr (xo5 == 13) { r0 = Single(a0 * c1); r1 = Single(a1 * c1); }     // ps_muls1
        else if constexpr (xo5 == 14) { r0 = Single(std::fma(a0, c0, b0)); r1 = Single(std::fma(a1, c0, b1)); }   // ps_madds0
        else if constexpr (xo5 == 15) { r0 = Single(std::fma(a0, c1, b0)); r1 = Single(std::fma(a1, c1, b1)); }   // ps_madds1
        else if constexpr (xo5 == 18) { r0 = Single(a0 / b0); r1 = Single(a1 / b1); }     // ps_div
        else if constexpr (xo5 == 20) { r0 = Single(a0 - b0); r1 = Single(a1 - b1); }     // ps_sub
        else if constexpr (xo5 == 21) { r0 = Single(a0 + b0); r1 = Single(a1 + b1); }     // ps_add
        else if constexpr (xo5 == 23) { r0 = a0 >= 0.0 ? c0 : b0; r1 = a1 >= 0.0 ? c1 : b1; }   // ps_sel
        else if constexpr (xo5 == 24) { r0 = Single(1.0 / b0); r1 = Single(1.0 / b1); }   // ps_res
        else if constexpr (xo5 == 25) { r0 = Single(a0 * c0); r1 = Single(a1 * c1); }     // ps_mul
        else if constexpr (xo5 == 26) { r0 = Single(1.0 / std::sqrt(b0)); r1 = Single(1.0 / std::sqrt(b1)); }   // ps_rsqrte
        else if constexpr (xo5 == 28) { r0 = Single(std::fma(a0, c0, -b0)); r1 = Single(std::fma(a1, c1, -b1)); }    // ps_msub
        else if constexpr (xo5 == 29) { r0 = Single(std::fma(a0, c0, b0)); r1 = Single(std::fma(a1, c1, b1)); }      // ps_madd
        else if constexpr (xo5 == 30) { r0 = -Single(std::fma(a0, c0, -b0)); r1 = -Single(std::fma(a1, c1, -b1)); }  // ps_nmsub
        else if constexpr (xo5 == 31) { r0 = -Single(std::fma(a0, c0, b0)); r1 = -Single(std::fma(a1, c1, b1)); }   // ps_nmadd
        // X-form
        else if constexpr (xo10 == 0 || xo10 == 32 || xo10 == 64 || xo10 == 96) {   // ps_cmpu0/o0/u1/o1
            constexpr uint32_t crf = (W >> 23) & 7;
            cpu->cr[crf] = (xo10 < 64) ? rbrew_cmp_f64(a0, b0) : rbrew_cmp_f64(a1, b1);
            return;
        }
        else if constexpr (xo10 == 40) { r0 = -b0; r1 = -b1; }                            // ps_neg
        else if constexpr (xo10 == 72) { r0 = b0; r1 = b1; }                              // ps_mr
        else if constexpr (xo10 == 136) { r0 = -std::fabs(b0); r1 = -std::fabs(b1); }      // ps_nabs
        else if constexpr (xo10 == 264) { r0 = std::fabs(b0); r1 = std::fabs(b1); }        // ps_abs
        else if constexpr (xo10 == 528) { r0 = a0; r1 = b0; }                             // ps_merge00
        else if constexpr (xo10 == 560) { r0 = a0; r1 = b1; }                             // ps_merge01
        else if constexpr (xo10 == 592) { r0 = a1; r1 = b0; }                             // ps_merge10
        else if constexpr (xo10 == 624) { r0 = a1; r1 = b1; }                             // ps_merge11
        else {
            rbrew_ps_unimplemented(cpu, W);
            return;
        }
        cpu->f[d] = r0;
        cpu->ps1[d] = r1;
    } else {
        rbrew_ps_unimplemented(cpu, W);
    }
}
