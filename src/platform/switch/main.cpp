// SPDX-License-Identifier: MIT
// splatoon_nx — Switch entry point.
//
// Boot sequence
//   1. Require title-takeover (application) mode: the guest needs ~1.1 GiB.
//   2. Mount the game: sdmc:/switch/splatoon_nx/game.wua (read in place) or
//      an extracted folder sdmc:/switch/splatoon_nx/game/{code,content,meta}.
//   3. Reserve the 4 GiB guest window and commit the Cafe memory regions.
//   4. Parse Gambit.rpx, create the Cafe heaps, load sections + relocations,
//      bind import stubs to HLE functions.
//   5. Bring up deko3d, input and the GamePad-screen compositor.
//   6. With recompiled code linked (SPLATNX_HAS_GAME_CODE): run the RPX entry
//      point on the guest main thread. Without it: "bootstrap mode", a test
//      screen that exercises presentation, input and the screen modes.
#include "assets/vfs.h"
#include "assets/zarchive.h"
#include "common/log.h"
#include "gfx/deko/dk_renderer.h"
#include "gfx/gx2/gx2_api.h"
#include "input/gamepad_screen.h"
#include "input/input_mapper.h"
#include "input/vpad_hle.h"
#include "loader/rpx.h"
#include "os/coreinit/coreinit.h"
#include "os/coreinit/os_thread.h"
#include "os/hle/hle.h"
#include "os/memory/guest_memory.h"
#include "os/memory/memory_map.h"

#include <switch.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <optional>
#include <string>
#include <sys/stat.h>

using namespace splatnx;

namespace {

constexpr const char* kRoot = "sdmc:/switch/splatoon_nx";

struct App {
    assets::Vfs vfs;
    std::shared_ptr<assets::ZArchive> wua;
    std::optional<loader::RpxImage> rpx;
    gfx::DkRenderer renderer;
    input::InputMapper input;
    input::GamepadScreen screen;
};
App* g_app = nullptr;

#if defined(SPLATNX_HAS_GAME_CODE)
void RegisterGameCode();
#endif

bool FileExists(const std::string& path) {
    struct stat st;
    return stat(path.c_str(), &st) == 0;
}

void OpenLog() {
    mkdir(kRoot, 0777);
    mkdir((std::string(kRoot) + "/logs").c_str(), 0777);
    char name[96];
    const std::time_t now = std::time(nullptr);
    std::strftime(name, sizeof(name), "/logs/splatnx_%Y%m%d_%H%M%S.log", std::localtime(&now));
    if (std::FILE* f = std::fopen((std::string(kRoot) + name).c_str(), "w")) {
        setvbuf(f, nullptr, _IOLBF, 0);
        log::SetSink(f);
    }
}

/// Fatal error before graphics are up: print on the libnx console and wait.
[[noreturn]] void Fatal(const char* msg) {
    SNX_ERROR("boot", "%s", msg);
    consoleInit(nullptr);
    std::printf("splatoon_nx\n\n%s\n\nPress + to exit.\n", msg);
    PadState pad;
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);
    while (appletMainLoop()) {
        padUpdate(&pad);
        if (padGetButtonsDown(&pad) & HidNpadButton_Plus) break;
        consoleUpdate(nullptr);
    }
    consoleExit(nullptr);
    std::exit(1);
}

