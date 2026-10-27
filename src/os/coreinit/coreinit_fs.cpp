// SPDX-License-Identifier: MIT
// coreinit FS client API -> splatnx::assets::Vfs.
//
// Only the synchronous calls Gambit.rpx imports are implemented (rpx_info
// --imports). Command blocks / clients are opaque tokens; every call
// completes immediately. Errors are returned as FSStatus codes.
#include "assets/vfs.h"
#include "common/log.h"
#include "os/coreinit/coreinit.h"
#include "os/hle/hle.h"
#include "os/memory/guest_memory.h"

#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace splatnx::os {

namespace {

enum FSStatus : int32_t {
    kFsOk = 0, kFsEnd = -2, kFsNotFound = -6, kFsNotFile = -7, kFsNotDir = -8, kFsAccessError = -9,
    kFsUnsupported = -14,
};

constexpr uint32_t kStatDirectory = 0x80000000u;
constexpr size_t kFsStatSize = 0x64;
constexpr size_t kFsDirEntrySize = 0x164;

struct OpenFile {
    std::unique_ptr<assets::VfsFile> file;
    uint64_t pos = 0;
};
struct OpenDir {
    std::vector<std::string> entries;
    std::string path;
    size_t next = 0;
};

struct FsState {
    assets::Vfs* vfs = nullptr;
    std::mutex mutex;
    uint32_t next_handle = 1;
    std::unordered_map<uint32_t, OpenFile> files;
    std::unordered_map<uint32_t, OpenDir> dirs;
    std::string cwd = "/vol/content";
};

FsState& Fs() {
    static FsState s;
    return s;
}

std::string Resolve(const char* path) {
    if (!path) return {};
    if (path[0] == '/') return path;
    return Fs().cwd + "/" + path;
}

void WriteStat(uint32_t stat_addr, bool is_dir, uint64_t size) {
    uint8_t* p = Mem().Ptr<uint8_t>(stat_addr);
    if (!p) return;
    std::memset(p, 0, kFsStatSize);
    store_be<uint32_t>(p + 0x00, is_dir ? kStatDirectory : 0);
    store_be<uint32_t>(p + 0x04, 0x666);           // mode
    store_be<uint32_t>(p + 0x10, uint32_t(size));  // size
    store_be<uint32_t>(p + 0x14, uint32_t(size));  // alloc size
}

} // namespace

void SetFileSystem(assets::Vfs* vfs) { Fs().vfs = vfs; }

SNX_HLE("coreinit", FSInit) {}
SNX_HLE("coreinit", FSShutdown) {}
SNX_HLE("coreinit", FSAddClient) { hle::Return(cpu, kFsOk); }
SNX_HLE("coreinit", FSDelClient) { hle::Return(cpu, kFsOk); }
SNX_HLE("coreinit", FSInitCmdBlock) {}
SNX_HLE("coreinit", FSSetCmdPriority) { hle::Return(cpu, kFsOk); }
SNX_HLE("coreinit", FSSetStateChangeNotification) {}
SNX_HLE("coreinit", FSGetVolumeState) { hle::Return(cpu, 1); }   // FS_VOLSTATE_READY
SNX_HLE("coreinit", FSGetLastError) { hle::Return(cpu, 0); }
SNX_HLE("coreinit", FSGetLastErrorCodeForViewer) { hle::Return(cpu, 0); }
SNX_HLE("coreinit", FSFlushQuota) { hle::Return(cpu, kFsOk); }

// FSStatus FSOpenFile(client, block, const char* path, const char* mode, FSFileHandle* out, mask)
SNX_HLE("coreinit", FSOpenFile) {
    auto& fs = Fs();
    const std::string path = Resolve(hle::ArgPtr<const char>(cpu, 2));
    const char* mode = hle::ArgPtr<const char>(cpu, 3);
    const bool write = mode && (std::strchr(mode, 'w') || std::strchr(mode, 'a') || std::strchr(mode, '+'));
    auto file = fs.vfs ? fs.vfs->Open(path, write) : nullptr;
    if (!file) {
        SNX_DEBUG("fs", "open failed: %s (%s)", path.c_str(), mode ? mode : "?");
        hle::Return(cpu, uint32_t(kFsNotFound));
        return;
    }
    std::lock_guard lock(fs.mutex);
    const uint32_t handle = fs.next_handle++;
    fs.files[handle] = OpenFile{std::move(file), 0};
    Mem().Write<uint32_t>(hle::ArgU32(cpu, 4), handle);
    SNX_TRACE("fs", "open %s -> %u", path.c_str(), handle);
    hle::Return(cpu, kFsOk);
}

SNX_HLE("coreinit", FSCloseFile) {
    auto& fs = Fs();
    std::lock_guard lock(fs.mutex);
    fs.files.erase(hle::ArgU32(cpu, 2));
    hle::Return(cpu, kFsOk);
}

