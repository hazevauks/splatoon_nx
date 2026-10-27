// SPDX-License-Identifier: MIT
// Guest-memory layouts of coreinit objects we touch from the host.
//
// Layouts follow the public Cafe SDK headers as documented by decaf-emu/wut.
// Only fields the HLE reads or writes are named; everything else is padding
// so the sizes stay exact. All fields are big-endian (`be<T>`).
//
// Design rule: the *guest* object is the identity (its address is the key),
// while the actual synchronisation primitive lives host-side in a side table
// (os_sync.cpp). The guest struct is kept plausible (tag, name, counters) for
// game code and debuggers that peek at it.
#pragma once

#include "common/bswap.h"

#include <cstddef>
#include <cstdint>

namespace splatnx::os::cafe {

// --- OSThread (0x6A0) -------------------------------------------------------
inline constexpr uint32_t kThreadTag = 0x74487244;   // 'tHrD'

enum ThreadState : uint8_t { kThreadNone = 0, kThreadReady = 1, kThreadRunning = 2, kThreadWaiting = 4, kThreadMoribund = 8 };

enum ThreadAttr : uint8_t {
    kAffinityCpu0 = 1 << 0, kAffinityCpu1 = 1 << 1, kAffinityCpu2 = 1 << 2, kAffinityAny = 7,
    kAttrDetached = 1 << 3, kAttrStackUsage = 1 << 5,
};

struct OSThread {
    uint8_t context[0x320];                 // OSContext (saved PPC registers) — unused by HLE
    be<uint32_t> tag;                       // 0x320
    uint8_t state;                          // 0x324
    uint8_t attr;                           // 0x325
    be<uint16_t> id;                        // 0x326
    be<int32_t> suspend_counter;            // 0x328
    be<int32_t> priority;                   // 0x32C
    be<int32_t> base_priority;              // 0x330
    be<int32_t> exit_value;                 // 0x334
    uint8_t _pad0[0x394 - 0x338];
    be<uint32_t> stack_start;               // 0x394
    be<uint32_t> stack_end;                 // 0x398
    be<uint32_t> entry_point;               // 0x39C
    uint8_t _pad1[0x57C - 0x3A0];
    be<uint32_t> specific[0x10];            // 0x57C  OSGet/SetThreadSpecific
    uint8_t _pad2[0x5C0 - 0x5BC];
    be<uint32_t> name;                      // 0x5C0  const char*
    uint8_t _pad3[0x6A0 - 0x5C4];
};
static_assert(offsetof(OSThread, tag) == 0x320);
static_assert(offsetof(OSThread, entry_point) == 0x39C);
static_assert(offsetof(OSThread, specific) == 0x57C);
static_assert(offsetof(OSThread, name) == 0x5C0);
static_assert(sizeof(OSThread) == 0x6A0);

// --- Sync objects -----------------------------------------------------------
inline constexpr uint32_t kMutexTag = 0x6D557458;       // 'mUtX'
inline constexpr uint32_t kCondTag = 0x634E6456;        // 'cNdV'
inline constexpr uint32_t kSemaphoreTag = 0x73506852;   // 'sPhR'
inline constexpr uint32_t kEventTag = 0x65566E54;       // 'eVnT'
inline constexpr uint32_t kMsgQueueTag = 0x6D536751;    // 'mSgQ'
inline constexpr uint32_t kFastMutexTag = 0x664D7458;   // 'fMtX'
inline constexpr uint32_t kAlarmTag = 0x614C724D;       // 'aLrM'

struct OSMutex {               // 0x2C
    be<uint32_t> tag;
    be<uint32_t> name;
    uint8_t _unk[4];
    uint8_t queue[0x10];
    be<uint32_t> owner;        // OSThread*
    be<int32_t> count;
    uint8_t link[8];
};
static_assert(sizeof(OSMutex) == 0x2C);

struct OSCondition {           // 0x1C
    be<uint32_t> tag;
    be<uint32_t> name;
    uint8_t _unk[4];
    uint8_t queue[0x10];
};
static_assert(sizeof(OSCondition) == 0x1C);

struct OSSemaphore {           // 0x20
    be<uint32_t> tag;
    be<uint32_t> name;
    uint8_t _unk[4];
    be<int32_t> count;
    uint8_t queue[0x10];
};
static_assert(sizeof(OSSemaphore) == 0x20);

enum EventMode : uint32_t { kEventManualReset = 0, kEventAutoReset = 1 };

struct OSEvent {               // 0x24
    be<uint32_t> tag;
    be<uint32_t> name;
    uint8_t _unk[4];
    be<uint32_t> value;        // signalled?
    uint8_t queue[0x10];
    be<uint32_t> mode;
};
static_assert(sizeof(OSEvent) == 0x24);

struct OSMessage {             // 0x10
    be<uint32_t> message;
    be<uint32_t> args[3];
};

enum MessageFlags : uint32_t { kMsgNonBlocking = 0, kMsgBlocking = 1, kMsgHighPriority = 2 };

struct OSMessageQueue {        // 0x3C
    be<uint32_t> tag;
    be<uint32_t> name;
    uint8_t _unk[4];
    uint8_t send_queue[0x10];
    uint8_t recv_queue[0x10];
    be<uint32_t> messages;     // OSMessage*
    be<uint32_t> size;
    be<uint32_t> first;
    be<uint32_t> used;
};
static_assert(sizeof(OSMessageQueue) == 0x3C);

struct OSFastMutex {           // 0x2C
    be<uint32_t> tag;
    be<uint32_t> name;
    uint8_t _rest[0x2C - 8];
};

struct OSRendezvous {          // 0x10
    be<uint32_t> core[3];
    uint8_t _unk[4];
};

struct OSAlarm {               // 0x58
    be<uint32_t> tag;
    be<uint32_t> name;
    uint8_t _unk0[4];
    be<uint32_t> callback;     // void(*)(OSAlarm*, OSContext*)
    be<uint32_t> group;
    uint8_t _unk1[4];
    be<uint64_t> next_fire;
    uint8_t link[8];
    be<uint64_t> period;
    be<uint64_t> start;
    be<uint32_t> user_data;
    be<uint32_t> state;
    uint8_t thread_queue[0x10];
    be<uint32_t> alarm_queue;
    be<uint32_t> context;
};
static_assert(sizeof(OSAlarm) == 0x58);

} // namespace splatnx::os::cafe
