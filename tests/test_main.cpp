// SPDX-License-Identifier: MIT
// Host unit tests for the platform-independent pieces. No game data needed.
#include "assets/sarc.h"
#include "assets/vfs.h"
#include "assets/yaz0.h"
#include "common/bswap.h"
#include "runtime/rebrewu_runtime.h"
#include "os/memory/guest_heap.h"

#include "glue/GX2SurfaceCalc.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace splatnx;
using namespace splatnx::assets;

static int g_failures = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures;                                                        \
        }                                                                        \
    } while (0)

static void TestBswap() {
    be<uint32_t> v = 0x11223344u;
    uint8_t raw[4];
    std::memcpy(raw, &v, 4);
    CHECK(raw[0] == 0x11 && raw[3] == 0x44);
    CHECK(v == 0x11223344u);
    CHECK(load_be<uint16_t>(raw) == 0x1122);
    be<float> f = 1.0f;
    std::memcpy(raw, &f, 4);
    CHECK(raw[0] == 0x3F && raw[1] == 0x80);
}

static void TestYaz0() {
    // "abc" literal + back-reference (distance 3, length 7) -> "abcabcabca"
    const uint8_t stream[] = {'Y', 'a', 'z', '0', 0, 0, 0, 10, 0, 0, 0, 0, 0, 0, 0, 0,
                              0xE0, 'a', 'b', 'c', 0x50, 0x02};
    std::vector<uint8_t> out;
    CHECK(Yaz0Decompress(stream, out));
    CHECK(std::string(out.begin(), out.end()) == "abcabcabca");

    // Truncated input must fail cleanly.
    CHECK(!Yaz0Decompress(std::span(stream, sizeof(stream) - 1), out));
}

static std::vector<uint8_t> BuildSarc(const std::vector<std::pair<std::string, std::string>>& files) {
    // Nodes must be sorted by hash.
    struct N { uint32_t hash; std::string name, data; };
    std::vector<N> nodes;
    for (auto& [n, d] : files) nodes.push_back({Sarc::HashName(n), n, d});
    std::sort(nodes.begin(), nodes.end(), [](auto& a, auto& b) { return a.hash < b.hash; });

    std::vector<uint8_t> names;
    std::vector<uint32_t> name_off;
    for (auto& n : nodes) {
        name_off.push_back(uint32_t(names.size()));
        names.insert(names.end(), n.name.begin(), n.name.end());
        names.push_back(0);
        while (names.size() % 4) names.push_back(0);
    }
    const uint32_t sfat = 0x14, sfnt = sfat + 0x0C + uint32_t(nodes.size()) * 0x10;
    uint32_t data_off = sfnt + 8 + uint32_t(names.size());
    data_off = (data_off + 0x7F) & ~0x7Fu;

    std::vector<uint8_t> out(data_off);
    std::memcpy(out.data(), "SARC", 4);
    store_be<uint16_t>(&out[4], 0x14);
    store_be<uint16_t>(&out[6], 0xFEFF);
    store_be<uint32_t>(&out[0x0C], data_off);
    store_be<uint16_t>(&out[0x10], 0x0100);
    std::memcpy(&out[sfat], "SFAT", 4);
    store_be<uint16_t>(&out[sfat + 4], 0x0C);
    store_be<uint16_t>(&out[sfat + 6], uint16_t(nodes.size()));
    store_be<uint32_t>(&out[sfat + 8], 0x65);
    uint32_t cursor = 0;
    for (size_t i = 0; i < nodes.size(); ++i) {
        uint8_t* p = &out[sfat + 0x0C + i * 0x10];
        store_be<uint32_t>(p, nodes[i].hash);
        store_be<uint32_t>(p + 4, 0x01000000u | (name_off[i] / 4));
        store_be<uint32_t>(p + 8, cursor);
        store_be<uint32_t>(p + 12, cursor + uint32_t(nodes[i].data.size()));
        cursor += uint32_t(nodes[i].data.size());
    }
    std::memcpy(&out[sfnt], "SFNT", 4);
    store_be<uint16_t>(&out[sfnt + 4], 8);
    std::memcpy(&out[sfnt + 8], names.data(), names.size());
    for (auto& n : nodes) out.insert(out.end(), n.data.begin(), n.data.end());
    store_be<uint32_t>(&out[8], uint32_t(out.size()));
    return out;
}

