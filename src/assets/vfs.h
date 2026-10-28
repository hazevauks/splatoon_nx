// SPDX-License-Identifier: MIT
// Virtual file system that reproduces the Cafe OS volume layout.
//
// The game only ever sees Cafe paths:
//   /vol/content/...   read-only game data   (title "content" folder)
//   /vol/code/...      read-only code folder (app.xml, cos.xml, Gambit.rpx)
//   /vol/meta/...      read-only meta folder (icons, boot sound)
//   /vol/save/...      writable save data    (SAVE* API redirects here)
//
// Each prefix is mounted onto a backend:
//   * HostDirBackend  — an extracted folder on the SD card / PC
//   * ZArchiveBackend — a subtree of a .wua, read in place (no extraction)
// Later mounts shadow earlier ones, which gives a simple layering for
// update/DLC/mod folders:  mount base .wua, then mount sdmc:/.../mods on top.
#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace splatnx::assets {

class ZArchive;

class VfsFile {
public:
    virtual ~VfsFile() = default;
    [[nodiscard]] virtual uint64_t Size() const = 0;
    virtual size_t Read(uint64_t offset, void* dst, size_t size) = 0;
    virtual size_t Write(uint64_t /*offset*/, const void* /*src*/, size_t /*size*/) { return 0; }
};

class VfsBackend {
public:
    virtual ~VfsBackend() = default;
    /// `relative` uses '/' separators and has no leading slash.
    [[nodiscard]] virtual std::unique_ptr<VfsFile> Open(std::string_view relative, bool write) = 0;
    [[nodiscard]] virtual bool Exists(std::string_view relative) = 0;
    [[nodiscard]] virtual std::vector<std::string> ListDir(std::string_view relative) = 0;
    [[nodiscard]] virtual bool IsDir(std::string_view relative) = 0;
    // Writable backends only.
    virtual bool MakeDir(std::string_view /*relative*/) { return false; }
    virtual bool Remove(std::string_view /*relative*/) { return false; }
};

[[nodiscard]] std::unique_ptr<VfsBackend> MakeHostDirBackend(std::string root, bool writable);
/// `subdir` selects e.g. "0005000010176900_v288/content" inside the archive.
[[nodiscard]] std::unique_ptr<VfsBackend> MakeZArchiveBackend(std::shared_ptr<ZArchive> archive, std::string subdir);

class Vfs {
public:
    void Mount(std::string cafe_prefix, std::unique_ptr<VfsBackend> backend);

    [[nodiscard]] std::unique_ptr<VfsFile> Open(std::string_view cafe_path, bool write = false);
    [[nodiscard]] bool Exists(std::string_view cafe_path);
    [[nodiscard]] bool IsDir(std::string_view cafe_path);
    /// Entry names, merged across the mounts that cover the path.
    [[nodiscard]] std::vector<std::string> ListDir(std::string_view cafe_path);
    bool MakeDir(std::string_view cafe_path);   // with parents
    bool Remove(std::string_view cafe_path);    // file or directory tree
    [[nodiscard]] std::optional<std::vector<uint8_t>> ReadAll(std::string_view cafe_path);

    /// Normalise a guest path: collapses "//", "/./", "/../" and rejects
    /// escapes above the volume root.
    [[nodiscard]] static std::optional<std::string> Normalize(std::string_view path);

private:
    struct Mount_ {
        std::string prefix;   // normalised, no trailing slash, e.g. "/vol/content"
        std::unique_ptr<VfsBackend> backend;
    };
    // Returns the backend and the path relative to its mount point.
    [[nodiscard]] std::vector<std::pair<VfsBackend*, std::string>> Resolve(std::string_view cafe_path);

    std::mutex mutex_;
    std::vector<Mount_> mounts_;
};

/// Find the title folders inside a .wua ("<titleid>_v<version>") and pick the
/// one holding code/Gambit.rpx (the base game or a merged base+update dump).
[[nodiscard]] std::optional<std::string> FindTitleRoot(const ZArchive& archive);

} // namespace splatnx::assets
