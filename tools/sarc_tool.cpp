// SPDX-License-Identifier: MIT
// sarc_tool — inspect/extract SARC archives (.sarc, .pack, .szs = Yaz0+SARC).
//
//   sarc_tool list    <file>
//   sarc_tool extract <file> <out_dir>
//   sarc_tool yaz0    <file.szs> <out_file>      (just strip the Yaz0 layer)
//
// Nested archives (a .szs inside a .pack, ...) are written as-is; run the
// tool again on them. Paths inside the archive are preserved, so the output
// mirrors the original Wii U folder structure.
#include "assets/sarc.h"
#include "assets/yaz0.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace splatnx::assets;
namespace fs = std::filesystem;

static std::vector<uint8_t> ReadFile(const char* path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

static bool WriteFile(const fs::path& path, std::span<const uint8_t> data) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
    return bool(out);
}

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: sarc_tool list|extract|yaz0 <file> [out]\n");
        return 2;
    }
    const std::string cmd = argv[1];
    auto raw = ReadFile(argv[2]);
    const bool was_yaz0 = IsYaz0(raw);
    auto data = MaybeDecompressYaz0(raw);
    if (!data) {
        std::fprintf(stderr, "corrupt Yaz0 stream\n");
        return 1;
    }

    if (cmd == "yaz0") {
        if (argc < 4) return 2;
        return WriteFile(argv[3], *data) ? 0 : 1;
    }

    auto sarc = Sarc::Parse(std::move(*data));
    if (!sarc) {
        std::fprintf(stderr, "not a SARC archive\n");
        return 1;
    }

    if (cmd == "list") {
        std::printf("%s SARC (%s), %zu entries\n", was_yaz0 ? "Yaz0" : "raw", sarc->BigEndian() ? "BE" : "LE",
                    sarc->Entries().size());
        for (const auto& e : sarc->Entries()) {
            std::printf("  %08x %10u  %s\n", e.name_hash, e.data_end - e.data_begin,
                        e.name.empty() ? "<unnamed>" : e.name.c_str());
        }
        return 0;
    }
    if (cmd == "extract") {
        if (argc < 4) return 2;
        int failed = 0;
        for (const auto& e : sarc->Entries()) {
            char fallback[32];
            std::snprintf(fallback, sizeof(fallback), "%08x.bin", e.name_hash);
            const fs::path out = fs::path(argv[3]) / (e.name.empty() ? std::string(fallback) : e.name);
            if (!WriteFile(out, sarc->Data(e))) ++failed;
        }
        std::printf("extracted %zu entries\n", sarc->Entries().size());
        return failed ? 1 : 0;
    }
    return 2;
}