namespace {
// Returns the number of *elements* read (FS semantics), or an FSStatus.
int32_t ReadCommon(uint32_t buffer, uint32_t size, uint32_t count, uint32_t handle, const uint64_t* pos) {
    auto& fs = Fs();
    std::lock_guard lock(fs.mutex);
    auto it = fs.files.find(handle);
    if (it == fs.files.end()) return kFsNotFound;
    OpenFile& f = it->second;
    if (pos) f.pos = *pos;
    const uint64_t want = uint64_t(size) * count;
    const size_t got = f.file->Read(f.pos, Mem().Ptr<void>(buffer), size_t(want));
    f.pos += got;
    return size ? int32_t(got / size) : 0;
}
} // namespace

// int32 FSReadFile(client, block, buffer, size, count, handle, flag, mask)
SNX_HLE("coreinit", FSReadFile) {
    hle::Return(cpu, uint32_t(ReadCommon(hle::ArgU32(cpu, 2), hle::ArgU32(cpu, 3), hle::ArgU32(cpu, 4),
                                         hle::ArgU32(cpu, 5), nullptr)));
}

// int32 FSReadFileWithPos(client, block, buffer, size, count, pos, handle, flag, mask)
SNX_HLE("coreinit", FSReadFileWithPos) {
    const uint64_t pos = hle::ArgU32(cpu, 5);
    hle::Return(cpu, uint32_t(ReadCommon(hle::ArgU32(cpu, 2), hle::ArgU32(cpu, 3), hle::ArgU32(cpu, 4),
                                         hle::ArgU32(cpu, 6), &pos)));
}

// int32 FSWriteFile(client, block, buffer, size, count, handle, flag, mask)
SNX_HLE("coreinit", FSWriteFile) {
    auto& fs = Fs();
    std::lock_guard lock(fs.mutex);
    auto it = fs.files.find(hle::ArgU32(cpu, 5));
    if (it == fs.files.end()) {
        hle::Return(cpu, uint32_t(kFsNotFound));
        return;
    }
    const uint32_t size = hle::ArgU32(cpu, 3), count = hle::ArgU32(cpu, 4);
    const size_t n = it->second.file->Write(it->second.pos, hle::ArgPtr<void>(cpu, 2), size_t(size) * count);
    it->second.pos += n;
    hle::Return(cpu, size ? uint32_t(n / size) : 0);
}

SNX_HLE("coreinit", FSSetPosFile) {
    auto& fs = Fs();
    std::lock_guard lock(fs.mutex);
    auto it = fs.files.find(hle::ArgU32(cpu, 2));
    if (it == fs.files.end()) {
        hle::Return(cpu, uint32_t(kFsNotFound));
        return;
    }
    it->second.pos = hle::ArgU32(cpu, 3);
    hle::Return(cpu, kFsOk);
}

SNX_HLE("coreinit", FSGetStatFile) {
    auto& fs = Fs();
    std::lock_guard lock(fs.mutex);
    auto it = fs.files.find(hle::ArgU32(cpu, 2));
    if (it == fs.files.end()) {
        hle::Return(cpu, uint32_t(kFsNotFound));
        return;
    }
    WriteStat(hle::ArgU32(cpu, 3), false, it->second.file->Size());
    hle::Return(cpu, kFsOk);
}

SNX_HLE("coreinit", FSGetStat) {
    auto& fs = Fs();
    const std::string path = Resolve(hle::ArgPtr<const char>(cpu, 2));
    if (!fs.vfs || !fs.vfs->Exists(path)) {
        hle::Return(cpu, uint32_t(kFsNotFound));
        return;
    }
    auto f = fs.vfs->Open(path);
    WriteStat(hle::ArgU32(cpu, 3), !f, f ? f->Size() : 0);
    hle::Return(cpu, kFsOk);
}

// TODO: directory iteration (VfsBackend::ListDir, merged across overlay
// mounts). Splatoon only enumerates save data folders, so this can wait for
// the nn_save implementation.
SNX_HLE("coreinit", FSOpenDir) { hle::Return(cpu, uint32_t(kFsUnsupported)); }
SNX_HLE("coreinit", FSReadDir) { hle::Return(cpu, uint32_t(kFsEnd)); }
SNX_HLE("coreinit", FSCloseDir) { hle::Return(cpu, kFsOk); }
SNX_HLE("coreinit", FSMakeDir) { hle::Return(cpu, kFsOk); }

SNX_HLE("coreinit", FSGetCwd) {
    auto& fs = Fs();
    char* out = hle::ArgPtr<char>(cpu, 2);
    const uint32_t len = hle::ArgU32(cpu, 3);
    if (out && len) {
        std::strncpy(out, fs.cwd.c_str(), len - 1);
        out[len - 1] = 0;
    }
    hle::Return(cpu, kFsOk);
}

} // namespace splatnx::os
