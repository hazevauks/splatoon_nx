// SPDX-License-Identifier: MIT
#include "assets/vfs.h"

#include "assets/zarchive.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>

namespace splatnx::assets {

namespace fs = std::filesystem;

// ---------------------------------------------------------------------------
// Host directory backend
// ---------------------------------------------------------------------------
namespace {

class HostFile final : public VfsFile {
public:
    HostFile(std::FILE* f, uint64_t size) : f_(f), size_(size) {}
    ~HostFile() override { std::fclose(f_); }

    uint64_t Size() const override { return size_; }

    size_t Read(uint64_t offset, void* dst, size_t size) override {
        if (std::fseek(f_, long(offset), SEEK_SET) != 0) return 0;
        return std::fread(dst, 1, size, f_);
    }

    size_t Write(uint64_t offset, const void* src, size_t size) override {
        if (std::fseek(f_, long(offset), SEEK_SET) != 0) return 0;
        const size_t n = std::fwrite(src, 1, size, f_);
        size_ = std::max<uint64_t>(size_, offset + n);
        return n;
    }

private:
    std::FILE* f_;
    uint64_t size_;
};

class HostDirBackend final : public VfsBackend {
public:
    HostDirBackend(std::string root, bool writable) : root_(std::move(root)), writable_(writable) {}

    std::unique_ptr<VfsFile> Open(std::string_view relative, bool write) override {
        if (write && !writable_) return nullptr;
        const fs::path p = fs::path(root_) / fs::path(std::string(relative));
        std::error_code ec;
        if (write) fs::create_directories(p.parent_path(), ec);
        std::FILE* f = std::fopen(p.string().c_str(), write ? (fs::exists(p, ec) ? "r+b" : "w+b") : "rb");
        if (!f) return nullptr;
        const uint64_t size = fs::exists(p, ec) ? fs::file_size(p, ec) : 0;
        return std::make_unique<HostFile>(f, ec ? 0 : size);
    }

    bool Exists(std::string_view relative) override {
        std::error_code ec;
        return fs::exists(fs::path(root_) / fs::path(std::string(relative)), ec);
    }

    std::vector<std::string> ListDir(std::string_view relative) override {
        std::vector<std::string> out;
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(fs::path(root_) / fs::path(std::string(relative)), ec))
            out.push_back(e.path().filename().string());
        return out;
    }

    bool IsDir(std::string_view relative) override {
        std::error_code ec;
        return fs::is_directory(fs::path(root_) / fs::path(std::string(relative)), ec);
    }

    bool MakeDir(std::string_view relative) override {
        if (!writable_) return false;
        std::error_code ec;
        const fs::path p = fs::path(root_) / fs::path(std::string(relative));
        fs::create_directories(p, ec);
        return fs::is_directory(p, ec);
    }

    bool Remove(std::string_view relative) override {
        if (!writable_ || relative.empty()) return false;
        std::error_code ec;
        return fs::remove_all(fs::path(root_) / fs::path(std::string(relative)), ec) > 0 && !ec;
    }

private:
    std::string root_;
    bool writable_;
};

// ---------------------------------------------------------------------------
// ZArchive backend
// ---------------------------------------------------------------------------
class ZArchiveFile final : public VfsFile {
public:
    ZArchiveFile(std::shared_ptr<ZArchive> za, ZArchive::NodeHandle node) : za_(std::move(za)), node_(node) {}
    uint64_t Size() const override { return za_->FileSize(node_); }
    size_t Read(uint64_t offset, void* dst, size_t size) override { return za_->Read(node_, offset, dst, size); }

private:
    std::shared_ptr<ZArchive> za_;
    ZArchive::NodeHandle node_;
};

class ZArchiveBackend final : public VfsBackend {
public:
    ZArchiveBackend(std::shared_ptr<ZArchive> za, std::string subdir) : za_(std::move(za)), subdir_(std::move(subdir)) {}

    std::unique_ptr<VfsFile> Open(std::string_view relative, bool write) override {
        if (write) return nullptr;
        const auto node = za_->Lookup(Join(relative));
        if (!za_->IsFile(node)) return nullptr;
        return std::make_unique<ZArchiveFile>(za_, node);
    }

    bool Exists(std::string_view relative) override {
        return za_->Lookup(Join(relative)) != ZArchive::kInvalidNode;
    }

    std::vector<std::string> ListDir(std::string_view relative) override {
        std::vector<std::string> out;
        for (auto& e : za_->List(za_->Lookup(Join(relative)))) out.push_back(std::move(e.name));
        return out;
    }

    bool IsDir(std::string_view relative) override {
        const auto node = za_->Lookup(Join(relative));
        return node != ZArchive::kInvalidNode && !za_->IsFile(node);
    }

private:
    std::string Join(std::string_view relative) const {
        return relative.empty() ? subdir_ : subdir_ + "/" + std::string(relative);
    }

