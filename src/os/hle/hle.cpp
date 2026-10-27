// SPDX-License-Identifier: MIT
#include "os/hle/hle.h"

#include "common/log.h"
#include "loader/rpx.h"
#include "os/coreinit/os_thread.h"
#include "os/coreinit/os_types.h"

#include <atomic>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace splatnx::hle {

namespace {

std::string Key(std::string_view module, std::string_view symbol) {
    std::string k;
    k.reserve(module.size() + 1 + symbol.size());
    k.append(module).append(1, '.').append(symbol);
    return k;
}

// Function-local statics: AutoRegister runs during static initialisation,
// before any namespace-scope container in this TU would be guaranteed alive.
struct Registry {
    std::shared_mutex mutex;
    std::unordered_map<std::string, HleFn> functions;
    std::unordered_map<std::string, uint32_t> data_imports;   // module.symbol -> variable value
    std::unordered_map<uint32_t, HleFn> by_address;          // import stubs + host thunks
    std::unordered_map<uint32_t, std::string> stub_names;    // for diagnostics
    std::unordered_map<std::string, uint32_t> export_thunks; // OSDynLoad_FindExport results
    std::unordered_set<std::string> warned;
};

Registry& R() {
    static Registry r;
    return r;
}

thread_local const char* tls_import_name = nullptr;

// Last HLE call of every host thread, read by the watchdog from another
// thread (hence atomics). Records are leaked: one per thread ever created.
struct CallTrace {
    std::atomic<const char*> import{nullptr};
    std::atomic<uint32_t> lr{0};
    std::atomic<uint32_t> guest_thread{0};
    std::atomic<bool> inside{false};
    std::atomic<uint64_t> calls{0};
    uint64_t calls_at_last_report = 0;   // watchdog thread only
};
std::mutex g_trace_mutex;
std::vector<CallTrace*> g_traces;
std::atomic<uint64_t> g_total_calls{0};

CallTrace& Trace() {
    thread_local CallTrace* t = [] {
        auto* p = new CallTrace;
        std::lock_guard lock(g_trace_mutex);
        g_traces.push_back(p);
        return p;
    }();
    return *t;
}

void UnimplementedStub(GuestCPU* cpu) {
    const char* name = tls_import_name ? tls_import_name : "<unknown import>";
    {
        auto& r = R();
        std::unique_lock lock(r.mutex);
        if (!r.warned.insert(name).second) {
            cpu->r[3] = 0;
            return;
        }
    }
    SNX_WARN("hle", "unimplemented: %s (lr=0x%08x) -> returning 0", name, cpu->lr);
    cpu->r[3] = 0;
}

} // namespace

void Register(std::string_view module, std::string_view symbol, HleFn fn) {
    auto& r = R();
    std::unique_lock lock(r.mutex);
    r.functions[Key(module, symbol)] = fn;
}

HleFn Find(std::string_view module, std::string_view symbol) {
    auto& r = R();
    std::shared_lock lock(r.mutex);
    auto it = r.functions.find(Key(module, symbol));
    return it == r.functions.end() ? nullptr : it->second;
}

HleFn FindOrStub(std::string_view module, std::string_view symbol) {
    HleFn fn = Find(module, symbol);
    return fn ? fn : &UnimplementedStub;
}

void BindImports(const loader::RpxImage& image) {
    auto& r = R();
    int bound = 0, missing = 0;
    auto bind = [&](uint32_t addr, const std::string& module, const std::string& name) {
        HleFn fn = Find(module, name);
        std::unique_lock lock(r.mutex);
        r.stub_names[addr] = Key(module, name);
        r.by_address[addr] = fn ? fn : &UnimplementedStub;
        return fn != nullptr;
    };
    auto write_data = [&](uint32_t addr, const std::string& module, const std::string& name) {
        uint32_t value = 0;
        bool known;
        {
            std::shared_lock lock(r.mutex);
            auto it = r.data_imports.find(Key(module, name));
            known = it != r.data_imports.end();
            if (known) value = it->second;
        }
        if (!known) SNX_WARN("hle", "data import %s.%s has no value (left 0)", module.c_str(), name.c_str());
        if (os::Mem().IsCommitted(addr, 4)) os::Mem().Write<uint32_t>(addr, value);
    };

    // Loader-area stubs (0xC000xxxx): what relocated data pointers resolve to.
    for (const auto& imp : image.Imports()) {
        if (imp.is_data) write_data(imp.stub_addr, imp.module, imp.name);
        else bind(imp.stub_addr, imp.module, imp.name);
    }
    // Pre-link aliases: what the recompiled code actually calls / reads.
    int data = 0;
    for (const auto& a : image.ImportAliases()) {
        if (a.is_data) {
            write_data(a.address, a.module, a.name);
            ++data;
        } else {
            (bind(a.address, a.module, a.name) ? bound : missing)++;
        }
    }
    SNX_INFO("hle", "imports: %d trampolines implemented, %d stubbed, %d data variables", bound, missing, data);
}

HleFn FindByStubAddress(uint32_t guest_addr) {
    auto& r = R();
    std::shared_lock lock(r.mutex);
    auto it = r.by_address.find(guest_addr);
    return it == r.by_address.end() ? nullptr : it->second;
}

void RegisterDataImport(std::string_view module, std::string_view symbol, uint32_t value) {
    auto& r = R();
    std::unique_lock lock(r.mutex);
    r.data_imports[Key(module, symbol)] = value;
}