bool MountGame(App& app) {
    const std::string wua = std::string(kRoot) + "/game.wua";
    const std::string dir = std::string(kRoot) + "/game";
    if (FileExists(wua)) {
        app.wua = assets::ZArchive::Open(wua);
        if (!app.wua) return false;
        const auto root = assets::FindTitleRoot(*app.wua);
        if (!root) return false;
        SNX_INFO("boot", "game: %s (title folder %s)", wua.c_str(), root->c_str());
        for (const char* vol : {"code", "content", "meta"})
            app.vfs.Mount(std::string("/vol/") + vol, assets::MakeZArchiveBackend(app.wua, *root + "/" + vol));
    } else if (FileExists(dir + "/code/Gambit.rpx")) {
        SNX_INFO("boot", "game: extracted folder %s", dir.c_str());
        for (const char* vol : {"code", "content", "meta"})
            app.vfs.Mount(std::string("/vol/") + vol, assets::MakeHostDirBackend(dir + "/" + vol, false));
    } else {
        return false;
    }
    // Save data and mods (mods shadow the base game, see Vfs::Mount).
    mkdir((std::string(kRoot) + "/save").c_str(), 0777);
    app.vfs.Mount("/vol/save", assets::MakeHostDirBackend(std::string(kRoot) + "/save", true));
    if (FileExists(std::string(kRoot) + "/mods/content"))
        app.vfs.Mount("/vol/content", assets::MakeHostDirBackend(std::string(kRoot) + "/mods/content", false));
    os::SetFileSystem(&app.vfs);
    return true;
}

bool SetupGuest(App& app) {
    namespace mm = os::memmap;
    auto& mem = os::Mem();
    if (!mem.Init()) return false;

    auto rpx_file = app.vfs.ReadAll("/vol/code/Gambit.rpx");
    if (!rpx_file) {
        SNX_ERROR("boot", "Gambit.rpx not found");
        return false;
    }
    std::string err;
    app.rpx = loader::RpxImage::Parse(*rpx_file, &err);
    if (!app.rpx) {
        SNX_ERROR("boot", "RPX parse failed: %s", err.c_str());
        return false;
    }
    const auto [data_lo, data_hi] = app.rpx->AddressRange(false);

    // Commit the Cafe regions (sizes in memory_map.h). The code region covers
    // RPL_FILEINFO.textSize: .text plus the import trampolines and data-import
    // slots the recompiled code addresses (0x02D0xxxx in Gambit.rpx).
    const bool ok = mem.Commit(mm::kCode, app.rpx->TextAreaEnd() - mm::kCode.base) && mem.Commit(mm::kMem2, mm::kMem2.size) &&
                    mem.Commit(mm::kRuntime, mm::kRuntime.size) && mem.Commit(mm::kLoader, mm::kLoader.size) &&
                    mem.Commit(mm::kFgBucket, mm::kFgBucket.size) && mem.Commit(mm::kMem1, mm::kMem1.size) &&
                    mem.Commit(mm::kShared, mm::kShared.size);
    if (!ok) return false;
    (void)data_lo;

    // Heaps first: they register the values of the data imports.
    const uint32_t heap_start = (data_hi + 0xFFFF) & ~0xFFFFu;
    os::InitCafeHeaps(heap_start, mm::kMem2.base + mm::kMem2.size, mm::kMem1.base, mm::kMem1.size,
                      mm::kFgBucket.base, mm::kFgBucket.size);

    loader::LoadStats stats;
    const bool loaded = app.rpx->LoadInto(
        [&](uint32_t addr, uint32_t size) -> uint8_t* {
            return mem.IsCommitted(addr, size) ? mem.Ptr<uint8_t>(addr) : nullptr;
        },
        // Imports keep their stub addresses; HLE owns those (BindImports).
        [](const loader::RpxImport&) -> std::optional<uint32_t> { return std::nullopt; },
        &stats);
    if (!loaded) return false;
    SNX_INFO("boot", "Gambit.rpx: %u sections, %u relocations, entry 0x%08x", stats.sections_loaded,
             stats.relocs_applied, app.rpx->Entry());

    hle::BindImports(*app.rpx);
#if defined(SPLATNX_HAS_GAME_CODE)
    RegisterGameCode();
#endif
    os::InitThreading(app.rpx->FileInfo().sda_base, app.rpx->FileInfo().sda2_base);
    return true;
}