    std::shared_ptr<ZArchive> za_;
    std::string subdir_;
};

} // namespace

std::unique_ptr<VfsBackend> MakeHostDirBackend(std::string root, bool writable) {
    return std::make_unique<HostDirBackend>(std::move(root), writable);
}

std::unique_ptr<VfsBackend> MakeZArchiveBackend(std::shared_ptr<ZArchive> archive, std::string subdir) {
    return std::make_unique<ZArchiveBackend>(std::move(archive), std::move(subdir));
}

// ---------------------------------------------------------------------------
// Vfs
// ---------------------------------------------------------------------------
std::optional<std::string> Vfs::Normalize(std::string_view path) {
    std::vector<std::string_view> parts;
    size_t pos = 0;
    while (pos <= path.size()) {
        size_t end = path.find_first_of("/\\", pos);
        if (end == std::string_view::npos) end = path.size();
        const std::string_view part = path.substr(pos, end - pos);
        if (part == "..") {
            if (parts.empty()) return std::nullopt;
            parts.pop_back();
        } else if (!part.empty() && part != ".") {
            parts.push_back(part);
        }
        pos = end + 1;
    }
    std::string out;
    for (auto p : parts) {
        out += '/';
        out += p;
    }
    return out.empty() ? std::string("/") : out;
}

void Vfs::Mount(std::string cafe_prefix, std::unique_ptr<VfsBackend> backend) {
    auto norm = Normalize(cafe_prefix).value_or("/");
    std::lock_guard lock(mutex_);
    mounts_.push_back({std::move(norm), std::move(backend)});
}

std::vector<std::pair<VfsBackend*, std::string>> Vfs::Resolve(std::string_view cafe_path) {
    std::vector<std::pair<VfsBackend*, std::string>> out;
    const auto norm = Normalize(cafe_path);
    if (!norm) return out;
    std::lock_guard lock(mutex_);
    // Newest mount first, so overlays (mods, updates) shadow the base game.
    for (auto it = mounts_.rbegin(); it != mounts_.rend(); ++it) {
        const std::string& pre = it->prefix;
        if (norm->compare(0, pre.size(), pre) != 0) continue;
        if (norm->size() > pre.size() && (*norm)[pre.size()] != '/') continue;
        std::string rel = norm->size() > pre.size() ? norm->substr(pre.size() + 1) : std::string();
        out.emplace_back(it->backend.get(), std::move(rel));
    }
    return out;
}

std::unique_ptr<VfsFile> Vfs::Open(std::string_view cafe_path, bool write) {
    for (auto& [backend, rel] : Resolve(cafe_path)) {
        if (auto f = backend->Open(rel, write)) return f;
    }
    return nullptr;
}

bool Vfs::Exists(std::string_view cafe_path) {
    for (auto& [backend, rel] : Resolve(cafe_path)) {
        if (backend->Exists(rel)) return true;
    }
    return false;
}

bool Vfs::IsDir(std::string_view cafe_path) {
    for (auto& [backend, rel] : Resolve(cafe_path)) {
        if (backend->IsDir(rel)) return true;
    }
    return false;
}

std::vector<std::string> Vfs::ListDir(std::string_view cafe_path) {
    std::vector<std::string> out;
    for (auto& [backend, rel] : Resolve(cafe_path)) {
        for (auto& name : backend->ListDir(rel))
            if (std::find(out.begin(), out.end(), name) == out.end()) out.push_back(std::move(name));
    }
    return out;
}

bool Vfs::MakeDir(std::string_view cafe_path) {
    for (auto& [backend, rel] : Resolve(cafe_path)) {
        if (backend->MakeDir(rel)) return true;
    }
    return false;
}

bool Vfs::Remove(std::string_view cafe_path) {
    bool removed = false;
    for (auto& [backend, rel] : Resolve(cafe_path)) removed |= backend->Remove(rel);
    return removed;
}

std::optional<std::vector<uint8_t>> Vfs::ReadAll(std::string_view cafe_path) {
    auto f = Open(cafe_path);
    if (!f) return std::nullopt;
    std::vector<uint8_t> data(size_t(f->Size()));
    if (f->Read(0, data.data(), data.size()) != data.size()) return std::nullopt;
    return data;
}

std::optional<std::string> FindTitleRoot(const ZArchive& archive) {
    for (const auto& e : archive.List(archive.Root())) {
        if (e.is_file) continue;
        const auto code = archive.Lookup(e.name + "/code/Gambit.rpx");
        if (archive.IsFile(code)) return e.name;
    }
    return std::nullopt;
}

} // namespace splatnx::assets
