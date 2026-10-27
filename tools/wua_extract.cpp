// SPDX-License-Identifier: MIT
// wua_extract — list or extract a Cemu .wua (ZArchive) title dump while keeping
// the original Wii U folder structure (<titleid>_v<ver>/{code,content,meta}).
//
//   wua_extract list    <game.wua> [filter]
//   wua_extract extract <game.wua> <out_dir> [filter]
//   wua_extract cat     <game.wua> <path-in-archive> <out_file>
//
// `filter` is a substring match on the archive path (e.g. "code/", ".pack").
#include "assets/zarchive.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

using splatnx::assets::ZArchive;
namespace fs = std::filesystem;

static int Usage() {
    std::fprintf(stderr,
                 "usage:\n"
                 "  wua_extract list    <game.wua> [filter]\n"
                 "  wua_extract extract <game.wua> <out_dir> [filter]\n"
                 "  wua_extract cat     <game.wua> <path-in-archive> <out_file>\n");
    return 2;
}

static bool CopyOut(ZArchive& za, ZArchive::NodeHandle node, const fs::path& out) {
    std::error_code ec;
    fs::create_directories(out.parent_path(), ec);
    std::FILE* f = std::fopen(out.string().c_str(), "wb");
    if (!f) return false;
    std::vector<uint8_t> buf(1 << 20);
    const uint64_t size = za.FileSize(node);
    uint64_t pos = 0;
    bool ok = true;
    while (pos < size) {
        const size_t n = za.Read(node, pos, buf.data(), buf.size());
        if (n == 0 || std::fwrite(buf.data(), 1, n, f) != n) {
            ok = false;
            break;
        }
        pos += n;
    }
    std::fclose(f);
    return ok;
}

int main(int argc, char** argv) {
    if (argc < 3) return Usage();
    const std::string cmd = argv[1];
    auto za = ZArchive::Open(argv[2]);
    if (!za) {
        std::fprintf(stderr, "failed to open %s as ZArchive\n", argv[2]);
        return 1;
    }

    if (cmd == "list") {
        const char* filter = argc > 3 ? argv[3] : nullptr;
        uint64_t total = 0, count = 0;
        za->Walk([&](const std::string& path, ZArchive::NodeHandle, uint64_t size) {
            if (filter && path.find(filter) == std::string::npos) return;
            std::printf("%12llu  %s\n", (unsigned long long)size, path.c_str());
            total += size;
            ++count;
        });
        std::printf("%llu files, %.1f MiB\n", (unsigned long long)count, double(total) / (1024.0 * 1024.0));
        return 0;
    }

    if (cmd == "extract") {
        if (argc < 4) return Usage();
        const fs::path out_dir = argv[3];
        const char* filter = argc > 4 ? argv[4] : nullptr;
        // Some dumps contain the same name twice in one folder (base + update
        // merged without de-duplication). The first entry is what Lookup()
        // returns, so it keeps the original name; later ones get ".dupN".
        std::unordered_map<std::string, int> seen;
        uint64_t count = 0, failed = 0, dups = 0;
        za->Walk([&](const std::string& path, ZArchive::NodeHandle node, uint64_t) {
            if (filter && path.find(filter) == std::string::npos) return;
            std::string out_path = path;
            if (int n = seen[path]++; n > 0) {
                out_path += ".dup" + std::to_string(n);
                ++dups;
            }
            if (!CopyOut(*za, node, out_dir / out_path)) {
                std::fprintf(stderr, "failed: %s\n", path.c_str());
                ++failed;
            }
            if (++count % 50 == 0) std::fprintf(stderr, "  %llu files...\n", (unsigned long long)count);
        });
        std::printf("extracted %llu files (%llu duplicates renamed, %llu failed) to %s\n", (unsigned long long)count,
                    (unsigned long long)dups, (unsigned long long)failed, out_dir.string().c_str());
        return failed ? 1 : 0;
    }

    if (cmd == "cat") {
        if (argc < 5) return Usage();
        const auto node = za->Lookup(argv[3]);
        if (!za->IsFile(node)) {
            std::fprintf(stderr, "not found: %s\n", argv[3]);
            return 1;
        }
        return CopyOut(*za, node, argv[4]) ? 0 : 1;
    }
    return Usage();
}
