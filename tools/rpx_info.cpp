// SPDX-License-Identifier: MIT
// rpx_info — dump the structure of an RPX/RPL and dry-run the loader.
//
//   rpx_info <Gambit.rpx> [--imports] [--symbols]
//
// The dry run loads every allocatable section into a sparse fake guest memory
// and applies all relocations, which validates the loader without hardware.
// Use its import list to prioritise which Cafe OS functions to HLE first.
#include "loader/rpx.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <unordered_map>
#include <vector>

using namespace splatnx::loader;

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: rpx_info <file.rpx> [--imports] [--symbols]\n");
        return 2;
    }
    bool show_imports = false, show_symbols = false;
    for (int i = 2; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--imports")) show_imports = true;
        if (!std::strcmp(argv[i], "--symbols")) show_symbols = true;
    }

    std::ifstream in(argv[1], std::ios::binary);
    std::vector<uint8_t> file{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    std::string err;
    auto img = RpxImage::Parse(file, &err);
    if (!img) {
        std::fprintf(stderr, "parse failed: %s\n", err.c_str());
        return 1;
    }

    const auto& fi = img->FileInfo();
    std::printf("== %s (%s)\n", argv[1], img->IsRpx() ? "RPX" : "RPL");
    std::printf("entry          0x%08x\n", img->Entry());
    std::printf("fileinfo       version 0x%08x  sdk %u.%u\n", fi.version, fi.cafe_sdk_version, fi.cafe_sdk_revision);
    std::printf("text/data/load 0x%x / 0x%x / 0x%x\n", fi.text_size, fi.data_size, fi.load_size);
    std::printf("sda/sda2       0x%08x / 0x%08x\n", fi.sda_base, fi.sda2_base);
    std::printf("stack / heap   0x%x / 0x%x\n", fi.stack_size, fi.heap_size);
    std::printf("flags          0x%08x\n", fi.flags);
    std::printf("tls            module %u align-shift %u\n", fi.tls_module_index, fi.tls_align_shift);
    const auto [clo, chi] = img->AddressRange(true);
    const auto [dlo, dhi] = img->AddressRange(false);
    const auto [ilo, ihi] = img->ImportRange();
    std::printf("code range     0x%08x - 0x%08x\n", clo, chi);
    std::printf("data range     0x%08x - 0x%08x\n", dlo, dhi);
    std::printf("import stubs   0x%08x - 0x%08x\n\n", ilo, ihi);

    std::printf("%-3s %-28s %-10s %-10s %-10s %s\n", "#", "section", "type", "addr", "size", "flags");
    for (size_t i = 0; i < img->Sections().size(); ++i) {
        const auto& s = img->Sections()[i];
        if (s.type == SHT_NULL) continue;
        std::printf("%-3zu %-28s 0x%08x 0x%08x 0x%08x %s%s%s%s\n", i, s.name.c_str(), s.type, s.addr, s.size,
                    (s.flags & SHF_ALLOC) ? "A" : "-", (s.flags & SHF_WRITE) ? "W" : "-",
                    (s.flags & SHF_EXECINSTR) ? "X" : "-", (s.flags & SHF_RPL_ZLIB) ? "z" : "");
    }

    std::map<std::string, std::pair<int, int>> modules;   // module -> (func, data)
    for (const auto& imp : img->Imports()) {
        auto& m = modules[imp.module];
        (imp.is_data ? m.second : m.first)++;
    }
    std::printf("\nimports: %zu symbols from %zu modules\n", img->Imports().size(), modules.size());
    for (const auto& [name, c] : modules) std::printf("  %-16s %4d functions %3d data\n", name.c_str(), c.first, c.second);
    if (show_imports) {
        for (const auto& imp : img->Imports())
            std::printf("  %s %-12s %-40s @0x%08x\n", imp.is_data ? "D" : "F", imp.module.c_str(), imp.name.c_str(),
                        imp.stub_addr);
    }
    const auto aliases = img->ImportAliases();
    size_t data_aliases = 0;
    for (const auto& a : aliases) data_aliases += a.is_data;
    std::printf("import aliases (pre-link addresses used by code): %zu (%zu data), text area ends 0x%08x\n",
                aliases.size(), data_aliases, img->TextAreaEnd());
    if (show_imports) {
        for (const auto& a : aliases)
            std::printf("  %s %08x -> %s.%s\n", a.is_data ? "D" : "F", a.address, a.module.c_str(), a.name.c_str());
    }
    std::printf("exports: %zu\n", img->Exports().size());
    std::printf("symbols: %zu\n", img->Symbols().size());
    if (show_symbols) {
        for (const auto& s : img->Symbols())
            if (!s.name.empty()) std::printf("  %08x %6u t%u %s\n", s.value, s.size, s.Type(), s.name.c_str());
    }

    std::map<uint32_t, int> reloc_hist;
    for (const auto& r : img->Relocations()) reloc_hist[r.type]++;
    std::printf("relocations: %zu\n", img->Relocations().size());
    for (auto [t, n] : reloc_hist) std::printf("  %-14s (%3u) %8d\n", RelocTypeName(t), t, n);

    // Dry-run load into two flat buffers covering the code and data ranges.
    std::vector<uint8_t> code_mem(chi - clo), data_mem(dhi - dlo), import_mem(ihi - ilo);
    auto translate = [&](uint32_t addr, uint32_t size) -> uint8_t* {
        if (addr >= ilo && uint64_t(addr) + size <= ihi) return import_mem.data() + (addr - ilo);
        if (addr >= clo && uint64_t(addr) + size <= chi) return code_mem.data() + (addr - clo);
        if (addr >= dlo && uint64_t(addr) + size <= dhi) return data_mem.data() + (addr - dlo);
        return nullptr;
    };
    LoadStats st;
    const bool ok = img->LoadInto(translate, nullptr, &st);
    std::printf("\ndry-run load: %s  sections=%u relocs applied=%u skipped=%u unknown=%u\n", ok ? "OK" : "FAILED",
                st.sections_loaded, st.relocs_applied, st.relocs_skipped, st.relocs_unknown);
    return ok ? 0 : 1;
}
