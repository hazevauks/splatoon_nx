// SPDX-License-Identifier: MIT
// Time, alarms and diagnostic output (coreinit).
//
// Cafe timebase: 62.15625 MHz (248.625 MHz bus / 4).
// Switch system tick: 19.2 MHz.  62156250 / 19200000 = 3315 / 1024 exactly,
// so host ticks convert to Cafe ticks with an integer multiply + shift.
//
// OSGetTime counts from 2000-01-01 00:00:00; OSGetSystemTime from boot.
#include "common/log.h"
#include "os/coreinit/os_thread.h"
#include "os/coreinit/os_types.h"
#include "os/hle/hle.h"
#include "os/memory/guest_memory.h"

#include <switch.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <map>

namespace splatnx::os {

using namespace cafe;

namespace {

constexpr int64_t kCafeTicksPerSecond = 62156250;
constexpr int64_t kUnixTo2000 = 946684800;

int64_t CafeSystemTicks() {
    return int64_t((unsigned __int128)armGetSystemTick() * 3315 >> 10);
}

int64_t CafeTimeOffset() {
    // Computed once: wall clock at first use minus the monotonic tick count.
    static const int64_t offset = (int64_t(std::time(nullptr)) - kUnixTo2000) * kCafeTicksPerSecond - CafeSystemTicks();
    return offset;
}

int64_t CafeTime() { return CafeTimeOffset() + CafeSystemTicks(); }

int64_t CafeTicksToNs(int64_t ticks) {
    return ticks <= 0 ? 0 : int64_t((__int128)ticks * 1000000000 / kCafeTicksPerSecond);
}

} // namespace

SNX_HLE("coreinit", OSGetTime) { hle::Return64(cpu, uint64_t(CafeTime())); }
SNX_HLE("coreinit", OSGetSystemTime) { hle::Return64(cpu, uint64_t(CafeSystemTicks())); }
SNX_HLE("coreinit", OSGetTick) { hle::Return(cpu, uint32_t(CafeTime())); }

struct OSCalendarTime {
    be<int32_t> sec, min, hour, mday, mon, year, wday, yday, msec, usec;
};
static_assert(sizeof(OSCalendarTime) == 0x28);

// void OSTicksToCalendarTime(OSTime ticks /* r3:r4 */, OSCalendarTime* out /* r5 */)
SNX_HLE("coreinit", OSTicksToCalendarTime) {
    const int64_t ticks = int64_t(hle::ArgU64(cpu, 0));
    auto* out = hle::ArgPtr<OSCalendarTime>(cpu, 2);
    if (!out) return;
    const int64_t total_us = int64_t((__int128)ticks * 1000000 / kCafeTicksPerSecond);
    const std::time_t unix_secs = std::time_t(total_us / 1000000 + kUnixTo2000);
    std::tm tm{};
    gmtime_r(&unix_secs, &tm);
    out->sec = tm.tm_sec;
    out->min = tm.tm_min;
    out->hour = tm.tm_hour;
    out->mday = tm.tm_mday;
    out->mon = tm.tm_mon;
    out->year = tm.tm_year + 1900;
    out->wday = tm.tm_wday;
    out->yday = tm.tm_yday;
    out->msec = int32_t((total_us / 1000) % 1000);
    out->usec = int32_t(total_us % 1000);
}

// ===========================================================================
// Alarms: one host thread owns a time-ordered queue and runs callbacks on a
// private guest stack (Cafe runs them in the alarm interrupt context).
// ===========================================================================
namespace {

class AlarmScheduler {
public:
    static AlarmScheduler& Get() {
        static AlarmScheduler s;
        return s;
    }

    void Set(uint32_t alarm, int64_t fire_at, int64_t period, uint32_t callback) {
        EnsureThread();
        mutexLock(&m_);
        RemoveLocked(alarm);
        auto* a = Mem().Ptr<OSAlarm>(alarm);
        a->callback = callback;
        a->next_fire = uint64_t(fire_at);
        a->period = uint64_t(period);
        a->state = 1;   // set
        queue_.emplace(fire_at, alarm);
        condvarWakeOne(&cv_);
        mutexUnlock(&m_);
    }

