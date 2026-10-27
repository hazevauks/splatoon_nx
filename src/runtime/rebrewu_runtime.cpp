// SPDX-License-Identifier: MIT
// Out-of-line part of the RebrewU runtime interface: the guest function
// table, call dispatch, atomics and traps.
#include "runtime/rebrewu_runtime.h"

#include "common/log.h"
#include "os/hle/hle.h"

#include <atomic>
#include <cstdlib>
#include <vector>

namespace {

// Open-addressing table: guest address -> recompiled function. Filled once
// at boot (Gambit_game_register, ~96.5k entries) and read lock-free after.
class FunctionTable {
public:
    static constexpr uint32_t kCapacity = 1u << 18;   // load factor ~0.37

    FunctionTable() : keys_(kCapacity, 0), fns_(kCapacity, nullptr) {}

    void Insert(uint32_t addr, HostFunc fn) {
        for (uint32_t i = Hash(addr);; i = (i + 1) & (kCapacity - 1)) {
            if (keys_[i] == 0 || keys_[i] == addr) {
                keys_[i] = addr;
                fns_[i] = fn;
                ++count_;
                return;
            }
        }
    }

    HostFunc Find(uint32_t addr) const {
        for (uint32_t i = Hash(addr);; i = (i + 1) & (kCapacity - 1)) {
            if (keys_[i] == addr) return fns_[i];
            if (keys_[i] == 0) return nullptr;
        }
    }

    uint32_t Count() const { return count_; }

private:
    static uint32_t Hash(uint32_t addr) { return ((addr >> 2) * 0x9E3779B1u) >> 14; }

    std::vector<uint32_t> keys_;
    std::vector<HostFunc> fns_;
    uint32_t count_ = 0;
};

FunctionTable& Table() {
    static FunctionTable t;
    return t;
}

[[noreturn]] void GuestFault(const char* what, uint32_t addr, const CPUState* cpu) {
    SNX_ERROR("cpu", "%s 0x%08x (lr=0x%08x r1=0x%08x r3=0x%08x)", what, addr, cpu->lr, cpu->r[1], cpu->r[3]);
    splatnx::hle::LogGuestBacktrace(cpu);
    std::abort();
}

} // namespace

extern "C" {

void rbrew_register_func(CPUState*, uint32_t guest_addr, HostFunc fn) {
    // RebrewU emits an *empty* function for every import stub in the
    // 0xC000xxxx loader area; those addresses belong to the HLE layer.
    if (guest_addr >= 0xC0000000u) return;
    Table().Insert(guest_addr, fn);
}

void rbrew_dispatch(CPUState* cpu, uint32_t guest_addr) {
    // Fast path: a recompiled function. Slow path: import trampolines, host
    // thunks and the loader stub area, all owned by the HLE registry.
    if (HostFunc fn = Table().Find(guest_addr)) {
        fn(cpu);
        return;
    }
    splatnx::hle::CallGuest(cpu, guest_addr);
}

void rbrew_call_indirect(CPUState* cpu, uint32_t guest_addr) { rbrew_dispatch(cpu, guest_addr); }

// hle::CallGuest falls back here for addresses it does not own.
void splatnx_guest_call(CPUState* cpu, uint32_t guest_addr) {
    if (HostFunc fn = Table().Find(guest_addr)) {
        fn(cpu);
        return;
    }
    GuestFault("call to unknown guest address", guest_addr, cpu);
}

// lwarx / stwcx.: emulate the reservation with a compare-and-swap on the
// guest word. ABA is possible (a store of the same value does not break the
// reservation) — acceptable for the lock/refcount patterns games use.
uint32_t rbrew_lwarx(CPUState* cpu, uint32_t addr) {
    auto* p = reinterpret_cast<uint32_t*>(cpu->mem + addr);
    const uint32_t raw = __atomic_load_n(p, __ATOMIC_ACQUIRE);
    cpu->reserve_addr = addr;
    cpu->reserve_value = raw;
    cpu->reserve_valid = true;
    return __builtin_bswap32(raw);
}

void rbrew_stwcx(CPUState* cpu, uint32_t addr, uint32_t value) {
    bool ok = false;
    if (cpu->reserve_valid && cpu->reserve_addr == addr) {
        auto* p = reinterpret_cast<uint32_t*>(cpu->mem + addr);
        uint32_t expected = cpu->reserve_value;
        ok = __atomic_compare_exchange_n(p, &expected, __builtin_bswap32(value), false, __ATOMIC_ACQ_REL,
                                         __ATOMIC_ACQUIRE);
    }
    cpu->reserve_valid = false;
    cpu->cr[0] = (ok ? 2u : 0u) | (cpu->xer >> 31);   // EQ = stored, SO copied from XER
}

void rbrew_trap(CPUState* cpu, uint32_t word, uint32_t pc) {
    SNX_ERROR("cpu", "guest trap 0x%08x at 0x%08x", word, pc);
    GuestFault("trap at", pc, cpu);
}

void rbrew_ps_unimplemented(CPUState* cpu, uint32_t word) {
    SNX_ERROR("cpu", "unimplemented paired-single instruction 0x%08x", word);
    GuestFault("paired-single", word, cpu);
}

} // extern "C"

namespace splatnx::runtime {

uint32_t RegisteredFunctionCount() { return Table().Count(); }

} // namespace splatnx::runtime
