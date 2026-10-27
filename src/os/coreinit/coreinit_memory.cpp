// SPDX-License-Identifier: MIT
// coreinit memory API: MEM heaps, default-heap function pointers, cache ops,
// block copies.
//
// Wii U memory model -> Switch
//   MEM1 (32 MiB EDRAM, fast)    -> plain RAM at 0xF4000000. Games put render
//                                   targets there; on Switch they live in GPU
//                                   memory anyway (gfx keeps its own images).
//   MEM2 (1 GiB DDR3 for the app) -> RAM at 0x10000000 (after .data/.bss).
//   Foreground bucket            -> RAM at 0xE0000000.
//   Cache maintenance (DCFlush*, DCInvalidate*) -> no-ops: the CPU sees
//   coherent memory, and GPU visibility is handled by the renderer copying
//   guest buffers on GX2Invalidate (see gfx/gx2/gx2_api.cpp).
#include "common/log.h"
#include "os/coreinit/os_sync.h"
#include "os/hle/hle.h"
#include "os/memory/guest_heap.h"
#include "os/memory/guest_memory.h"
#include "os/memory/memory_map.h"

#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <variant>

namespace splatnx::os {

namespace {

constexpr uint32_t kExpHeapTag = 0x45585048;   // 'EXPH'
constexpr uint32_t kFrmHeapTag = 0x46524D48;   // 'FRMH'
constexpr uint32_t kHeapHeaderSize = 0x40;     // reserved at the start like Cafe's MEMHeapHeader

enum BaseHeap : uint32_t { kBaseMem1 = 0, kBaseMem2 = 1, kBaseFg = 8 };

using Heap = std::variant<std::unique_ptr<ExpHeap>, std::unique_ptr<FrmHeap>>;

struct HeapTable {
    std::mutex mutex;
    std::unordered_map<uint32_t, Heap> heaps;   // handle (guest addr) -> heap
    uint32_t base_heaps[9] = {};
};

HeapTable& Heaps() {
    static HeapTable t;
    return t;
}

uint32_t CreateHeap(uint32_t start, uint32_t size, bool frame) {
    if (size <= kHeapHeaderSize) return 0;
    Mem().Write<uint32_t>(start, frame ? kFrmHeapTag : kExpHeapTag);
    Heap h;
    if (frame) h = std::make_unique<FrmHeap>(start + kHeapHeaderSize, size - kHeapHeaderSize);
    else h = std::make_unique<ExpHeap>(start + kHeapHeaderSize, size - kHeapHeaderSize);
    auto& t = Heaps();
    std::lock_guard lock(t.mutex);
    t.heaps[start] = std::move(h);
    return start;
}

ExpHeap* AsExp(uint32_t handle) {
    auto& t = Heaps();
    std::lock_guard lock(t.mutex);
    auto it = t.heaps.find(handle);
    if (it == t.heaps.end()) return nullptr;
    auto* p = std::get_if<std::unique_ptr<ExpHeap>>(&it->second);
    return p ? p->get() : nullptr;
}

FrmHeap* AsFrm(uint32_t handle) {
    auto& t = Heaps();
    std::lock_guard lock(t.mutex);
    auto it = t.heaps.find(handle);
    if (it == t.heaps.end()) return nullptr;
    auto* p = std::get_if<std::unique_ptr<FrmHeap>>(&it->second);
    return p ? p->get() : nullptr;
}

void DestroyHeap(uint32_t handle) {
    auto& t = Heaps();
    std::lock_guard lock(t.mutex);
    t.heaps.erase(handle);
}

uint32_t DefaultHeap() { return Heaps().base_heaps[kBaseMem2]; }

// --- Default heap function pointers (data imports) --------------------------
void DefaultAlloc(GuestCPU* cpu) {
    ExpHeap* h = AsExp(DefaultHeap());
    hle::Return(cpu, h ? h->Alloc(hle::ArgU32(cpu, 0), 0x40) : 0);
}
void DefaultAllocEx(GuestCPU* cpu) {
    ExpHeap* h = AsExp(DefaultHeap());
    const uint32_t addr = h ? h->Alloc(hle::ArgU32(cpu, 0), hle::ArgS32(cpu, 1)) : 0;
    if (!addr || hle::ArgU32(cpu, 0) >= 0x10000)
        SNX_INFO("heap", "MEMAllocFromDefaultHeapEx(0x%x, %d) -> 0x%08x (lr=0x%08x)", hle::ArgU32(cpu, 0),
                 hle::ArgS32(cpu, 1), addr, cpu->lr);
    hle::Return(cpu, addr);
}
void DefaultFree(GuestCPU* cpu) {
    const uint32_t addr = hle::ArgU32(cpu, 0);
    if (ExpHeap* h = AsExp(DefaultHeap())) {
        const uint32_t size = h->BlockSize(addr);
        if (h->Free(addr) && size) ForgetSyncObjects(addr, size);
    }
}

} // namespace

/// Called by the boot code once guest memory is committed and the RPX loaded.
/// `mem2_free_start` is the first byte after .bss (page aligned).
void InitCafeHeaps(uint32_t mem2_free_start, uint32_t mem2_end, uint32_t mem1_base, uint32_t mem1_size,
                   uint32_t fg_base, uint32_t fg_size) {
    auto& t = Heaps();
    t.base_heaps[kBaseMem2] = CreateHeap(mem2_free_start, mem2_end - mem2_free_start, /*frame=*/false);
    t.base_heaps[kBaseMem1] = CreateHeap(mem1_base, mem1_size, /*frame=*/true);
    t.base_heaps[kBaseFg] = CreateHeap(fg_base, fg_size, /*frame=*/true);

    // MEMAllocFromDefaultHeap & co are *variables* holding function pointers.
    struct { const char* name; hle::HleFn fn; } ptrs[] = {
        {"MEMAllocFromDefaultHeap", &DefaultAlloc},
        {"MEMAllocFromDefaultHeapEx", &DefaultAllocEx},
        {"MEMFreeToDefaultHeap", &DefaultFree},
    };
    for (const auto& p : ptrs) hle::RegisterDataImport("coreinit", p.name, hle::MakeHostThunk(p.fn));
    // GHS C runtime globals. _iob (the FILE table) is an *array* living in
    // coreinit; only stdio debug paths touch it — left 0 for now.
    hle::RegisterDataImport("coreinit", "__gh_FOPEN_MAX", 20);
    hle::RegisterDataImport("coreinit", "__atexit_cleanup", 0);
    hle::RegisterDataImport("coreinit", "__cpp_exception_init_ptr", 0);
    hle::RegisterDataImport("coreinit", "__cpp_exception_cleanup_ptr", 0);
    hle::RegisterDataImport("coreinit", "_iob", 0);
    SNX_INFO("heap", "MEM2 default heap 0x%08x-0x%08x (%u MiB)", mem2_free_start, mem2_end,
             (mem2_end - mem2_free_start) >> 20);
}

// ===========================================================================
// HLE exports
// ===========================================================================
// Bring-up tracing: heap creation, size queries and large allocations are
// logged (they are few) so bad pointers can be traced back to their heap.
namespace {
constexpr uint32_t kTraceAllocSize = 0x10000;
}

SNX_HLE("coreinit", MEMGetBaseHeapHandle) {
    const uint32_t arena = hle::ArgU32(cpu, 0);
    const uint32_t handle = arena < 9 ? Heaps().base_heaps[arena] : 0;
    SNX_INFO("heap", "MEMGetBaseHeapHandle(%u) -> 0x%08x (lr=0x%08x)", arena, handle, cpu->lr);
    hle::Return(cpu, handle);
}

SNX_HLE("coreinit", MEMCreateExpHeapEx) {
    const uint32_t h = CreateHeap(hle::ArgU32(cpu, 0), hle::ArgU32(cpu, 1), false);
    SNX_INFO("heap", "MEMCreateExpHeapEx(0x%08x, 0x%x) -> 0x%08x (lr=0x%08x)", hle::ArgU32(cpu, 0),
             hle::ArgU32(cpu, 1), h, cpu->lr);
    hle::Return(cpu, h);
}
SNX_HLE("coreinit", MEMDestroyExpHeap) {
    const uint32_t h = hle::ArgU32(cpu, 0);
    DestroyHeap(h);
    hle::Return(cpu, h);
}
SNX_HLE("coreinit", MEMAllocFromExpHeapEx) {
    ExpHeap* h = AsExp(hle::ArgU32(cpu, 0));
    const uint32_t addr = h ? h->Alloc(hle::ArgU32(cpu, 1), hle::ArgS32(cpu, 2)) : 0;
    if (!addr) SNX_WARN("heap", "ExpHeap 0x%08x: alloc of %u bytes failed", hle::ArgU32(cpu, 0), hle::ArgU32(cpu, 1));
    else if (hle::ArgU32(cpu, 1) >= kTraceAllocSize)
        SNX_INFO("heap", "MEMAllocFromExpHeapEx(0x%08x, 0x%x, %d) -> 0x%08x (lr=0x%08x)", hle::ArgU32(cpu, 0),
                 hle::ArgU32(cpu, 1), hle::ArgS32(cpu, 2), addr, cpu->lr);
    hle::Return(cpu, addr);
}
SNX_HLE("coreinit", MEMFreeToExpHeap) {
    if (ExpHeap* h = AsExp(hle::ArgU32(cpu, 0))) {
        const uint32_t addr = hle::ArgU32(cpu, 1);
        const uint32_t size = h->BlockSize(addr);
        if (h->Free(addr) && size) ForgetSyncObjects(addr, size);
    }
}
SNX_HLE("coreinit", MEMGetAllocatableSizeForExpHeapEx) {
    ExpHeap* h = AsExp(hle::ArgU32(cpu, 0));
    const uint32_t size = h ? h->AllocatableSize(hle::ArgS32(cpu, 1)) : 0;
    SNX_INFO("heap", "MEMGetAllocatableSizeForExpHeapEx(0x%08x, %d) -> 0x%x (lr=0x%08x)", hle::ArgU32(cpu, 0),
             hle::ArgS32(cpu, 1), size, cpu->lr);
    hle::Return(cpu, size);
}

SNX_HLE("coreinit", MEMCreateFrmHeapEx) {
    const uint32_t h = CreateHeap(hle::ArgU32(cpu, 0), hle::ArgU32(cpu, 1), true);
    SNX_INFO("heap", "MEMCreateFrmHeapEx(0x%08x, 0x%x) -> 0x%08x (lr=0x%08x)", hle::ArgU32(cpu, 0),
             hle::ArgU32(cpu, 1), h, cpu->lr);
    hle::Return(cpu, h);
}
SNX_HLE("coreinit", MEMDestroyFrmHeap) {
    const uint32_t h = hle::ArgU32(cpu, 0);
    DestroyHeap(h);
    hle::Return(cpu, h);
}
SNX_HLE("coreinit", MEMAllocFromFrmHeapEx) {
    FrmHeap* h = AsFrm(hle::ArgU32(cpu, 0));
    const uint32_t addr = h ? h->Alloc(hle::ArgU32(cpu, 1), hle::ArgS32(cpu, 2)) : 0;
    if (!addr || hle::ArgU32(cpu, 1) >= kTraceAllocSize)
        SNX_INFO("heap", "MEMAllocFromFrmHeapEx(0x%08x, 0x%x, %d) -> 0x%08x (lr=0x%08x)", hle::ArgU32(cpu, 0),
                 hle::ArgU32(cpu, 1), hle::ArgS32(cpu, 2), addr, cpu->lr);
    hle::Return(cpu, addr);
}
SNX_HLE("coreinit", MEMFreeToFrmHeap) {
    if (FrmHeap* h = AsFrm(hle::ArgU32(cpu, 0))) h->Free(hle::ArgU32(cpu, 1));
}
SNX_HLE("coreinit", MEMGetAllocatableSizeForFrmHeapEx) {
    FrmHeap* h = AsFrm(hle::ArgU32(cpu, 0));
    const uint32_t size = h ? h->AllocatableSize(hle::ArgS32(cpu, 1)) : 0;
    SNX_INFO("heap", "MEMGetAllocatableSizeForFrmHeapEx(0x%08x, %d) -> 0x%x (lr=0x%08x)", hle::ArgU32(cpu, 0),
             hle::ArgS32(cpu, 1), size, cpu->lr);
    hle::Return(cpu, size);
}

// Overlay arena: extra memory borrowed from the system, always backed here
// (memmap::kOverlay) because Splatoon uses 0xA0000000 whether or not it
// was enabled.
// void OSEnableOverlayArena(uint32 unknown, void** outStart, uint32* outSize)
namespace {
std::atomic<bool> g_overlay_enabled{false};
}
SNX_HLE("coreinit", OSEnableOverlayArena) {
    g_overlay_enabled = true;
    if (hle::ArgU32(cpu, 1)) Mem().Write<uint32_t>(hle::ArgU32(cpu, 1), memmap::kOverlay.base);
    if (hle::ArgU32(cpu, 2)) Mem().Write<uint32_t>(hle::ArgU32(cpu, 2), memmap::kOverlay.size);
    SNX_INFO("heap", "overlay arena enabled: 0x%08x (%u MiB)", memmap::kOverlay.base, memmap::kOverlay.size >> 20);
}
SNX_HLE("coreinit", OSIsEnabledOverlayArena) { hle::Return(cpu, g_overlay_enabled ? 1 : 0); }
SNX_HLE("coreinit", OSGetOverlayArenaRange) {
    if (hle::ArgU32(cpu, 0)) Mem().Write<uint32_t>(hle::ArgU32(cpu, 0), memmap::kOverlay.base);
    if (hle::ArgU32(cpu, 1)) Mem().Write<uint32_t>(hle::ArgU32(cpu, 1), memmap::kOverlay.size);
}

// --- Cache maintenance: coherent on the host --------------------------------
SNX_HLE("coreinit", DCFlushRange) {}
SNX_HLE("coreinit", DCFlushRangeNoSync) {}
SNX_HLE("coreinit", DCInvalidateRange) {}
SNX_HLE("coreinit", DCStoreRange) {}
SNX_HLE("coreinit", DCZeroRange) {
    if (void* p = hle::ArgPtr<void>(cpu, 0)) std::memset(p, 0, hle::ArgU32(cpu, 1));
}
SNX_HLE("coreinit", OSIsAddressRangeDCValid) { hle::Return(cpu, 1); }
SNX_HLE("coreinit", OSMemoryBarrier) { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
SNX_HLE("coreinit", OSCoherencyBarrier) { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
SNX_HLE("coreinit", OSEnforceInorderIO) { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

// --- Byte copies (byte-for-byte: endianness is irrelevant) -------------------
SNX_HLE("coreinit", memcpy) {
    std::memcpy(hle::ArgPtr<void>(cpu, 0), hle::ArgPtr<void>(cpu, 1), hle::ArgU32(cpu, 2));
}
SNX_HLE("coreinit", memmove) {
    std::memmove(hle::ArgPtr<void>(cpu, 0), hle::ArgPtr<void>(cpu, 1), hle::ArgU32(cpu, 2));
}
SNX_HLE("coreinit", memset) {
    std::memset(hle::ArgPtr<void>(cpu, 0), int(hle::ArgU32(cpu, 1) & 0xFF), hle::ArgU32(cpu, 2));
}
SNX_HLE("coreinit", OSBlockMove) {
    std::memmove(hle::ArgPtr<void>(cpu, 0), hle::ArgPtr<void>(cpu, 1), hle::ArgU32(cpu, 2));
    hle::Return(cpu, hle::ArgU32(cpu, 0));
}
SNX_HLE("coreinit", OSBlockSet) {
    std::memset(hle::ArgPtr<void>(cpu, 0), int(hle::ArgU32(cpu, 1) & 0xFF), hle::ArgU32(cpu, 2));
    hle::Return(cpu, hle::ArgU32(cpu, 0));
}

} // namespace splatnx::os
