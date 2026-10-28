// SPDX-License-Identifier: MIT
// OSThread -> Horizon thread mapping.
//
// Cafe OS                                  Horizon (libnx)
// ---------------------------------------  ------------------------------------
// 3 Espresso cores, core 1 = main core     4 A57 cores; apps get cores 0-2
//                                          (core 3 belongs to the system)
// priority 0 (highest) .. 31, default 16   0x1C..0x3B for apps, lower = higher;
//                                          libnx main thread runs at 0x2C
// cooperative per-core run queues with     preemptive, but a higher-priority
// strict priority                          runnable thread always wins its core
// affinity bits CPU0|CPU1|CPU2             svcSetThreadCoreMask(preferred, mask)
// thread created suspended                 threadCreate() is also "not started";
//                                          OSResumeThread -> threadStart()
// guest stack inside MEM2                  same (r1 points into guest memory),
//                                          plus a *host* stack for the
//                                          recompiled C++ call chain
//
// Pitfall: recompiled guest calls nest as host C++ calls, so host stack depth
// tracks guest call depth (recursive engine code, sead's heap walks...).
// Host stacks are sized generously (kHostStackSize).
#pragma once

#include "os/hle/guest_abi.h"

#include <cstdint>

namespace splatnx::os {

inline constexpr size_t kHostStackSize = 4 * 1024 * 1024;

struct GuestThread;

/// Called once at boot: creates the OSThread for the calling (main) host
/// thread so OSGetCurrentThread works before the game creates any thread.
void InitThreading(uint32_t sda_base, uint32_t sda2_base);

/// Run the RPX entry point on a new guest main thread (core 1, like Cafe)
/// and block until it exits.
int RunMainThread(uint32_t entry_point, uint32_t stack_size, int argc, uint32_t argv);

/// Host-side record of the currently running guest thread (never null on a
/// guest thread; null on pure host threads such as the audio renderer).
GuestThread* CurrentThread();
GuestCPU* CurrentCPU();

/// Watchdog: one line per running guest thread with lr/r1/r3/r30/r31 and,
/// when it holds an lwarx reservation, the polled address and its value
/// (a thread spinning on a lock shows the lock word here).
void LogGuestThreadStates();
uint32_t CurrentThreadGuestAddr();

/// Initialise a CPU state for a host-owned thread that calls into guest code
/// (alarm callbacks, audio frame callbacks): SDA bases + the given stack.
void PrepareCallbackCPU(GuestCPU& cpu, uint32_t stack_top);

/// Map a Cafe priority (0..31) to a Horizon priority.
int ToHorizonPriority(int cafe_priority);

/// Cafe core id of the calling thread (0..2).
uint32_t CurrentCoreId();

} // namespace splatnx::os