#if defined(SPLATNX_HAS_GAME_CODE)
} // namespace
// Generated by RebrewU (gen/Gambit_register.cpp): registers all ~96.5k
// recompiled functions by guest address. C++ linkage, global namespace.
void Gambit_game_register(CPUState* cpu);
namespace splatnx::runtime { uint32_t RegisteredFunctionCount(); }
namespace {
void RegisterGameCode() {
    CPUState boot{};
    boot.mem = os::Mem().Base();
    Gambit_game_register(&boot);
    SNX_INFO("boot", "recompiled functions registered: %u", runtime::RegisteredFunctionCount());
}
#endif

/// Runs on whatever thread calls GX2SwapScanBuffers: sample input once per
/// presented frame so VPADRead sees frame-consistent data.
void OnPresent() {
    g_app->input.Update();
    g_app->screen.Update(g_app->input);
    input::PublishSample(g_app->input.Sample());
}

/// Test screen without game code: proves presentation, input, gyro, touch
/// and the GamePad-screen modes on hardware.
[[maybe_unused]] void RunBootstrapLoop(App& app) {
    SNX_INFO("boot", "bootstrap mode (no recompiled code linked). + exits, - toggles the map view");
    float t = 0.0f;
    while (appletMainLoop()) {
        OnPresent();
        const auto& s = app.input.Sample();
        if (app.input.SwitchButtonsDown() & HidNpadButton_Plus) break;

        // TV: slow colour cycle, tinted by the left stick.
        t += 1.0f / 60.0f;
        app.renderer.FillScanBuffer(gx2::ScanTarget::TV, 0.5f + 0.5f * std::sin(t) * (0.5f + 0.5f * s.left_stick.x),
                                    0.2f + 0.3f * (s.left_stick.y + 1.0f) * 0.5f, 0.35f);
        // DRC: green while touched / tapped with the cursor, gyro tints it.
        const float g = s.touch.touched ? 1.0f : 0.25f;
        app.renderer.FillScanBuffer(gx2::ScanTarget::DRC, std::fabs(s.gyro.x) * 2.0f, g, std::fabs(s.gyro.z) * 2.0f);
        app.renderer.SwapScanBuffers();
    }
}

} // namespace

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;
    romfsInit();
    OpenLog();
    SNX_INFO("boot", "splatoon_nx starting");

    const AppletType type = appletGetAppletType();
    if (type != AppletType_Application && type != AppletType_SystemApplication)
        Fatal("Run splatoon_nx in title-takeover mode:\nhold R while launching a game, then open hbmenu.\n"
              "Applet (album) mode only has ~440 MiB of memory.");

    auto app = std::make_unique<App>();
    g_app = app.get();

    if (!MountGame(*app))
        Fatal("Game not found. Copy your own dump to\n  sdmc:/switch/splatoon_nx/game.wua\nor extract it to\n"
              "  sdmc:/switch/splatoon_nx/game/{code,content,meta}");
    if (!SetupGuest(*app)) Fatal("Guest setup failed — see sdmc:/switch/splatoon_nx/logs");

    if (!app->renderer.Init(std::string(kRoot) + "/shadercache.bin", std::string(kRoot) + "/shader_harvest.bin"))
        Fatal("deko3d initialisation failed");
    app->renderer.SetLayoutProvider([] { return g_app->screen.Layout(); });
    gx2::SetBackend(&app->renderer);
    gx2::SetPresentHook(&OnPresent);

    input::InputConfig input_cfg;
    app->input.Init(input_cfg);

#if defined(SPLATNX_HAS_GAME_CODE)
    // argv for the guest: just the RPX name, as the Cafe loader passes.
    const uint32_t argv_guest = os::Mem().RuntimeAlloc(16, 4);
    const uint32_t name = os::Mem().RuntimeAlloc(16, 4);
    std::strcpy(os::Mem().Ptr<char>(name), "Gambit.rpx");
    os::Mem().Write<uint32_t>(argv_guest, name);
    const int rc = os::RunMainThread(app->rpx->Entry(), std::max<uint32_t>(app->rpx->FileInfo().stack_size, 0x40000),
                                     1, argv_guest);
    SNX_INFO("boot", "guest main returned %d", rc);
#else
    RunBootstrapLoop(*app);
#endif

    gx2::SetBackend(nullptr);
    app->renderer.Shutdown();
    os::Mem().Shutdown();
    romfsExit();
    return 0;
}
