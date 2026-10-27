// SPDX-License-Identifier: MIT
// Guest (Cafe OS) virtual address map as reproduced on the Switch.
//
// Recompiled code addresses guest memory as `mem_base + guest_addr` (32-bit
// guest pointers). We reserve one contiguous 4 GiB window of Switch virtual
// address space and back only the regions below with real memory; touching
// any other guest address faults immediately (a cheap, always-on bounds check).
//
// Addresses follow the console layout (Cemu's MMU map) so that pointers baked
// into the RPX (text at 0x02000000, data at 0x10000000, import stubs at
// 0xC0000000) work unchanged:
//
//   0x02000000  CODE        .text (kept readable: jump tables / literal pools)
//   0x10000000  DATA+MEM2   .rodata/.data/.bss then the MEM2 default heap.
//                            cos.xml <max_size> = 0x40000000 (1 GiB) for Splatoon
//   0x60000000  RUNTIME     host-owned guest objects: data imports, OSThread
//                            for the main thread, heap handles, thunk table
//   0xA0000000  OVERLAY     overlay arena: 448 MiB the system lends the app
//                            (OSEnableOverlayArena). Splatoon hardcodes this
//                            range for a sead heap and uses it unconditionally.
//   0xC0000000  LOADER      .fimport/.dimport stubs (0xC00066C0.. in Gambit.rpx)
//   0xE0000000  FG BUCKET   foreground bucket (MEMGetBaseHeapHandle(MEM_BASE_HEAP_FG))
//   0xF4000000  MEM1        32 MiB fast EDRAM on Wii U (MEM_BASE_HEAP_MEM1)
//   0xF8000000  SHARED      system fonts (OSGetSharedData)
//
// Budget (title-takeover mode gives ~3.2 GiB to the application):
//   ~1.6 GiB guest + deko3d pools (~512 MiB) + runtime ≈ 2.3 GiB. In applet
//   mode (album launch) only ~440 MiB exist — the runtime refuses to start.
#pragma once

#include <cstdint>

namespace splatnx::os::memmap {

struct Region {
    const char* name;
    uint32_t base;
    uint32_t size;
};

inline constexpr uint64_t kWindowSize = 0x1'0000'0000ull;   // full 32-bit guest space

inline constexpr Region kCode     {"code",     0x02000000u, 0x0E000000u};  // max; actual = text size rounded
inline constexpr Region kMem2     {"mem2",     0x10000000u, 0x40000000u};  // data + default heap
inline constexpr Region kRuntime  {"runtime",  0x60000000u, 0x04000000u};
inline constexpr Region kOverlay  {"overlay",  0xA0000000u, 0x1C000000u};
inline constexpr Region kLoader   {"loader",   0xC0000000u, 0x00100000u};
inline constexpr Region kFgBucket {"fgbucket", 0xE0000000u, 0x04000000u};
inline constexpr Region kMem1     {"mem1",     0xF4000000u, 0x02000000u};
inline constexpr Region kShared   {"shared",   0xF8000000u, 0x02000000u};

static_assert(kMem2.base + kMem2.size <= kRuntime.base);
static_assert(kRuntime.base + kRuntime.size <= kOverlay.base);
static_assert(kOverlay.base + kOverlay.size <= kLoader.base);
static_assert(kFgBucket.base + kFgBucket.size <= kMem1.base);
static_assert(kMem1.base + kMem1.size <= kShared.base);

/// Switch mapping granularity. Region bases/sizes must be multiples of it.
inline constexpr uint32_t kPageSize = 0x1000;

} // namespace splatnx::os::memmap
