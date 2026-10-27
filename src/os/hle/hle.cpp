// SPDX-License-Identifier: MIT
#include "os/hle/hle.h"

#include "common/log.h"
#include "loader/rpx.h"

#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>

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
    std::unordered_map<std::string, uint32_t> data_imports;
    std::unordered_map<uint32_t, HleFn> by_address;          // import stubs + host thunks
    std::unordered_map<uint32_t, std::string> stub_names;    // for diagnostics
    std::unordered_set<std::string> warned;
};

Registry& R() {
    static Registry r;
    return r;
}

thread_local const char* tls_import_name = nullptr;

void UnimplementedStub(GuestCPU* cpu) {
    const char* name = tls_import_name ? tls_import_name : "<unknown import>";
    {
        auto& r = R();
        std::unique_lock lock(r.mutex);
        if (!r.warned.insert(name).second) {
            cpu->gpr[3] = 0;
            return;
        }
    }
    SNX_WARN("hle", "unimplemented: %s (lr=0x%08x) -> returning 0", name, cpu->lr);
    cpu->gpr[3] = 0;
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

void BindImportStubs(const loader::RpxImage& image) {
    auto& r = R();
    int bound = 0, missing = 0;
    for (const auto& imp : image.Imports()) {
        if (imp.is_data) continue;
        HleFn fn = Find(imp.module, imp.name);
        std::unique_lock lock(r.mutex);
        r.stub_names[imp.stub_addr] = Key(imp.module, imp.name);
        r.by_address[imp.stub_addr] = fn ? fn : &UnimplementedStub;
        (fn ? bound : missing)++;
    }
    SNX_INFO("hle", "import stubs: %d implemented, %d stubbed", bound, missing);
}

HleFn FindByStubAddress(uint32_t guest_addr) {
    auto& r = R();
    std::shared_lock lock(r.mutex);
    auto it = r.by_address.find(guest_addr);
    return it == r.by_address.end() ? nullptr : it->second;
}

void RegisterDataImport(std::string_view module, std::string_view symbol, uint32_t guest_addr) {
    auto& r = R();
    std::unique_lock lock(r.mutex);
    r.data_imports[Key(module, symbol)] = guest_addr;
}

uint32_t FindDataImport(std::string_view module, std::string_view symbol) {
    auto& r = R();
    std::shared_lock lock(r.mutex);
    auto it = r.data_imports.find(Key(module, symbol));
    return it == r.data_imports.end() ? 0 : it->second;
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

void CallGuest(GuestCPU* cpu, uint32_t addr) {
    if (HleFn fn = FindByStubAddress(addr)) {
        auto& r = R();
        {
            std::shared_lock lock(r.mutex);
            auto it = r.stub_names.find(addr);
            tls_import_name = it == r.stub_names.end() ? nullptr : it->second.c_str();
        }
        fn(cpu);
        return;
    }
    splatnx_guest_call(cpu, addr);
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

void rebrewu_init(void* /*mem*/, size_t /*mem_size*/) {
    // Guest memory is owned by os::GuestMemory; nothing to do.
}

void rebrewu_shutdown(void) {}

// Weak default used in bootstrap mode (no generated code linked).
__attribute__((weak)) void splatnx_guest_call(GuestCPU* cpu, uint32_t addr) {
    SNX_ERROR("hle", "no recompiled code for guest function 0x%08x (lr=0x%08x)", addr, cpu->lr);
}

} // extern "C"
