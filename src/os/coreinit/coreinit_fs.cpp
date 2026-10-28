// SPDX-License-Identifier: MIT
// coreinit FS client API (and nn_save, which is FS on /vol/save) ->
// splatnx::assets::Vfs.
//
// Only the synchronous calls Gambit.rpx imports are implemented (rpx_info
// --imports). Command blocks / clients are opaque tokens; every call
// completes immediately. Errors are returned as FSStatus codes.
#include "assets/vfs.h"
#include "common/log.h"
#include "os/coreinit/coreinit.h"
#include "os/hle/hle.h"
#include "os/memory/guest_memory.h"

#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace splatnx::os {

namespace {

enum FSStatus : int32_t {
    kFsOk = 0, kFsEnd = -2, kFsAlreadyExists = -5, kFsNotFound = -6, kFsNotFile = -7, kFsNotDir = -8,
    kFsAccessError = -9, kFsUnsupported = -14,
};

constexpr uint32_t kStatDirectory = 0x80000000u, kStatFile = 0x01000000u;
constexpr size_t kFsStatSize = 0x64;
constexpr size_t kFsDirEntryNameSize = 256;   // FSDirEntry: FSStat, then the name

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
    store_be<uint32_t>(p + 0x00, is_dir ? kStatDirectory : kStatFile);
    store_be<uint32_t>(p + 0x04, 0x666);           // mode
    store_be<uint32_t>(p + 0x10, uint32_t(size));  // size
    store_be<uint32_t>(p + 0x14, uint32_t(size));  // alloc size
}

// --- Path-level operations shared by FS* and SAVE* -------------------------
int32_t OpenFileAt(const std::string& path, const char* mode, uint32_t out_handle) {
    auto& fs = Fs();
    if (!fs.vfs) return kFsNotFound;
    const bool truncate = mode && std::strchr(mode, 'w');
    const bool append = mode && std::strchr(mode, 'a');
    const bool write = truncate || append || (mode && std::strchr(mode, '+'));
    if (fs.vfs->IsDir(path)) return kFsNotFile;
    if (truncate) fs.vfs->Remove(path);
    auto file = fs.vfs->Open(path, write);
    if (!file) {
        SNX_INFO("fs", "open failed: %s (%s)", path.c_str(), mode ? mode : "?");
        return kFsNotFound;
    }
    std::lock_guard lock(fs.mutex);
    const uint32_t handle = fs.next_handle++;
    const uint64_t pos = append ? file->Size() : 0;
    fs.files[handle] = OpenFile{std::move(file), pos};
    Mem().Write<uint32_t>(out_handle, handle);
    SNX_TRACE("fs", "open %s -> %u", path.c_str(), handle);
    return kFsOk;
}

int32_t GetStatAt(const std::string& path, uint32_t stat_addr) {
    auto& fs = Fs();
    if (!fs.vfs || !fs.vfs->Exists(path)) return kFsNotFound;
    if (fs.vfs->IsDir(path)) {
        WriteStat(stat_addr, true, 0);
        return kFsOk;
    }
    auto f = fs.vfs->Open(path);
    WriteStat(stat_addr, false, f ? f->Size() : 0);
    return kFsOk;
}

int32_t OpenDirAt(const std::string& path, uint32_t out_handle) {
    auto& fs = Fs();
    if (!fs.vfs || !fs.vfs->Exists(path)) return kFsNotFound;
    if (!fs.vfs->IsDir(path)) return kFsNotDir;
    std::lock_guard lock(fs.mutex);
    const uint32_t handle = fs.next_handle++;
    fs.dirs[handle] = OpenDir{fs.vfs->ListDir(path), path, 0};
    Mem().Write<uint32_t>(out_handle, handle);
    return kFsOk;
}

int32_t MakeDirAt(const std::string& path) {
    auto& fs = Fs();
    if (!fs.vfs) return kFsAccessError;
    if (fs.vfs->Exists(path)) return kFsAlreadyExists;
    return fs.vfs->MakeDir(path) ? kFsOk : kFsAccessError;
}