    bool Cancel(uint32_t alarm) {
        mutexLock(&m_);
        const bool removed = RemoveLocked(alarm);
        if (removed) Mem().Ptr<OSAlarm>(alarm)->state = 0;
        mutexUnlock(&m_);
        return removed;
    }

    void CancelGroup(uint32_t group) {
        mutexLock(&m_);
        for (auto it = queue_.begin(); it != queue_.end();) {
            if (uint32_t(Mem().Ptr<OSAlarm>(it->second)->group) == group) it = queue_.erase(it);
            else ++it;
        }
        mutexUnlock(&m_);
    }

private:
    AlarmScheduler() {
        mutexInit(&m_);
        condvarInit(&cv_);
    }

    bool RemoveLocked(uint32_t alarm) {
        for (auto it = queue_.begin(); it != queue_.end(); ++it) {
            if (it->second == alarm) {
                queue_.erase(it);
                return true;
            }
        }
        return false;
    }

    void EnsureThread() {
        if (started_) return;
        started_ = true;
        stack_top_ = Mem().RuntimeAlloc(kGuestStackSize, 16) + kGuestStackSize;
        // Priority just above the default game threads: alarms are timing-critical.
        threadCreate(&thread_, &AlarmScheduler::Entry, this, nullptr, kHostStackSize, 0x23, -2);
        threadStart(&thread_);
    }

    static void Entry(void* arg) { static_cast<AlarmScheduler*>(arg)->Run(); }

    void Run() {
        GuestCPU cpu;
        mutexLock(&m_);
        for (;;) {
            if (queue_.empty()) {
                condvarWait(&cv_, &m_);
                continue;
            }
            const auto [fire_at, alarm] = *queue_.begin();
            const int64_t now = CafeTime();
            if (fire_at > now) {
                condvarWaitTimeout(&cv_, &m_, uint64_t(CafeTicksToNs(fire_at - now)));
                continue;
            }
            queue_.erase(queue_.begin());
            auto* a = Mem().Ptr<OSAlarm>(alarm);
            const uint32_t callback = a->callback;
            const int64_t period = int64_t(uint64_t(a->period));
            if (period > 0) {
                a->next_fire = uint64_t(fire_at + period);
                queue_.emplace(fire_at + period, alarm);
            } else {
                a->state = 0;
            }
            mutexUnlock(&m_);

            PrepareCallbackCPU(cpu, stack_top_);
            cpu.r[3] = alarm;
            cpu.r[4] = 0;   // OSContext* — not emulated
            hle::CallGuest(&cpu, callback);

            mutexLock(&m_);
        }
    }

