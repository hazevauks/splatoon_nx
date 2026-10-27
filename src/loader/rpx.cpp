// SPDX-License-Identifier: MIT
#include "loader/rpx.h"

#include "common/bswap.h"
#include "common/log.h"

#include <zlib.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <optional>

namespace splatnx::loader {

namespace {

constexpr uint16_t kEtRpl = 0xFE01;
constexpr uint16_t kEmPpc = 0x14;
constexpr uint8_t kOsAbiCafe = 0xCA;
constexpr size_t kEhdrSize = 0x34;
constexpr size_t kShdrSize = 0x28;
constexpr uint8_t kSttSection = 3;

bool Fail(std::string* error, const char* msg) {
    if (error) *error = msg;
    return false;
}

std::string CStrAt(const std::vector<uint8_t>& table, uint32_t off) {
    if (off >= table.size()) return {};
    const auto* s = reinterpret_cast<const char*>(table.data() + off);
    return std::string(s, strnlen(s, table.size() - off));
}

bool Inflate(std::span<const uint8_t> in, std::vector<uint8_t>& out) {
    if (in.size() < 4) return false;
    const uint32_t size = load_be<uint32_t>(in.data());
    out.resize(size);
    uLongf dst_len = size;
    const int rc = uncompress(out.data(), &dst_len, in.data() + 4, uLong(in.size() - 4));
    return rc == Z_OK && dst_len == size;
}

} // namespace

const char* RelocTypeName(uint32_t type) {
    switch (type) {
    case R_PPC_NONE: return "NONE";
    case R_PPC_ADDR32: return "ADDR32";
    case R_PPC_ADDR24: return "ADDR24";
    case R_PPC_ADDR16: return "ADDR16";
    case R_PPC_ADDR16_LO: return "ADDR16_LO";
    case R_PPC_ADDR16_HI: return "ADDR16_HI";
    case R_PPC_ADDR16_HA: return "ADDR16_HA";
    case R_PPC_ADDR14: return "ADDR14";
    case R_PPC_REL24: return "REL24";
    case R_PPC_REL14: return "REL14";
    case R_PPC_REL32: return "REL32";
    case R_PPC_DTPMOD32: return "DTPMOD32";
    case R_PPC_DTPREL32: return "DTPREL32";
    case R_PPC_EMB_SDA21: return "EMB_SDA21";
    case R_PPC_EMB_RELSDA: return "EMB_RELSDA";
    case R_PPC_GHS_REL16_HA: return "GHS_REL16_HA";
    case R_PPC_GHS_REL16_HI: return "GHS_REL16_HI";
    case R_PPC_GHS_REL16_LO: return "GHS_REL16_LO";
    default: return "?";
    }
}

std::optional<RpxImage> RpxImage::Parse(std::span<const uint8_t> file, std::string* error) {
    const uint8_t* f = file.data();
    if (file.size() < kEhdrSize || std::memcmp(f, "\x7F" "ELF", 4) != 0) {
        Fail(error, "not an ELF file");
        return std::nullopt;
    }
    if (f[4] != 1 /*ELFCLASS32*/ || f[5] != 2 /*ELFDATA2MSB*/) {
        Fail(error, "not ELF32 big-endian");
        return std::nullopt;
    }
    if (f[7] != kOsAbiCafe) SNX_WARN("rpx", "unexpected OSABI 0x%02x (expected 0xCA)", f[7]);
    const uint16_t e_type = load_be<uint16_t>(f + 0x10);
    const uint16_t e_machine = load_be<uint16_t>(f + 0x12);
    if (e_type != kEtRpl || e_machine != kEmPpc) {
        Fail(error, "not a Cafe RPL/RPX (e_type/e_machine)");
        return std::nullopt;
    }

    RpxImage img;
    img.entry_ = load_be<uint32_t>(f + 0x18);
    const uint32_t shoff = load_be<uint32_t>(f + 0x20);
    const uint16_t shentsize = load_be<uint16_t>(f + 0x2E);
    const uint16_t shnum = load_be<uint16_t>(f + 0x30);
    const uint16_t shstrndx = load_be<uint16_t>(f + 0x32);
    if (shentsize < kShdrSize || size_t(shoff) + size_t(shnum) * shentsize > file.size()) {
        Fail(error, "section header table out of bounds");
        return std::nullopt;
    }

    // Pass 1: headers + (decompressed) contents.
    img.sections_.resize(shnum);
    std::vector<uint32_t> name_offsets(shnum);
    for (uint16_t i = 0; i < shnum; ++i) {
        const uint8_t* sh = f + shoff + size_t(i) * shentsize;
        RpxSection& s = img.sections_[i];
        name_offsets[i] = load_be<uint32_t>(sh + 0x00);
        s.type = load_be<uint32_t>(sh + 0x04);
        s.flags = load_be<uint32_t>(sh + 0x08);
        s.addr = load_be<uint32_t>(sh + 0x0C);
        const uint32_t offset = load_be<uint32_t>(sh + 0x10);
        const uint32_t size = load_be<uint32_t>(sh + 0x14);
        s.link = load_be<uint32_t>(sh + 0x18);
        s.info = load_be<uint32_t>(sh + 0x1C);
        s.addralign = load_be<uint32_t>(sh + 0x20);
        s.entsize = load_be<uint32_t>(sh + 0x24);
        s.size = size;

        if (s.type == SHT_NULL || s.type == SHT_NOBITS || size == 0) continue;
        if (size_t(offset) + size > file.size()) {
            Fail(error, "section data out of bounds");
            return std::nullopt;
        }
        const std::span<const uint8_t> raw = file.subspan(offset, size);
        if (s.flags & SHF_RPL_ZLIB) {
            if (!Inflate(raw, s.data)) {
                Fail(error, "zlib section failed to inflate");
                return std::nullopt;
            }
            s.size = uint32_t(s.data.size());
        } else {
            s.data.assign(raw.begin(), raw.end());
        }
    }
    if (shstrndx < shnum) {
        for (uint16_t i = 0; i < shnum; ++i)
            img.sections_[i].name = CStrAt(img.sections_[shstrndx].data, name_offsets[i]);
    }

    // Pass 2: file info, symbols, imports, exports, relocations.
    for (uint32_t i = 0; i < shnum; ++i) {
        const RpxSection& s = img.sections_[i];
        if (s.type == SHT_RPL_FILEINFO && s.data.size() >= 0x60) {
            const uint8_t* p = s.data.data();
            RplFileInfo& fi = img.file_info_;
            uint32_t* fields[] = {&fi.version,     &fi.text_size,   &fi.text_align,      &fi.data_size,
                                  &fi.data_align,  &fi.load_size,   &fi.load_align,      &fi.temp_size,
                                  &fi.tramp_adjust, &fi.sda_base,   &fi.sda2_base,       &fi.stack_size,
                                  &fi.filename_offset, &fi.flags,   &fi.heap_size,       &fi.tag_offset,
                                  &fi.min_version};
            for (size_t k = 0; k < std::size(fields); ++k) *fields[k] = load_be<uint32_t>(p + k * 4);
            fi.compression_level = load_be<int32_t>(p + 0x44);
            fi.tramp_addition = load_be<uint32_t>(p + 0x48);
            fi.file_info_pad = load_be<uint32_t>(p + 0x4C);
            fi.cafe_sdk_version = load_be<uint32_t>(p + 0x50);
            fi.cafe_sdk_revision = load_be<uint32_t>(p + 0x54);
            fi.tls_module_index = load_be<uint16_t>(p + 0x58);
            fi.tls_align_shift = load_be<uint16_t>(p + 0x5A);
            fi.runtime_file_info_size = load_be<uint32_t>(p + 0x5C);
        } else if (s.type == SHT_SYMTAB && s.link < shnum) {
            const auto& strtab = img.sections_[s.link].data;
            const size_t entsize = s.entsize ? s.entsize : 0x10;
            for (size_t off = 0; off + 0x10 <= s.data.size(); off += entsize) {
                const uint8_t* p = s.data.data() + off;
                RpxSymbol sym;
                sym.name = CStrAt(strtab, load_be<uint32_t>(p));
                sym.value = load_be<uint32_t>(p + 4);
                sym.size = load_be<uint32_t>(p + 8);
                sym.info = p[12];
                sym.other = p[13];
                sym.shndx = load_be<uint16_t>(p + 14);
                img.symbols_.push_back(std::move(sym));
                img.symbol_section_of_.push_back(i);
            }
        } else if (s.type == SHT_RPL_EXPORTS && s.data.size() >= 8) {
            const uint32_t count = load_be<uint32_t>(s.data.data());
            const bool is_data = s.name.starts_with(".dexports");
            for (uint32_t k = 0; k < count && 8 + (k + 1) * 8 <= s.data.size(); ++k) {
                const uint8_t* p = s.data.data() + 8 + k * 8;
                RpxExport ex;
                ex.addr = load_be<uint32_t>(p);
                ex.name = CStrAt(s.data, load_be<uint32_t>(p + 4) & 0x7FFFFFFF);   // MSB = TLS export
                ex.is_data = is_data;
                img.exports_.push_back(std::move(ex));
            }
        }
    }

    // Imports: symbols defined in .fimport_*/.dimport_* sections.
    for (const RpxSymbol& sym : img.symbols_) {
        if (sym.shndx == 0 || sym.shndx >= shnum) continue;
        const RpxSection& sec = img.sections_[sym.shndx];
        if (sec.type != SHT_RPL_IMPORTS || sym.Type() == kSttSection) continue;
        RpxImport imp;
        // Module name is stored at +8 inside the import section.
        imp.module = sec.data.size() > 8 ? CStrAt(sec.data, 8) : sec.name.substr(sec.name.find('_') + 1);
        if (imp.module.ends_with(".rpl")) imp.module.resize(imp.module.size() - 4);   // "nn_olv.rpl" -> "nn_olv"
        imp.name = sym.name;
        imp.stub_addr = sym.value;
        imp.is_data = sec.name.starts_with(".dimport");
        img.imports_.push_back(std::move(imp));
    }

    // Relocations.
    for (uint32_t i = 0; i < shnum; ++i) {
        const RpxSection& s = img.sections_[i];
        if (s.type != SHT_RELA) continue;
        for (size_t off = 0; off + 12 <= s.data.size(); off += 12) {
            const uint8_t* p = s.data.data() + off;
            RpxReloc r;
            r.target_section = s.info;
            r.symtab_section = s.link;
            r.offset = load_be<uint32_t>(p);
            const uint32_t info = load_be<uint32_t>(p + 4);
            r.type = info & 0xFF;
            r.symbol = info >> 8;
            r.addend = load_be<int32_t>(p + 8);
            img.relocs_.push_back(r);
        }
    }
    return img;
}

std::pair<uint32_t, uint32_t> RpxImage::ImportRange() const {
    uint32_t lo = UINT32_MAX, hi = 0;
    for (const RpxSection& s : sections_) {
        if (s.type != SHT_RPL_IMPORTS || s.addr == 0) continue;
        lo = std::min(lo, s.addr);
        hi = std::max(hi, s.addr + s.size);
    }
    return {lo == UINT32_MAX ? 0 : lo, hi};
}

std::pair<uint32_t, uint32_t> RpxImage::AddressRange(bool code) const {
    uint32_t lo = UINT32_MAX, hi = 0;
    for (const RpxSection& s : sections_) {
        if (!(s.flags & SHF_ALLOC) || s.addr == 0) continue;
        if (s.type != SHT_PROGBITS && s.type != SHT_NOBITS) continue;   // skip loader-only tables
        if (bool(s.flags & SHF_EXECINSTR) != code) continue;
        lo = std::min(lo, s.addr);
        hi = std::max(hi, s.addr + s.size);
    }
    return {lo == UINT32_MAX ? 0 : lo, hi};
}

uint32_t RpxImage::TextAreaEnd() const {
    const auto [lo, hi] = AddressRange(true);
    const uint32_t base = lo ? (lo & ~0xFFFFu) : 0x02000000u;
    return std::max(hi, base + file_info_.text_size);
}

std::vector<RpxImportAlias> RpxImage::ImportAliases() const {
    // Symbol index -> import identity.
    auto import_of = [&](const RpxReloc& r) -> const RpxSymbol* {
        size_t base = 0;
        while (base < symbol_section_of_.size() && symbol_section_of_[base] != r.symtab_section) ++base;
        const size_t idx = base + r.symbol;
        if (idx >= symbols_.size()) return nullptr;
        const RpxSymbol& sym = symbols_[idx];
        if (sym.shndx == 0 || sym.shndx >= sections_.size()) return nullptr;
        if (sections_[sym.shndx].type != SHT_RPL_IMPORTS || sym.Type() == kSttSection) return nullptr;
        return &sym;
    };
    auto unrelocated = [&](const RpxReloc& r, uint32_t size) -> std::optional<uint32_t> {
        if (r.target_section >= sections_.size()) return std::nullopt;
        const RpxSection& s = sections_[r.target_section];
        const uint32_t at = r.offset & ~(size - 1);
        if (at < s.addr || at + size > s.addr + s.data.size()) return std::nullopt;
        return size == 4 ? load_be<uint32_t>(s.data.data() + (at - s.addr))
                         : uint32_t(load_be<uint16_t>(s.data.data() + (r.offset - s.addr)));
    };

    struct HalfPair {
        std::optional<uint32_t> hi, lo;
        bool ha = false;
    };
    std::map<const RpxSymbol*, HalfPair> halves;
    std::map<std::pair<const RpxSymbol*, uint32_t>, bool> seen;
    std::vector<RpxImportAlias> out;
    auto emit = [&](const RpxSymbol* sym, uint32_t address) {
        if (!seen.emplace(std::make_pair(sym, address), true).second) return;
        const RpxSection& sec = sections_[sym->shndx];
        RpxImportAlias a;
        a.address = address;
        a.module = sec.data.size() > 8 ? CStrAt(sec.data, 8) : std::string();
        if (a.module.ends_with(".rpl")) a.module.resize(a.module.size() - 4);
        a.name = sym->name;
        a.is_data = sec.name.starts_with(".dimport");
        out.push_back(std::move(a));
    };

    for (const RpxReloc& r : relocs_) {
        if (r.target_section >= sections_.size() || !(sections_[r.target_section].flags & SHF_EXECINSTR)) continue;
        const RpxSymbol* sym = import_of(r);
        if (!sym) continue;
        switch (r.type) {
        case R_PPC_REL24: {
            const auto insn = unrelocated(r, 4);
            if (!insn) break;
            int32_t li = int32_t(*insn & 0x03FFFFFCu);
            if (li & 0x02000000) li -= 0x04000000;
            emit(sym, ((*insn & 2) ? 0u : (r.offset & ~3u)) + uint32_t(li));
            break;
        }
        case R_PPC_ADDR16_HA:
        case R_PPC_ADDR16_HI:
            if (auto v = unrelocated(r, 2)) {
                halves[sym].hi = *v;
                halves[sym].ha = r.type == R_PPC_ADDR16_HA;
            }
            break;
        case R_PPC_ADDR16_LO:
            if (auto v = unrelocated(r, 2)) halves[sym].lo = *v;
            break;
        default:
            break;
        }
    }
    for (const auto& [sym, h] : halves) {
        if (!h.hi || !h.lo) continue;
        const uint32_t lo = h.ha ? uint32_t(int32_t(int16_t(*h.lo))) : *h.lo;
        emit(sym, (*h.hi << 16) + lo);
    }
    return out;
}

bool RpxImage::LoadInto(const Translate& translate, const ImportResolver& resolve, LoadStats* stats) const {
    LoadStats local;
    LoadStats& st = stats ? *stats : local;

    // 1. Copy allocatable sections.
    for (const RpxSection& s : sections_) {
        if (!(s.flags & SHF_ALLOC) || s.addr == 0 || s.size == 0) continue;
        // .symtab/.strtab/.shstrtab are flagged ALLOC (the Cafe loader keeps
        // them in loader memory) but the game never touches them.
        if (s.type != SHT_PROGBITS && s.type != SHT_NOBITS && s.type != SHT_RPL_IMPORTS) continue;
        uint8_t* dst = translate(s.addr, s.size);
        if (!dst) {
            SNX_ERROR("rpx", "section %s @%08x+%x is not mapped in guest memory", s.name.c_str(), s.addr, s.size);
            return false;
        }
        if (s.type == SHT_NOBITS) std::memset(dst, 0, s.size);
        else std::memcpy(dst, s.data.data(), std::min<size_t>(s.size, s.data.size()));
        ++st.sections_loaded;
    }

    // 2. Resolve import symbol values once (index by symbol position).
    std::vector<std::optional<uint32_t>> import_value(symbols_.size());
    for (size_t i = 0; i < symbols_.size(); ++i) {
        const RpxSymbol& sym = symbols_[i];
        if (sym.shndx == 0 || sym.shndx >= sections_.size()) continue;
        const RpxSection& sec = sections_[sym.shndx];
        if (sec.type != SHT_RPL_IMPORTS) continue;
        RpxImport imp{sec.data.size() > 8 ? CStrAt(sec.data, 8) : std::string(), sym.name, sym.value,
                      sec.name.starts_with(".dimport")};
        import_value[i] = resolve ? resolve(imp) : std::nullopt;
        if (!import_value[i]) import_value[i] = sym.value;   // fall back to the stub address
    }

    // Symbols are indexed per symtab; Cafe binaries have exactly one, so the
    // flat index is the per-table index. Guard anyway.
    auto symbol_value = [&](const RpxReloc& r) -> std::optional<uint32_t> {
        size_t base = 0;
        while (base < symbol_section_of_.size() && symbol_section_of_[base] != r.symtab_section) ++base;
        const size_t idx = base + r.symbol;
        if (idx >= symbols_.size()) return std::nullopt;
        if (import_value[idx]) return import_value[idx];
        return symbols_[idx].value;
    };

    // 3. Apply relocations (into guest memory, so values are written BE).
    for (const RpxReloc& r : relocs_) {
        if (r.target_section >= sections_.size() || !(sections_[r.target_section].flags & SHF_ALLOC)) {
            ++st.relocs_skipped;
            continue;
        }
        const auto sv = symbol_value(r);
        if (!sv) {
            ++st.relocs_skipped;
            continue;
        }
        const uint32_t S = *sv;
        const uint32_t A = uint32_t(r.addend);
        const uint32_t P = r.offset;
        const uint32_t value = S + A;
        uint8_t* p = translate(P, 4);
        if (!p) {
            ++st.relocs_skipped;
            continue;
        }

        switch (r.type) {
        case R_PPC_NONE: break;
        case R_PPC_ADDR32: store_be<uint32_t>(p, value); break;
        case R_PPC_ADDR16_LO: store_be<uint16_t>(p, uint16_t(value & 0xFFFF)); break;
        case R_PPC_ADDR16_HI: store_be<uint16_t>(p, uint16_t(value >> 16)); break;
        case R_PPC_ADDR16_HA: store_be<uint16_t>(p, uint16_t((value + 0x8000) >> 16)); break;
        case R_PPC_REL32: store_be<uint32_t>(p, value - P); break;
        case R_PPC_REL24: {
            const uint32_t delta = value - P;
            const uint32_t insn = load_be<uint32_t>(p);
            store_be<uint32_t>(p, (insn & 0xFC000003u) | (delta & 0x03FFFFFCu));
            break;
        }
        case R_PPC_REL14: {
            const uint32_t delta = value - P;
            const uint32_t insn = load_be<uint32_t>(p);
            store_be<uint32_t>(p, (insn & 0xFFFF0003u) | (delta & 0x0000FFFCu));
            break;
        }
        case R_PPC_GHS_REL16_HA: store_be<uint16_t>(p, uint16_t((value - P + 0x8000) >> 16)); break;
        case R_PPC_GHS_REL16_HI: store_be<uint16_t>(p, uint16_t((value - P) >> 16)); break;
        case R_PPC_GHS_REL16_LO: store_be<uint16_t>(p, uint16_t((value - P) & 0xFFFF)); break;
        case R_PPC_DTPMOD32: store_be<uint32_t>(p, file_info_.tls_module_index); break;
        case R_PPC_DTPREL32: store_be<uint32_t>(p, value); break;   // TLS offset; TLS block layout handled by the OS layer
        case R_PPC_EMB_SDA21: {
            // Low 21 bits: rA (5) + 16-bit offset from r13/r2. The section
            // decides the base register; GHS links SDA data around sda_base.
            const uint32_t insn = load_be<uint32_t>(p);
            const uint32_t base = (value >= file_info_.sda2_base - 0x8000 && value < file_info_.sda2_base + 0x8000)
                                      ? file_info_.sda2_base : file_info_.sda_base;
            const uint32_t reg = base == file_info_.sda2_base ? 2 : 13;
            store_be<uint32_t>(p, (insn & 0xFFE00000u) | (reg << 16) | ((value - base) & 0xFFFF));
            break;
        }
        default:
            ++st.relocs_unknown;
            continue;
        }
        ++st.relocs_applied;
    }
    if (st.relocs_unknown) SNX_WARN("rpx", "%u relocations of unsupported type were skipped", st.relocs_unknown);
    return true;
}

} // namespace splatnx::loader