int32_t RemoveAt(const std::string& path) {
    auto& fs = Fs();
    if (!fs.vfs || !fs.vfs->Exists(path)) return kFsNotFound;
    return fs.vfs->Remove(path) ? kFsOk : kFsAccessError;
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
    hle::Return(cpu, uint32_t(OpenFileAt(Resolve(hle::ArgPtr<const char>(cpu, 2)), hle::ArgPtr<const char>(cpu, 3),
                                         hle::ArgU32(cpu, 4))));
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

// FSStatus FSGetStat(client, block, const char* path, FSStat* out, mask)
SNX_HLE("coreinit", FSGetStat) {
    hle::Return(cpu, uint32_t(GetStatAt(Resolve(hle::ArgPtr<const char>(cpu, 2)), hle::ArgU32(cpu, 3))));
}

// FSStatus FSOpenDir(client, block, const char* path, FSDirHandle* out, mask)
SNX_HLE("coreinit", FSOpenDir) {
    hle::Return(cpu, uint32_t(OpenDirAt(Resolve(hle::ArgPtr<const char>(cpu, 2)), hle::ArgU32(cpu, 3))));
}

// FSStatus FSReadDir(client, block, FSDirHandle, FSDirEntry* out, mask)
SNX_HLE("coreinit", FSReadDir) {
    auto& fs = Fs();
    std::string path, name;
    {
        std::lock_guard lock(fs.mutex);
        auto it = fs.dirs.find(hle::ArgU32(cpu, 2));
        if (it == fs.dirs.end()) {
            hle::Return(cpu, uint32_t(kFsNotFound));
            return;
        }
        OpenDir& d = it->second;
        if (d.next >= d.entries.size()) {
            hle::Return(cpu, uint32_t(kFsEnd));
            return;
        }
        name = d.entries[d.next++];
        path = d.path + "/" + name;
    }
    const uint32_t entry = hle::ArgU32(cpu, 3);
    GetStatAt(path, entry);
    char* out_name = Mem().Ptr<char>(entry + kFsStatSize);
    std::snprintf(out_name, kFsDirEntryNameSize, "%s", name.c_str());
    hle::Return(cpu, kFsOk);
}

SNX_HLE("coreinit", FSCloseDir) {
    auto& fs = Fs();
    std::lock_guard lock(fs.mutex);
    fs.dirs.erase(hle::ArgU32(cpu, 2));
    hle::Return(cpu, kFsOk);
}

// FSStatus FSMakeDir(client, block, const char* path, mask)
SNX_HLE("coreinit", FSMakeDir) { hle::Return(cpu, uint32_t(MakeDirAt(Resolve(hle::ArgPtr<const char>(cpu, 2))))); }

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

// --- nn_save -------------------------------------------------------------------
// Save data lives at /vol/save/<persistent id>/ per account, /vol/save/common/
// for slot 0xFF (Cemu's layout). The only account is slot 1; its persistent id
// is the first one the system assigns, 0x80000001. The SAVE* calls take
// (client, block, uint8 slot, ...) and otherwise mirror their FS* versions.
namespace {
std::string SavePath(uint32_t slot, const char* path) {
    char dir[32];
    if ((slot & 0xFF) == 0xFF) std::snprintf(dir, sizeof(dir), "/vol/save/common");
    else std::snprintf(dir, sizeof(dir), "/vol/save/%08x", 0x80000000u | (slot & 0xFF));
    return std::string(dir) + "/" + (path ? path : "");
}
} // namespace

SNX_HLE("nn_save", SAVEShutdown) {}
// SAVEStatus SAVEInitSaveDir(uint8 slot)
SNX_HLE("nn_save", SAVEInitSaveDir) {
    const std::string dir = SavePath(hle::ArgU32(cpu, 0), "");
    if (Fs().vfs) Fs().vfs->MakeDir(dir);
    SNX_INFO("save", "save dir %s", dir.c_str());
    hle::Return(cpu, kFsOk);
}
// SAVEStatus SAVEGetStat(client, block, slot, const char* path, FSStat* out, mask)
SNX_HLE("nn_save", SAVEGetStat) {
    const std::string path = SavePath(hle::ArgU32(cpu, 2), hle::ArgPtr<const char>(cpu, 3));
    const int32_t r = GetStatAt(path, hle::ArgU32(cpu, 4));
    SNX_INFO("save", "stat %s -> %d", path.c_str(), r);
    hle::Return(cpu, uint32_t(r));
}
// SAVEStatus SAVEOpenFile(client, block, slot, const char* path, const char* mode, FSFileHandle* out, mask)
SNX_HLE("nn_save", SAVEOpenFile) {
    const std::string path = SavePath(hle::ArgU32(cpu, 2), hle::ArgPtr<const char>(cpu, 3));
    const char* mode = hle::ArgPtr<const char>(cpu, 4);
    const int32_t r = OpenFileAt(path, mode, hle::ArgU32(cpu, 5));
    SNX_INFO("save", "open %s (%s) -> %d", path.c_str(), mode ? mode : "?", r);
    hle::Return(cpu, uint32_t(r));
}
// SAVEStatus SAVEOpenDir(client, block, slot, const char* path, FSDirHandle* out, mask)
SNX_HLE("nn_save", SAVEOpenDir) {
    const std::string path = SavePath(hle::ArgU32(cpu, 2), hle::ArgPtr<const char>(cpu, 3));
    hle::Return(cpu, uint32_t(OpenDirAt(path, hle::ArgU32(cpu, 4))));
}
// SAVEStatus SAVEMakeDir(client, block, slot, const char* path, mask)
SNX_HLE("nn_save", SAVEMakeDir) {
    const std::string path = SavePath(hle::ArgU32(cpu, 2), hle::ArgPtr<const char>(cpu, 3));
    const int32_t r = MakeDirAt(path);
    SNX_INFO("save", "mkdir %s -> %d", path.c_str(), r);
    hle::Return(cpu, uint32_t(r));
}
// SAVEStatus SAVERemove(client, block, slot, const char* path, mask)
SNX_HLE("nn_save", SAVERemove) {
    const std::string path = SavePath(hle::ArgU32(cpu, 2), hle::ArgPtr<const char>(cpu, 3));
    hle::Return(cpu, uint32_t(RemoveAt(path)));
}
// SAVEStatus SAVEFlushQuota(client, block, slot, mask): writes go straight to the SD card.
SNX_HLE("nn_save", SAVEFlushQuota) { hle::Return(cpu, kFsOk); }

} // namespace splatnx::os