    static constexpr uint32_t kGuestStackSize = 64 * 1024;
    Mutex m_{};
    CondVar cv_{};
    std::multimap<int64_t, uint32_t> queue_;
    ::Thread thread_{};
    bool started_ = false;
    uint32_t stack_top_ = 0;
};

} // namespace

SNX_HLE("coreinit", OSCreateAlarm) {
    auto* a = hle::ArgPtr<OSAlarm>(cpu, 0);
    if (!a) return;
    std::memset(static_cast<void*>(a), 0, sizeof(OSAlarm));
    a->tag = kAlarmTag;
}

// BOOL OSSetAlarm(OSAlarm*, OSTime delay /* r5:r6 */, callback /* r7 */)
SNX_HLE("coreinit", OSSetAlarm) {
    const int64_t delay = int64_t(hle::ArgU64(cpu, 2));
    AlarmScheduler::Get().Set(hle::ArgU32(cpu, 0), CafeTime() + delay, 0, hle::ArgU32(cpu, 4));
    hle::Return(cpu, 1);
}

// BOOL OSSetPeriodicAlarm(OSAlarm*, OSTime start /* r5:r6 */, OSTime period /* r7:r8 */, callback /* r9 */)
SNX_HLE("coreinit", OSSetPeriodicAlarm) {
    const int64_t start = int64_t(hle::ArgU64(cpu, 2));
    const int64_t period = int64_t(hle::ArgU64(cpu, 4));
    AlarmScheduler::Get().Set(hle::ArgU32(cpu, 0), start, period, hle::ArgU32(cpu, 6));
    hle::Return(cpu, 1);
}

SNX_HLE("coreinit", OSCancelAlarm) { hle::Return(cpu, AlarmScheduler::Get().Cancel(hle::ArgU32(cpu, 0))); }
SNX_HLE("coreinit", OSCancelAlarms) { AlarmScheduler::Get().CancelGroup(hle::ArgU32(cpu, 0)); }
SNX_HLE("coreinit", OSSetAlarmUserData) { hle::ArgPtr<OSAlarm>(cpu, 0)->user_data = hle::ArgU32(cpu, 1); }
SNX_HLE("coreinit", OSGetAlarmUserData) { hle::Return(cpu, hle::ArgPtr<OSAlarm>(cpu, 0)->user_data); }

// ===========================================================================
// Diagnostics
// ===========================================================================
namespace {

/// Minimal printf over guest varargs: the PPC EABI passes the first 8 integer
/// args in r3..r10 and doubles in f1..f8. Strings are guest pointers.
std::string FormatGuest(const char* fmt, const GuestCPU* cpu, int first_int_reg) {
    std::string out;
    int ireg = first_int_reg, freg = 1;
    for (const char* p = fmt; *p; ++p) {
        if (*p != '%') {
            out += *p;
            continue;
        }
        std::string spec = "%";
        ++p;
        while (*p && std::strchr("-+ #0123456789.lhzjt", *p)) spec += *p++;
        if (!*p) break;
        spec += *p;
        char buf[256];
        const uint32_t iv = ireg < 11 ? cpu->r[ireg] : 0;
        switch (*p) {
        case '%': out += '%'; continue;
        case 's': {
            const char* s = Mem().Ptr<const char>(iv);
            out += s ? s : "(null)";
            ++ireg;
            continue;
        }
        case 'f': case 'g': case 'e': case 'F': case 'G': case 'E':
            std::snprintf(buf, sizeof(buf), spec.c_str(), freg < 9 ? cpu->f[freg] : 0.0);
            ++freg;
            break;
        default:
            if (spec.find("ll") != std::string::npos) {   // 64-bit: aligned register pair
                if ((ireg - 3) & 1) ++ireg;
                const uint64_t v = ireg < 10 ? (uint64_t(cpu->r[ireg]) << 32) | cpu->r[ireg + 1] : 0;
                std::snprintf(buf, sizeof(buf), spec.c_str(), (unsigned long long)v);
                ireg += 2;
            } else {
                std::snprintf(buf, sizeof(buf), spec.c_str(), iv);
                ++ireg;
            }
            break;
        }
        out += buf;
    }
    return out;
}

} // namespace

SNX_HLE("coreinit", OSReport) {
    const char* fmt = hle::ArgPtr<const char>(cpu, 0);
    if (fmt) SNX_INFO("guest", "%s", FormatGuest(fmt, cpu, 4).c_str());
}
SNX_HLE("coreinit", COSWarn) {
    const char* fmt = hle::ArgPtr<const char>(cpu, 1);
    if (fmt) SNX_WARN("guest", "%s", FormatGuest(fmt, cpu, 5).c_str());
}
SNX_HLE("coreinit", OSConsoleWrite) {
    const char* s = hle::ArgPtr<const char>(cpu, 0);
    if (s) SNX_INFO("guest", "%.*s", int(hle::ArgU32(cpu, 1)), s);
}
// OSVReport takes a va_list (guest struct) — log the format string only for now.
SNX_HLE("coreinit", OSVReport) {
    if (const char* fmt = hle::ArgPtr<const char>(cpu, 0)) SNX_INFO("guest", "(v) %s", fmt);
}
SNX_HLE("coreinit", OSPanic) {
    const char* file = hle::ArgPtr<const char>(cpu, 0);
    const char* fmt = hle::ArgPtr<const char>(cpu, 2);
    SNX_ERROR("guest", "OSPanic %s:%u: %s", file ? file : "?", hle::ArgU32(cpu, 1),
              fmt ? FormatGuest(fmt, cpu, 6).c_str() : "");
    hle::LogGuestBacktrace(cpu);
    svcBreak(BreakReason_Panic, 0, 0);
}

SNX_HLE("coreinit", OSIsDebuggerPresent) { hle::Return(cpu, 0); }
SNX_HLE("coreinit", OSIsDebuggerInitialized) { hle::Return(cpu, 0); }
SNX_HLE("coreinit", OSGetSecurityLevel) { hle::Return(cpu, 0); }   // retail

} // namespace splatnx::os