uint32_t MakeHostThunk(HleFn fn) {
    // 8 bytes per thunk; the contents are never executed, only the address
    // is used as a key. Fill with `blr` so a disassembler shows something sane.
    const uint32_t addr = os::Mem().RuntimeAlloc(8, 8);
    if (!addr) return 0;
    os::Mem().Write<uint32_t>(addr, 0x4E800020u);
    auto& r = R();
    std::unique_lock lock(r.mutex);
    r.by_address[addr] = fn;
    return addr;
}

uint32_t ExportAddress(std::string_view module, std::string_view symbol, bool is_data) {
    auto& r = R();
    const std::string key = Key(module, symbol);
    uint32_t data_value = 0;
    {
        std::shared_lock lock(r.mutex);
        if (auto it = r.export_thunks.find(key); it != r.export_thunks.end()) return it->second;
        if (is_data) {
            auto it = r.data_imports.find(key);
            if (it == r.data_imports.end()) return 0;
            data_value = it->second;
        }
    }
    uint32_t addr;
    if (is_data) {
        // The variable itself: a word in the runtime region holding its value.
        addr = os::Mem().RuntimeAlloc(4, 4);
        if (addr) os::Mem().Write<uint32_t>(addr, data_value);
    } else {
        addr = MakeHostThunk(FindOrStub(module, symbol));
    }
    if (!addr) return 0;
    std::unique_lock lock(r.mutex);
    r.stub_names[addr] = key;
    return r.export_thunks.emplace(key, addr).first->second;   // a racing duplicate just leaks 8 bytes
}

void CallGuest(GuestCPU* cpu, uint32_t addr) {
    if (HleFn fn = FindByStubAddress(addr)) {
        auto& r = R();
        {
            std::shared_lock lock(r.mutex);
            auto it = r.stub_names.find(addr);
            tls_import_name = it == r.stub_names.end() ? nullptr : it->second.c_str();
        }
        CallTrace& t = Trace();
        t.import.store(tls_import_name, std::memory_order_relaxed);
        t.lr.store(cpu->lr, std::memory_order_relaxed);
        t.guest_thread.store(os::CurrentThreadGuestAddr(), std::memory_order_relaxed);
        t.calls.fetch_add(1, std::memory_order_relaxed);
        t.inside.store(true, std::memory_order_relaxed);
        g_total_calls.fetch_add(1, std::memory_order_relaxed);
        fn(cpu);
        t.inside.store(false, std::memory_order_relaxed);
        return;
    }
    splatnx_guest_call(cpu, addr);
}

uint64_t TotalCalls() { return g_total_calls.load(std::memory_order_relaxed); }

void LogCallTraces() {
    std::lock_guard lock(g_trace_mutex);
    for (CallTrace* t : g_traces) {
        const uint64_t calls = t->calls.load(std::memory_order_relaxed);
        if (!calls) continue;
        const uint32_t thread = t->guest_thread.load(std::memory_order_relaxed);
        const char* name = "";
        if (thread && os::Mem().IsCommitted(thread, sizeof(os::cafe::OSThread))) {
            const uint32_t name_ptr = os::Mem().Ptr<os::cafe::OSThread>(thread)->name;
            if (name_ptr && os::Mem().IsCommitted(name_ptr, 1)) name = os::Mem().Ptr<const char>(name_ptr);
        }
        const char* import = t->import.load(std::memory_order_relaxed);
        SNX_INFO("watchdog", "  thread 0x%08x %-24.24s %s %s (lr=0x%08x) +%llu calls", thread, name,
                 t->inside.load(std::memory_order_relaxed) ? "IN  " : "last", import ? import : "?",
                 t->lr.load(std::memory_order_relaxed),
                 static_cast<unsigned long long>(calls - t->calls_at_last_report));
        t->calls_at_last_report = calls;
    }
}

void LogGuestBacktrace(const GuestCPU* cpu) {
    SNX_ERROR("guest", "backtrace: lr=0x%08x r1=0x%08x", cpu->lr, cpu->r[1]);
    uint32_t sp = cpu->r[1];
    for (int depth = 0; depth < 32; ++depth) {
        if (sp & 3 || !os::Mem().IsCommitted(sp, 8)) break;
        const uint32_t next = os::Mem().Read<uint32_t>(sp);
        if (next <= sp || next & 3 || !os::Mem().IsCommitted(next, 8)) break;
        SNX_ERROR("guest", "  #%02d 0x%08x", depth, os::Mem().Read<uint32_t>(next + 4));
        sp = next;
    }
}

} // namespace splatnx::hle

// ---------------------------------------------------------------------------
// RebrewU runtime entry points
// ---------------------------------------------------------------------------
extern "C" {

void rebrewu_register_import(const char* module, const char* symbol, RebrewuThunkFn fn) {
    splatnx::hle::Register(module, symbol, fn);
}

// NOTE(perf): generated code calls this with string literals on every import
// call. Fine for bring-up; for release patch the codegen to cache the
// resolved pointer per call site (static local) — see docs/architecture.md.
void rebrewu_call_import(const char* module, const char* symbol, GuestCPU* cpu) {
    using namespace splatnx::hle;
    thread_local std::string name_buf;
    HleFn fn = Find(module, symbol);
    if (!fn) {
        name_buf.assign(module).append(1, '.').append(symbol);
        tls_import_name = name_buf.c_str();
        fn = FindOrStub(module, symbol);
    }
    fn(cpu);
}

} // extern "C"