static void TestSarc() {
    auto blob = BuildSarc({{"Model/Inkling.bfres", "BFRES!"}, {"Env/Env.byaml", "BYAML"}, {"a.txt", "x"}});
    auto sarc = Sarc::Parse(std::move(blob));
    CHECK(sarc.has_value());
    if (!sarc) return;
    CHECK(sarc->BigEndian());
    CHECK(sarc->Entries().size() == 3);
    auto d = sarc->Read("Model/Inkling.bfres");
    CHECK(d && std::string(d->begin(), d->end()) == "BFRES!");
    auto e = sarc->Read("Env/Env.byaml");
    CHECK(e && std::string(e->begin(), e->end()) == "BYAML");
    CHECK(!sarc->Read("missing.bin"));
}

static void TestVfsNormalize() {
    CHECK(Vfs::Normalize("/vol/content//Pack/../Model/./a.szs") == std::optional<std::string>("/vol/content/Model/a.szs"));
    CHECK(!Vfs::Normalize("/../etc"));
    CHECK(Vfs::Normalize("vol\\code\\app.xml") == std::optional<std::string>("/vol/code/app.xml"));
}

static void TestExpHeap() {
    using splatnx::os::ExpHeap;
    ExpHeap heap(0x10000000, 0x10000);
    const uint32_t a = heap.Alloc(100, 0x20);
    const uint32_t b = heap.Alloc(100, 0x20);
    const uint32_t tail = heap.Alloc(0x100, -0x100);   // negative alignment: from the tail
    CHECK(a == 0x10000000 && (b % 0x20) == 0 && b > a);
    CHECK(tail % 0x100 == 0 && tail + 0x100 <= 0x10010000 && tail > b);
    CHECK(heap.BlockSize(a) == 100);
    CHECK(heap.Free(a) && heap.Free(b) && heap.Free(tail));
    CHECK(!heap.Free(a));                                 // double free rejected
    CHECK(heap.TotalFree() == 0x10000);                   // everything coalesced back
    CHECK(heap.AllocatableSize(4) == 0x10000);
    CHECK(heap.Alloc(0x20000, 4) == 0);                   // too big
}

static void TestFrmHeap() {
    using splatnx::os::FrmHeap;
    FrmHeap heap(0x20000000, 0x1000);
    const uint32_t head = heap.Alloc(0x100, 0x40);
    const uint32_t tail = heap.Alloc(0x100, -0x40);
    CHECK(head == 0x20000000 && tail == 0x20000F00);
    CHECK(heap.AllocatableSize(4) == 0xE00);
    heap.Free(FrmHeap::kFreeAll);
    CHECK(heap.AllocatableSize(4) == 0x1000);
}

// --- Recompiled-code runtime semantics (src/runtime/rebrewu_runtime.h) -------
static void TestRuntimeInteger() {
    CHECK(rbrew_rlwinm(0x12345678u, 0, 24, 31) == 0x78u);          // clrlwi r, r, 24
    CHECK(rbrew_rlwinm(0x12345678u, 8, 0, 31) == 0x34567812u);     // rotlwi 8
    CHECK(rbrew_rlwinm(0xFFFFFFFFu, 0, 30, 1) == 0xC0000003u);     // wrapped mask
    CHECK(rbrew_cmp_s32(0xFFFFFFFFu, 1) == 8u);                    // -1 < 1 signed
    CHECK(rbrew_cmp_u32(0xFFFFFFFFu, 1) == 4u);                    // but > unsigned
    CHECK(rbrew_cmp_f64(NAN, 1.0) == 1u);
    CHECK(rbrew_divw(0x80000000u, 0xFFFFFFFFu) == 0xFFFFFFFFu);
    CHECK(rbrew_divw(7, 0) == 0 && rbrew_divwu(7, 0) == 0);
    CHECK(rbrew_clz32(0) == 32 && rbrew_clz32(1) == 31);

    CPUState cpu{};
    double out = 0;
    rbrew_fctiwz(&cpu, out, -3.9, false);
    CHECK(rbrew_fpr_low_word(out) == uint32_t(-3));
    rbrew_fctiwz(&cpu, out, 1e20, false);
    CHECK(rbrew_fpr_low_word(out) == 0x7FFFFFFFu);
}

