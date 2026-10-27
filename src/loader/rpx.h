// SPDX-License-Identifier: MIT
// RPX/RPL loader (Cafe OS executable / shared library format).
//
// RPX/RPL are ELF32, big-endian, e_machine = EM_PPC, OSABI 0xCA, with Cafe
// extensions:
//   * Sections flagged SHF_RPL_ZLIB (0x08000000) are zlib-compressed: the
//     section starts with a u32 BE uncompressed size followed by a zlib stream.
//   * SHT_RPL_EXPORTS / SHT_RPL_IMPORTS / SHT_RPL_CRCS / SHT_RPL_FILEINFO
//     carry the dynamic-link tables and loader parameters (stack/heap sizes).
//   * Imports live in ".fimport_<module>" (functions) and ".dimport_<module>"
//     (data) sections; symbols whose st_shndx points at those sections are the
//     imported symbols, and their st_value is the stub address the code calls.
//
// In a static-recompilation port the *code* is translated ahead of time
// (RebrewU), so at runtime this loader is only responsible for:
//   1. Mapping the allocatable sections (.data/.rodata/.bss/...) into guest
//      memory at their link addresses (0x02000000 text, 0x10000000 data).
//   2. Applying relocations, resolving data imports to host-provided guest
//      objects and function imports to their HLE thunk addresses.
//   3. Exposing RPL_FILEINFO (stack size, heap size, SDA bases) to the OS layer.
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace splatnx::loader {

enum : uint32_t {
    SHT_NULL = 0, SHT_PROGBITS = 1, SHT_SYMTAB = 2, SHT_STRTAB = 3, SHT_RELA = 4, SHT_NOBITS = 8,
    SHT_RPL_EXPORTS = 0x80000001, SHT_RPL_IMPORTS = 0x80000002, SHT_RPL_CRCS = 0x80000003,
    SHT_RPL_FILEINFO = 0x80000004,
};
enum : uint32_t { SHF_WRITE = 0x1, SHF_ALLOC = 0x2, SHF_EXECINSTR = 0x4, SHF_RPL_ZLIB = 0x08000000 };

/// RPL_FILEINFO v4.2 (all fields big-endian on disk; stored host-endian here).
struct RplFileInfo {
    uint32_t version = 0;          // 0xCAFE0402
    uint32_t text_size = 0, text_align = 0;
    uint32_t data_size = 0, data_align = 0;
    uint32_t load_size = 0, load_align = 0;
    uint32_t temp_size = 0;
    uint32_t tramp_adjust = 0;
    uint32_t sda_base = 0;         // r13
    uint32_t sda2_base = 0;        // r2
    uint32_t stack_size = 0;       // main thread stack
    uint32_t filename_offset = 0;
    uint32_t flags = 0;            // bit0: RPX (vs RPL)
    uint32_t heap_size = 0;
    uint32_t tag_offset = 0;
    uint32_t min_version = 0;
    int32_t compression_level = 0;
    uint32_t tramp_addition = 0;
    uint32_t file_info_pad = 0;
    uint32_t cafe_sdk_version = 0;
    uint32_t cafe_sdk_revision = 0;
    uint16_t tls_module_index = 0;
    uint16_t tls_align_shift = 0;
    uint32_t runtime_file_info_size = 0;
};

struct RpxSection {
    std::string name;
    uint32_t type = 0, flags = 0, addr = 0, size = 0;   // size = uncompressed size
    uint32_t link = 0, info = 0, addralign = 0, entsize = 0;
    std::vector<uint8_t> data;                          // decompressed contents (empty for NOBITS)
};

struct RpxSymbol {
    std::string name;
    uint32_t value = 0, size = 0;
    uint8_t info = 0, other = 0;
    uint16_t shndx = 0;
    [[nodiscard]] uint8_t Type() const { return info & 0xF; }     // STT_FUNC = 2, STT_OBJECT = 1
    [[nodiscard]] uint8_t Binding() const { return info >> 4; }
};

struct RpxImport {
    std::string module;     // "coreinit", "gx2", "vpad", ...
    std::string name;       // "OSCreateThread"
    uint32_t stub_addr = 0; // address the code branches to / data import slot
    bool is_data = false;
};

struct RpxExport {
    std::string name;
    uint32_t addr = 0;
    bool is_data = false;
};

/// Address the *code* uses for an import before the Cafe loader links it.
///
/// A `bl` cannot reach the 0xC000xxxx stub area from .text, so the GHS
/// linker points each import call at a trampoline slot after .text
/// (inside RPL_FILEINFO.textSize) and the console loader fills it in. Data
/// imports are addressed the same way through lis/addi pairs. Statically
/// recompiled code keeps these pre-link addresses, so the runtime must bind
/// HLE functions — and place data-import values — at the alias addresses.
struct RpxImportAlias {
    uint32_t address = 0;
    std::string module;
    std::string name;
    bool is_data = false;
};

struct RpxReloc {
    uint32_t target_section = 0;   // section the relocation patches
    uint32_t offset = 0;           // absolute guest address (r_offset)
    uint32_t type = 0;
    uint32_t symbol = 0;           // index into the symbol table of `symtab_section`
    uint32_t symtab_section = 0;
    int32_t addend = 0;
};

struct LoadStats {
    uint32_t sections_loaded = 0;
    uint32_t relocs_applied = 0;
    uint32_t relocs_skipped = 0;
    uint32_t relocs_unknown = 0;
};

class RpxImage {
public:
    /// Translate a guest range to a host pointer, or nullptr if unmapped.
    using Translate = std::function<uint8_t*(uint32_t guest_addr, uint32_t size)>;
    /// Resolve an import to the guest address it should point at.
    using ImportResolver = std::function<std::optional<uint32_t>(const RpxImport&)>;

    [[nodiscard]] static std::optional<RpxImage> Parse(std::span<const uint8_t> file, std::string* error = nullptr);

    [[nodiscard]] uint32_t Entry() const { return entry_; }
    /// RPL_FILEINFO flags bit 1 marks the main executable (RPX); RPLs clear it.
    [[nodiscard]] bool IsRpx() const { return file_info_.flags & 2; }
    [[nodiscard]] const RplFileInfo& FileInfo() const { return file_info_; }
    [[nodiscard]] const std::vector<RpxSection>& Sections() const { return sections_; }
    [[nodiscard]] const std::vector<RpxSymbol>& Symbols() const { return symbols_; }
    [[nodiscard]] const std::vector<RpxImport>& Imports() const { return imports_; }
    [[nodiscard]] const std::vector<RpxExport>& Exports() const { return exports_; }
    [[nodiscard]] const std::vector<RpxReloc>& Relocations() const { return relocs_; }

    /// [lowest, highest) guest address covered by loadable code or data sections.
    [[nodiscard]] std::pair<uint32_t, uint32_t> AddressRange(bool code) const;
    /// [lowest, highest) of the .fimport/.dimport stub area (0xC000xxxx on Cafe).
    [[nodiscard]] std::pair<uint32_t, uint32_t> ImportRange() const;

    /// Pre-link import addresses used by the code (see RpxImportAlias).
    [[nodiscard]] std::vector<RpxImportAlias> ImportAliases() const;

    /// End of the text area including the loader's trampolines
    /// (0x02000000 + RPL_FILEINFO.textSize).
    [[nodiscard]] uint32_t TextAreaEnd() const;

    /// Copy allocatable sections into guest memory and apply relocations.
    bool LoadInto(const Translate& translate, const ImportResolver& resolve, LoadStats* stats = nullptr) const;

private:
    uint32_t entry_ = 0;
    RplFileInfo file_info_{};
    std::vector<RpxSection> sections_;
    std::vector<RpxSymbol> symbols_;
    std::vector<uint32_t> symbol_section_of_;   // which SHT_SYMTAB each symbol came from
    std::vector<RpxImport> imports_;
    std::vector<RpxExport> exports_;
    std::vector<RpxReloc> relocs_;
};

/// PPC relocation types used by Cafe toolchains (GHS).
enum : uint32_t {
    R_PPC_NONE = 0, R_PPC_ADDR32 = 1, R_PPC_ADDR24 = 2, R_PPC_ADDR16 = 3, R_PPC_ADDR16_LO = 4,
    R_PPC_ADDR16_HI = 5, R_PPC_ADDR16_HA = 6, R_PPC_ADDR14 = 7, R_PPC_REL24 = 10, R_PPC_REL14 = 11,
    R_PPC_REL32 = 26, R_PPC_DTPMOD32 = 68, R_PPC_DTPREL32 = 78, R_PPC_EMB_SDA21 = 109,
    R_PPC_EMB_RELSDA = 116, R_PPC_GHS_REL16_HA = 251, R_PPC_GHS_REL16_HI = 252, R_PPC_GHS_REL16_LO = 253,
};

[[nodiscard]] const char* RelocTypeName(uint32_t type);

} // namespace splatnx::loader
