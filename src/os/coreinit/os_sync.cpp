// SPDX-License-Identifier: MIT
#include "os/coreinit/os_sync.h"

#include "common/log.h"
#include "os/coreinit/os_thread.h"
#include "os/coreinit/os_types.h"
#include "os/hle/hle.h"
#include "os/memory/guest_memory.h"

#include <switch.h>

#include <array>
#include <atomic>
#include <map>
#include <memory>

namespace splatnx::os {

using namespace cafe;

namespace {

// ---------------------------------------------------------------------------
// Host primitives
// ---------------------------------------------------------------------------
struct RecursiveMutex {
    Mutex m{};
    Handle owner = INVALID_HANDLE;
    uint32_t depth = 0;
    // Diagnostics only (watchdog): owning guest thread, or the host handle
    // with the top bit set for host threads (AX frame thread, alarms).
    std::atomic<uint32_t> owner_tag{0};

    void Tag() {
        const uint32_t guest = CurrentThreadGuestAddr();
        owner_tag.store(guest ? guest : (0x80000000u | uint32_t(owner)), std::memory_order_relaxed);
    }

    RecursiveMutex() { mutexInit(&m); }

    void Lock() {
        const Handle self = threadGetCurHandle();
        if (owner == self) {
            ++depth;
            return;
        }
        mutexLock(&m);
        owner = self;
        depth = 1;
        Tag();
    }
    bool TryLock() {
        const Handle self = threadGetCurHandle();
        if (owner == self) {
            ++depth;
            return true;
        }
        if (!mutexTryLock(&m)) return false;
        owner = self;
        depth = 1;
        Tag();
        return true;
    }
    void Unlock() {
        if (owner != threadGetCurHandle() || depth == 0) {
            SNX_WARN("sync", "unlock of mutex not owned by caller");
            return;
        }
        if (--depth == 0) {
            owner = INVALID_HANDLE;
            owner_tag.store(0, std::memory_order_relaxed);
            mutexUnlock(&m);
        }
    }
    /// Wait on `cv`, fully releasing the recursion (Cafe OSWaitCond semantics).
    void Wait(CondVar* cv) {
        const uint32_t saved = depth;
        owner = INVALID_HANDLE;
        depth = 0;
        owner_tag.store(0, std::memory_order_relaxed);
        condvarWait(cv, &m);
        owner = threadGetCurHandle();
        depth = saved;
        Tag();
    }
};

struct Cond {
    CondVar cv{};
    Cond() { condvarInit(&cv); }
};

struct Semaphore {
    Mutex m{};
    CondVar cv{};
    int32_t count = 0;
    Semaphore() { mutexInit(&m); condvarInit(&cv); }
};

struct Event {
    Mutex m{};
    CondVar cv{};
    bool signalled = false;
    bool auto_reset = false;
    Event() { mutexInit(&m); condvarInit(&cv); }
};

struct MsgQueue {
    Mutex m{};
    CondVar not_empty{}, not_full{};
    MsgQueue() { mutexInit(&m); condvarInit(&not_empty); condvarInit(&not_full); }
};

// ---------------------------------------------------------------------------
// Side table: guest address -> host object. Sharded to keep lock contention
// low (every OSLockMutex goes through here).
// NOTE(perf): a later optimisation is to store a host handle index inside the
// guest object's padding (e.g. OSMutex::_unk) and skip the map entirely.
// ---------------------------------------------------------------------------
template <typename T>
class SideTable {
public:
    T& Get(uint32_t addr) {
        Shard& s = shards_[ShardOf(addr)];
        mutexLock(&s.m);
        auto& slot = s.map[addr];
        if (!slot) slot = std::make_unique<T>();
        T& obj = *slot;
        mutexUnlock(&s.m);
        return obj;
    }
    /// Existing object or nullptr (never creates one).
    T* Find(uint32_t addr) {
        Shard& s = shards_[ShardOf(addr)];
        mutexLock(&s.m);
        auto it = s.map.find(addr);
        T* obj = it == s.map.end() ? nullptr : it->second.get();
        mutexUnlock(&s.m);
        return obj;
    }
    T& Reset(uint32_t addr) {
        Shard& s = shards_[ShardOf(addr)];
        mutexLock(&s.m);
        auto& slot = s.map[addr];
        slot = std::make_unique<T>();   // NOTE: leaks waiters of the old object (re-init while in use is a game bug)
        T& obj = *slot;
        mutexUnlock(&s.m);
        return obj;
    }
    void ForgetRange(uint32_t base, uint32_t size) {
        for (Shard& s : shards_) {
            mutexLock(&s.m);
            s.map.erase(s.map.lower_bound(base), s.map.lower_bound(base + size));
            mutexUnlock(&s.m);
        }
    }

private:
    struct Shard {
        Mutex m{};
        std::map<uint32_t, std::unique_ptr<T>> map;
        Shard() { mutexInit(&m); }
    };
    static size_t ShardOf(uint32_t addr) { return (addr >> 4) & 15; }
    std::array<Shard, 16> shards_;
};

SideTable<RecursiveMutex>& Mutexes() { static SideTable<RecursiveMutex> t; return t; }
SideTable<Cond>& Conds() { static SideTable<Cond> t; return t; }
SideTable<Semaphore>& Semaphores() { static SideTable<Semaphore> t; return t; }
SideTable<Event>& Events() { static SideTable<Event> t; return t; }
SideTable<MsgQueue>& Queues() { static SideTable<MsgQueue> t; return t; }

void MirrorMutexOwner(uint32_t addr, const RecursiveMutex& m) {
    auto* g = Mem().Ptr<OSMutex>(addr);
    g->owner = m.depth ? CurrentThreadGuestAddr() : 0;
    g->count = int32_t(m.depth);
}

constexpr uint64_t kCafeTicksPerSecond = 62156250;

} // namespace

bool DescribeMutex(uint32_t addr, uint32_t* owner_tag, uint32_t* depth) {
    RecursiveMutex* m = Mutexes().Find(addr);
    if (!m) return false;
    *owner_tag = m->owner_tag.load(std::memory_order_relaxed);
    *depth = m->depth;
    return true;
}

void ForgetSyncObjects(uint32_t base, uint32_t size) {
    Mutexes().ForgetRange(base, size);
    Conds().ForgetRange(base, size);
    Semaphores().ForgetRange(base, size);
    Events().ForgetRange(base, size);
    Queues().ForgetRange(base, size);
}

// ===========================================================================
// OSMutex / OSFastMutex / GHS libc locks
// ===========================================================================
SNX_HLE("coreinit", OSInitMutex) {
    const uint32_t addr = hle::ArgU32(cpu, 0);
    auto* g = Mem().Ptr<OSMutex>(addr);
    if (!g) return;
    std::memset(static_cast<void*>(g), 0, sizeof(OSMutex));
    g->tag = kMutexTag;
    Mutexes().Reset(addr);
}

SNX_HLE("coreinit", OSLockMutex) {
    const uint32_t addr = hle::ArgU32(cpu, 0);
    auto& m = Mutexes().Get(addr);
    m.Lock();
    MirrorMutexOwner(addr, m);
}

SNX_HLE("coreinit", OSTryLockMutex) {
    const uint32_t addr = hle::ArgU32(cpu, 0);
    auto& m = Mutexes().Get(addr);
    const bool ok = m.TryLock();
    if (ok) MirrorMutexOwner(addr, m);
    hle::Return(cpu, ok);
}

SNX_HLE("coreinit", OSUnlockMutex) {
    const uint32_t addr = hle::ArgU32(cpu, 0);
    auto& m = Mutexes().Get(addr);
    m.Unlock();
    MirrorMutexOwner(addr, m);
}

SNX_HLE("coreinit", OSFastMutex_Init) {
    const uint32_t addr = hle::ArgU32(cpu, 0);
    auto* g = Mem().Ptr<OSFastMutex>(addr);
    if (!g) return;
    std::memset(static_cast<void*>(g), 0, sizeof(OSFastMutex));
    g->tag = kFastMutexTag;
    g->name = hle::ArgU32(cpu, 1);
    Mutexes().Reset(addr);
}
SNX_HLE("coreinit", OSFastMutex_Lock) { Mutexes().Get(hle::ArgU32(cpu, 0)).Lock(); }
SNX_HLE("coreinit", OSFastMutex_TryLock) { hle::Return(cpu, Mutexes().Get(hle::ArgU32(cpu, 0)).TryLock()); }
SNX_HLE("coreinit", OSFastMutex_Unlock) { Mutexes().Get(hle::ArgU32(cpu, 0)).Unlock(); }

// GHS C runtime locks (malloc, stdio, C++ statics). __ghs_mtx_init receives a
// pointer to a pointer-sized slot; we only need its address as identity.
SNX_HLE("coreinit", __ghs_mtx_init) { Mutexes().Reset(hle::ArgU32(cpu, 0)); }
SNX_HLE("coreinit", __ghs_mtx_dst) {}
SNX_HLE("coreinit", __ghs_mtx_lock) { Mutexes().Get(hle::ArgU32(cpu, 0)).Lock(); }
SNX_HLE("coreinit", __ghs_mtx_unlock) { Mutexes().Get(hle::ArgU32(cpu, 0)).Unlock(); }

namespace {
RecursiveMutex& GhsGlobalLock() { static RecursiveMutex m; return m; }
RecursiveMutex& InterruptLock() { static RecursiveMutex m; return m; }
thread_local uint32_t tls_interrupts_disabled = 0;
}
SNX_HLE("coreinit", __ghsLock) { GhsGlobalLock().Lock(); }
SNX_HLE("coreinit", __ghsUnlock) { GhsGlobalLock().Unlock(); }
SNX_HLE("coreinit", __ghs_flock_file) { Mutexes().Get(0xFFFF0000u | (hle::ArgU32(cpu, 0) & 0xFFFF)).Lock(); }
SNX_HLE("coreinit", __ghs_funlock_file) { Mutexes().Get(0xFFFF0000u | (hle::ArgU32(cpu, 0) & 0xFFFF)).Unlock(); }

// Engines use interrupt disabling as a cheap per-core critical section. On a
// preemptive multi-core host the only safe equivalent is a global lock.
SNX_HLE("coreinit", OSDisableInterrupts) {
    InterruptLock().Lock();
    hle::Return(cpu, tls_interrupts_disabled++ == 0 ? 1 : 0);   // previous state: 1 = were enabled
}
SNX_HLE("coreinit", OSRestoreInterrupts) {
    if (tls_interrupts_disabled == 0) return;
    --tls_interrupts_disabled;
    InterruptLock().Unlock();
}

// ===========================================================================
// OSCondition
// ===========================================================================
SNX_HLE("coreinit", OSInitCond) {
    const uint32_t addr = hle::ArgU32(cpu, 0);
    auto* g = Mem().Ptr<OSCondition>(addr);
    if (!g) return;
    std::memset(static_cast<void*>(g), 0, sizeof(OSCondition));
    g->tag = kCondTag;
    Conds().Reset(addr);
}

SNX_HLE("coreinit", OSWaitCond) {
    auto& cond = Conds().Get(hle::ArgU32(cpu, 0));
    const uint32_t mutex_addr = hle::ArgU32(cpu, 1);
    auto& m = Mutexes().Get(mutex_addr);
    m.Wait(&cond.cv);
    MirrorMutexOwner(mutex_addr, m);
}

// Cafe's OSSignalCond wakes *all* waiters.
SNX_HLE("coreinit", OSSignalCond) { condvarWakeAll(&Conds().Get(hle::ArgU32(cpu, 0)).cv); }

// ===========================================================================
// OSSemaphore
// ===========================================================================
SNX_HLE("coreinit", OSInitSemaphore) {
    const uint32_t addr = hle::ArgU32(cpu, 0);
    auto* g = Mem().Ptr<OSSemaphore>(addr);
    if (!g) return;
    std::memset(static_cast<void*>(g), 0, sizeof(OSSemaphore));
    g->tag = kSemaphoreTag;
    g->count = hle::ArgS32(cpu, 1);
    Semaphores().Reset(addr).count = hle::ArgS32(cpu, 1);
}

SNX_HLE("coreinit", OSWaitSemaphore) {
    const uint32_t addr = hle::ArgU32(cpu, 0);
    auto& s = Semaphores().Get(addr);
    mutexLock(&s.m);
    while (s.count <= 0) condvarWait(&s.cv, &s.m);
    const int32_t prev = s.count--;
    Mem().Ptr<OSSemaphore>(addr)->count = s.count;
    mutexUnlock(&s.m);
    hle::Return(cpu, uint32_t(prev));
}

SNX_HLE("coreinit", OSSignalSemaphore) {
    const uint32_t addr = hle::ArgU32(cpu, 0);
    auto& s = Semaphores().Get(addr);
    mutexLock(&s.m);
    const int32_t prev = s.count++;
    Mem().Ptr<OSSemaphore>(addr)->count = s.count;
    condvarWakeOne(&s.cv);
    mutexUnlock(&s.m);
    hle::Return(cpu, uint32_t(prev));
}

// ===========================================================================
// OSEvent
// ===========================================================================
SNX_HLE("coreinit", OSInitEvent) {
    const uint32_t addr = hle::ArgU32(cpu, 0);
    auto* g = Mem().Ptr<OSEvent>(addr);
    if (!g) return;
    std::memset(static_cast<void*>(g), 0, sizeof(OSEvent));
    g->tag = kEventTag;
    g->value = hle::ArgU32(cpu, 1);
    g->mode = hle::ArgU32(cpu, 2);
    Event& e = Events().Reset(addr);
    e.signalled = hle::ArgU32(cpu, 1) != 0;
    e.auto_reset = hle::ArgU32(cpu, 2) == kEventAutoReset;
}

SNX_HLE("coreinit", OSSignalEvent) {
    const uint32_t addr = hle::ArgU32(cpu, 0);
    Event& e = Events().Get(addr);
    mutexLock(&e.m);
    e.signalled = true;
    if (e.auto_reset) condvarWakeOne(&e.cv);
    else condvarWakeAll(&e.cv);
    Mem().Ptr<OSEvent>(addr)->value = 1;
    mutexUnlock(&e.m);
}

SNX_HLE("coreinit", OSResetEvent) {
    const uint32_t addr = hle::ArgU32(cpu, 0);
    Event& e = Events().Get(addr);
    mutexLock(&e.m);
    e.signalled = false;
    Mem().Ptr<OSEvent>(addr)->value = 0;
    mutexUnlock(&e.m);
}

SNX_HLE("coreinit", OSWaitEvent) {
    const uint32_t addr = hle::ArgU32(cpu, 0);
    Event& e = Events().Get(addr);
    mutexLock(&e.m);
    while (!e.signalled) condvarWait(&e.cv, &e.m);
    if (e.auto_reset) {
        e.signalled = false;
        Mem().Ptr<OSEvent>(addr)->value = 0;
    }
    mutexUnlock(&e.m);
}

// BOOL OSWaitEventWithTimeout(OSEvent*, OSTime timeout /* r5:r6 */)
SNX_HLE("coreinit", OSWaitEventWithTimeout) {
    const uint32_t addr = hle::ArgU32(cpu, 0);
    const uint64_t ticks = hle::ArgU64(cpu, 2);
    const uint64_t timeout_ns = uint64_t((unsigned __int128)ticks * 1000000000ull / kCafeTicksPerSecond);
    const uint64_t deadline = armTicksToNs(armGetSystemTick()) + timeout_ns;

    Event& e = Events().Get(addr);
    mutexLock(&e.m);
    while (!e.signalled) {
        const uint64_t now = armTicksToNs(armGetSystemTick());
        if (now >= deadline) break;
        condvarWaitTimeout(&e.cv, &e.m, deadline - now);
    }
    const bool ok = e.signalled;
    if (ok && e.auto_reset) {
        e.signalled = false;
        Mem().Ptr<OSEvent>(addr)->value = 0;
    }
    mutexUnlock(&e.m);
    hle::Return(cpu, ok);
}

// ===========================================================================
// OSMessageQueue — ring buffer of OSMessage in guest memory
// ===========================================================================
SNX_HLE("coreinit", OSInitMessageQueue) {
    const uint32_t addr = hle::ArgU32(cpu, 0);
    auto* q = Mem().Ptr<OSMessageQueue>(addr);
    if (!q) return;
    std::memset(static_cast<void*>(q), 0, sizeof(OSMessageQueue));
    q->tag = kMsgQueueTag;
    q->messages = hle::ArgU32(cpu, 1);
    q->size = hle::ArgU32(cpu, 2);
    Queues().Reset(addr);
}

SNX_HLE("coreinit", OSSendMessage) {
    const uint32_t addr = hle::ArgU32(cpu, 0);
    const uint32_t msg_addr = hle::ArgU32(cpu, 1);
    const uint32_t flags = hle::ArgU32(cpu, 2);
    auto* q = Mem().Ptr<OSMessageQueue>(addr);
    MsgQueue& h = Queues().Get(addr);

    mutexLock(&h.m);
    while (q->used >= q->size) {
        if (!(flags & kMsgBlocking)) {
            mutexUnlock(&h.m);
            hle::Return(cpu, 0);
            return;
        }
        condvarWait(&h.not_full, &h.m);
    }
    uint32_t slot;
    if (flags & kMsgHighPriority) {   // jam at the front
        q->first = (q->first + q->size - 1) % q->size;
        slot = q->first;
    } else {
        slot = (q->first + q->used) % q->size;
    }
    std::memcpy(Mem().Ptr<OSMessage>(q->messages + slot * sizeof(OSMessage)), Mem().Ptr<OSMessage>(msg_addr),
                sizeof(OSMessage));
    q->used = q->used + 1;
    condvarWakeOne(&h.not_empty);
    mutexUnlock(&h.m);
    hle::Return(cpu, 1);
}

SNX_HLE("coreinit", OSReceiveMessage) {
    const uint32_t addr = hle::ArgU32(cpu, 0);
    const uint32_t msg_addr = hle::ArgU32(cpu, 1);
    const uint32_t flags = hle::ArgU32(cpu, 2);
    auto* q = Mem().Ptr<OSMessageQueue>(addr);
    MsgQueue& h = Queues().Get(addr);

    mutexLock(&h.m);
    while (q->used == 0) {
        if (!(flags & kMsgBlocking)) {
            mutexUnlock(&h.m);
            hle::Return(cpu, 0);
            return;
        }
        condvarWait(&h.not_empty, &h.m);
    }
    std::memcpy(Mem().Ptr<OSMessage>(msg_addr), Mem().Ptr<OSMessage>(q->messages + q->first * sizeof(OSMessage)),
                sizeof(OSMessage));
    q->first = (q->first + 1) % q->size;
    q->used = q->used - 1;
    condvarWakeOne(&h.not_full);
    mutexUnlock(&h.m);
    hle::Return(cpu, 1);
}

// ===========================================================================
// OSRendezvous — barrier across the three cores
// ===========================================================================
SNX_HLE("coreinit", OSInitRendezvous) {
    if (auto* r = hle::ArgPtr<OSRendezvous>(cpu, 0)) std::memset(static_cast<void*>(r), 0, sizeof(OSRendezvous));
}

// BOOL OSWaitRendezvous(OSRendezvous*, uint32 coreMask)
SNX_HLE("coreinit", OSWaitRendezvous) {
    auto* r = hle::ArgPtr<OSRendezvous>(cpu, 0);
    const uint32_t mask = hle::ArgU32(cpu, 1);
    const uint32_t core = CurrentCoreId();
    r->core[core] = 1;
    for (;;) {
        bool all = true;
        for (uint32_t c = 0; c < 3; ++c)
            if ((mask & (1u << c)) && r->core[c] == 0u) all = false;
        if (all) break;
        svcSleepThread(100000);   // 0.1 ms; rendezvous is only used at boot/shutdown
    }
    hle::Return(cpu, 1);
}

} // namespace splatnx::os