static void TestRuntimePairedSingles() {
    std::vector<uint8_t> mem(0x100, 0);
    CPUState cpu{};
    cpu.mem = mem.data();
    rbrew_init_gqrs(&cpu);

    // ps_add f1, f2, f3   (op 4, xo 21)
    cpu.f[2] = 1.5; cpu.ps1[2] = 2.0;
    cpu.f[3] = 0.25; cpu.ps1[3] = -4.0;
    rbrew_ps_constant<(4u << 26) | (1u << 21) | (2u << 16) | (3u << 11) | (21u << 1)>(&cpu);
    CHECK(cpu.f[1] == 1.75 && cpu.ps1[1] == -2.0);

    // ps_merge10 f4, f2, f3 -> (f2.ps1, f3.ps0)
    rbrew_ps_constant<(4u << 26) | (4u << 21) | (2u << 16) | (3u << 11) | (592u << 1)>(&cpu);
    CHECK(cpu.f[4] == 2.0 && cpu.ps1[4] == 0.25);

    // psq_l f5, 0x10(r6), w=0, GQR2 (u8, scale 0)
    mem[0x10] = 200;
    mem[0x11] = 7;
    cpu.r[6] = 0;
    rbrew_ps_constant<(56u << 26) | (5u << 21) | (6u << 16) | (2u << 12) | 0x10u>(&cpu);
    CHECK(cpu.f[5] == 200.0 && cpu.ps1[5] == 7.0);

    // psq_st f1, 0x20(r6), w=1, GQR0 (float): stores only slot 0, big-endian
    rbrew_ps_constant<(60u << 26) | (1u << 21) | (6u << 16) | (1u << 15) | 0x20u>(&cpu);
    CHECK(load_be<float>(mem.data() + 0x20) == 1.75f && load_be<uint32_t>(mem.data() + 0x24) == 0);

    // ps_madd f7, f2, f3(c), f2(b): f7 = f2*f3 + f2 per slot (A-form: a=2, b=2, c=3)
    rbrew_ps_constant<(4u << 26) | (7u << 21) | (2u << 16) | (2u << 11) | (3u << 6) | (29u << 1)>(&cpu);
    CHECK(cpu.f[7] == 1.5 * 0.25 + 1.5 && cpu.ps1[7] == 2.0 * -4.0 + 2.0);
}


// GX2CalcSurfaceSizeAndAlignment (Cemu's port on AddrLib) for Splatoon's
// TV/DRC render target shapes and a texture too small for macro tiling.
static void TestSurfaceCalc() {
    auto calc = [](uint32_t w, uint32_t h, uint32_t format, uint32_t res_flag, uint32_t out[4]) {
        uint8_t s[0x74] = {};
        auto put = [&](uint32_t off, uint32_t v) { store_be<uint32_t>(s + off, v); };
        put(0x00, 1);   // 2D
        put(0x04, w);
        put(0x08, h);
        put(0x0C, 1);
        put(0x10, 1);
        put(0x14, format);
        put(0x1C, res_flag);
        cemu_latte::CalcSurfaceSizeAndAlignment(s);
        out[0] = load_be<uint32_t>(s + 0x20);   // image size
        out[1] = load_be<uint32_t>(s + 0x3C);   // pitch
        out[2] = load_be<uint32_t>(s + 0x30);   // tile mode
        out[3] = load_be<uint32_t>(s + 0x34);   // swizzle
    };
    uint32_t r[4];
    calc(1280, 720, 0x19, 2, r);
    CHECK(r[0] == 3686400 && r[1] == 1280 && r[2] == 4 && r[3] == 0xD0000);
    calc(854, 480, 0x19, 2, r);
    CHECK(r[0] == 1658880 && r[1] == 864);   // pitch aligned to a 32-pixel macro tile
    calc(4, 4, 0x1A, 1, r);   // too small for a macro tile: 1D, no swizzle stop level
    CHECK(r[2] == 2 && r[3] == 0);
}

int main() {
    TestSurfaceCalc();
    TestBswap();
    TestRuntimeInteger();
    TestRuntimePairedSingles();
    TestExpHeap();
    TestFrmHeap();
    TestYaz0();
    TestSarc();
    TestVfsNormalize();
    if (g_failures) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("all tests passed\n");
    return 0;
}
