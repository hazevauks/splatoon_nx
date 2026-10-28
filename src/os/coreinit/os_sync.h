// SPDX-License-Identifier: MIT
// Cafe OS synchronisation primitives on top of libnx Mutex/CondVar.
//
// Cafe                         Host implementation
// ---------------------------  ------------------------------------------------
// OSMutex (recursive, owned)   RecursiveMutex {Mutex, owner Handle, depth}
// OSFastMutex                  same as OSMutex (also recursive on Cafe)
// OSCondition                  CondVar; OSWaitCond fully releases the
//                              recursive mutex and restores its depth
// OSSemaphore                  Mutex + CondVar + count (count mirrored in guest)
// OSEvent (auto/manual reset)  Mutex + CondVar + signalled flag
// OSMessageQueue               Mutex + 2 CondVars; ring buffer stays in guest
//                              memory (the game may inspect it)
// OSRendezvous                 atomic counter per core
// OSDisable/RestoreInterrupts  one process-wide recursive "big lock"
//
// Host objects are kept in a side table keyed by the guest object's address
// and created on first use (games occasionally lock a mutex they zero-
// initialised instead of calling OSInitMutex). OS*Init* resets the entry.
#pragma once

#include <cstdint>

namespace splatnx::os {

/// Drop every host object whose guest address lies in [base, base+size):
/// call when a heap block that may contain sync objects is freed and reused.
void ForgetSyncObjects(uint32_t base, uint32_t size);

/// Watchdog: owner (guest OSThread*, or 0x80000000|host handle) and
/// recursion depth of the OSMutex/OSFastMutex at `addr`; false if none exists.
bool DescribeMutex(uint32_t addr, uint32_t* owner_tag, uint32_t* depth);

} // namespace splatnx::os
