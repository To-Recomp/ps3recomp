// Front end tests on a synthetic PRX built in memory (no game data): loader, relocations, NIDs, function discovery,
// import thunks, jump tables, and the emitted code of the jump table function.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "emit.hpp"
#include "ppu.hpp"
#include "ps3rec/analysis.hpp"
#include "ps3rec/elf.hpp"
#include "ps3rec/nid.hpp"

using namespace ps3rec;

static int g_fail = 0;
#define CHECK(c)                                                                         \
    do                                                                                   \
    {                                                                                    \
        if (!(c))                                                                        \
        {                                                                                \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                    \
            g_fail++;                                                                    \
        }                                                                                \
    } while (0)

static void p16(std::vector<uint8_t>& b, size_t o, uint16_t v) { b[o] = uint8_t(v >> 8); b[o + 1] = uint8_t(v); }
static void p32(std::vector<uint8_t>& b, size_t o, uint32_t v) { for (int i = 0; i < 4; i++) b[o + i] = uint8_t(v >> (24 - 8 * i)); }
static void p64(std::vector<uint8_t>& b, size_t o, uint64_t v) { p32(b, o, uint32_t(v >> 32)); p32(b, o + 4, uint32_t(v)); }
static void pstr(std::vector<uint8_t>& b, size_t o, const char* s) { std::memcpy(&b[o], s, std::strlen(s) + 1); }

// Machine code assembled with LLVM (powerpc64): see the comments for the sequence.
static const uint32_t kCode[] = {
    0x48000009, 0x4E800020,                                                                         // 0x100 A: bl B ; blr
    0x38600007, 0x4E800020,                                                                         // 0x108 B: li 3,7 ; blr
    0x2B830002, 0x419D0038, 0x81628000, 0x546916BA, 0x7C0B482E, 0x7C0007B4, 0x7C005A14, 0x7C0903A6, 0x4E800420, // 0x110 D: switch on r3 (0..2); the table base r11 is the RA of the lwzx
    0x3860000A, 0x4E800020, 0x38600014, 0x4E800020, 0x3860001E, 0x4E800020, 0x3860FFFF, 0x4E800020, // cases, default
    0x39800000, 0x658C0000, 0x818C0000, 0xF8410028, 0x800C0000, 0x804C0004, 0x7C0903A6, 0x4E800420  // 0x154 C: import thunk
};

static std::vector<uint8_t> build_prx()
{
    std::vector<uint8_t> f(0x1000, 0);
    std::memcpy(&f[0], "\x7f" "ELF\x02\x02\x01\x66", 8);
    p16(f, 16, 0xFFA4); p16(f, 18, 21); p32(f, 20, 1);
    p64(f, 32, 64); p16(f, 52, 64); p16(f, 54, 56); p16(f, 56, 3);
    auto ph = [&](int i, uint32_t type, uint32_t flags, uint64_t off, uint64_t va, uint64_t pa, uint64_t fsz, uint64_t msz) {
        size_t o = 64 + 56 * size_t(i);
        p32(f, o, type); p32(f, o + 4, flags); p64(f, o + 8, off); p64(f, o + 16, va); p64(f, o + 24, pa); p64(f, o + 32, fsz); p64(f, o + 40, msz); p64(f, o + 48, 16);
    };
    const size_t S0 = 0x100, S1 = 0x500, REL = 0x800;
    ph(0, 1, 5, S0, 0, S0 + 0x3B0, 0x400, 0x400);
    ph(1, 1, 6, S1, 0x1000, 0, 0x300, 0x400);
    // code
    for (size_t i = 0; i < sizeof kCode / 4; i++) p32(f, S0 + 0x100 + 4 * i, kCode[i]);
    // strings, NID arrays
    pstr(f, S0 + 0x2C0, "testlib"); pstr(f, S0 + 0x2C8, "syslib");
    p32(f, S0 + 0x2E0, 0xbc9a0086); p32(f, S0 + 0x2E4, 0x1210);        // management: module_start
    p32(f, S0 + 0x2E8, 0x11111111); p32(f, S0 + 0x2EC, 0x1200);        // testlib export
    p32(f, S0 + 0x2F0, 0x22222222);                                    // syslib import NID
    auto lib = [&](size_t o, uint8_t size, uint16_t attr, uint16_t nf, uint32_t name, uint32_t nids, uint32_t addrs) {
        f[o] = size; p16(f, o + 2, 1); p16(f, o + 4, attr); p16(f, o + 6, nf);
        p32(f, o + 16, name); p32(f, o + 20, nids); p32(f, o + 24, addrs);
    };
    lib(S0 + 0x340, 0x1c, 0x8000, 1, 0, 0x2E0, 0x2E4);
    lib(S0 + 0x35C, 0x1c, 0x0001, 1, 0x2C0, 0x2E8, 0x2EC);
    // syslib imports one function whose address the program takes (attribute 0x2000: a second array after the NIDs holds the
    // head of its fixup chain) and one variable (its stub slot holds the head of the fixup chain)
    lib(S0 + 0x380, 0x2c, 0x2009, 1, 0x2C8, 0x2F0, 0x1100);
    p16(f, S0 + 0x380 + 8, 1); p32(f, S0 + 0x380 + 28, 0x2F8); p32(f, S0 + 0x380 + 32, 0x1110);
    p32(f, S0 + 0x2F4, 0x1140);   // function fixup chain
    p32(f, S0 + 0x2F8, 0x33333333);  // variable NID
    p32(f, S1 + 0x110, 0x1180);   // variable stub slot: fixup chain
    {
        const uint32_t fchain[] = { 6, 0x11E0, 0, 4, 0x11E4, 0, 1, 0x11E8, 4, 0, 0, 0 };
        const uint32_t vchain[] = { 1, 0x11C0, 0, 6, 0x11C4, 0, 4, 0x11C6, 8, 57, 0x11C8, 0, 0, 0, 0 };
        for (size_t i = 0; i < sizeof fchain / 4; i++) p32(f, S1 + 0x140 + 4 * i, fchain[i]);
        for (size_t i = 0; i < sizeof vchain / 4; i++) p32(f, S1 + 0x180 + 4 * i, vchain[i]);
        p16(f, S1 + 0x1C8, 3);  // an LO_DS field keeps its two low bits
    }
    // module info
    size_t mi = S0 + 0x3B0;
    p16(f, mi, 0); f[mi + 2] = 0; f[mi + 3] = 1; pstr(f, mi + 4, "TestMod");
    p32(f, mi + 32, 0x9000); p32(f, mi + 36, 0x340); p32(f, mi + 40, 0x378); p32(f, mi + 44, 0x380); p32(f, mi + 48, 0x3AC);
    // data: table of jump offsets relative to the table base, import slot (the stub address), descriptors
    const uint32_t table = 0x1004, targets[3] = { 0x134, 0x13C, 0x144 };
    for (int i = 0; i < 3; i++) p32(f, S1 + 4 + 4 * i, targets[i] - table);
    p32(f, S1 + 0x100, 0x154); // slot content in the file: the address of the import stub
    // relocations: {offset in segment, index_value, index_addr, type, ptr}
    struct R { uint64_t off; uint8_t iv, ia; uint32_t type; uint64_t ptr; };
    const R rel[] = {
        { 0x000, 1, 1, 1, 0x4 },          // TOC slot -> jump table
        { 0x100, 0, 1, 1, 0x154 },        // import slot -> stub
        { 0x200, 0, 1, 1, 0x100 }, { 0x204, 0, 1, 1, 0x9000 },   // OPD of the exported function A
        { 0x210, 0, 1, 1, 0x108 }, { 0x214, 0, 1, 1, 0x9000 },   // OPD of module_start (B)
        { 0x220, 0, 1, 1, 0x110 }, { 0x224, 0, 1, 1, 0x9000 },   // OPD of D, found only by the descriptor scan
        { 0x15A, 1, 0, 5, 0x100 },        // oris immediate: high half of the slot address
        { 0x15E, 1, 0, 4, 0x100 },        // lwz displacement: low half
    };
    for (size_t i = 0; i < sizeof rel / sizeof rel[0]; i++)
    {
        size_t o = REL + 24 * i;
        p64(f, o, rel[i].off); f[o + 10] = rel[i].iv; f[o + 11] = rel[i].ia; p32(f, o + 12, rel[i].type); p64(f, o + 16, rel[i].ptr);
    }
    ph(2, 0x700000a4, 0, REL, 0, 0, 24 * sizeof rel / sizeof rel[0], 0);
    f.resize(REL + 24 * (sizeof rel / sizeof rel[0]));
    return f;
}

int main()
{
    // NID vectors of public SDK names (SHA-1 with the fixed suffix, first four bytes little endian)
    CHECK(nid_of("sys_initialize_tls") == 0x744680a2);
    CHECK(nid_of("sys_lwmutex_create") == 0x2f85c0ef);

    // decoder: Cell-only instructions and a few forms with known words
    ppu::Insn in;
    CHECK(ppu::decode(0x7C2020CE | 0, 0, in) && in.op == ppu::Op::LVX);     // lvx 1,0,4
    uint32_t lvlx = (31u << 26) | (1u << 21) | (0u << 16) | (4u << 11) | (519u << 1);
    CHECK(ppu::decode(lvlx, 0, in) && in.op == ppu::Op::LVLX && in.d == 1 && in.b == 4);
    CHECK(ppu::decode(0x4E800020, 0, in) && in.op == ppu::Op::BCLR && !in.lk && in.d == 20);
    CHECK(ppu::decode(0x48000009, 0x100, in) && in.op == ppu::Op::B && in.lk && in.target == 0x108);
    CHECK(!ppu::decode(0x00000000, 0, in));

    Module m;
    std::string err;
    CHECK(m.parse_bytes(build_prx(), "TestMod", err));
    CHECK(m.is_prx() && m.module_name == "TestMod");
    CHECK(m.exports.size() == 2 && m.exports[0].library.empty() && m.exports[0].nid == 0xbc9a0086 && m.exports[1].library == "testlib");
    CHECK(m.imports.size() == 2 && m.imports[0].library == "syslib" && m.imports[0].nid == 0x22222222 && m.imports[0].slot == 0x1100 && m.imports[0].stub == 0x154);
    CHECK(m.imports[0].refs == 0x1140 && !m.imports[0].is_var);
    CHECK(m.imports[1].is_var && m.imports[1].nid == 0x33333333 && m.imports[1].slot == 0x1110 && m.imports[1].refs == 0x1180);
    CHECK(m.import_refs(m.imports[0]).size() == 3 && m.import_refs(m.imports[1]).size() == 4);
    CHECK(m.relocs.size() == 10);

    const uint32_t base = 0x01000000;
    Image img = m.build_image(base);
    CHECK(img.errors.empty() && img.reloc_applied == 10);
    auto word = [&](uint32_t a) { const uint8_t* p = &img.mem[a - base]; return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; };
    CHECK(word(base + 0x1000) == base + 0x1004);       // ADDR32
    CHECK((word(base + 0x158) & 0xFFFF) == 0x0100);    // ADDR16_HI of base + 0x1100
    CHECK((word(base + 0x15C) & 0xFFFF) == 0x1100);    // ADDR16_LO
    CHECK(word(base + 0x1100) == base + 0x154 && word(base + 0x1204) == base + 0x9000);

    // Import fixups (not in the PRX relocation segment): a function descriptor / variable address patched into code and data
    {
        const uint32_t opd = 0x02345678, var = 0x0123ABCD;
        const bool ok = m.patch_import(img, m.imports[0], opd) && m.patch_import(img, m.imports[1], var);
        CHECK(ok);
        for (const std::string& e : img.errors) std::printf("  patch error: %s\n", e.c_str());
        const uint8_t* d = &img.mem[0];
        auto h16 = [&](uint32_t a) { return uint32_t(d[a - base]) << 8 | d[a - base + 1]; };
        CHECK(h16(base + 0x11E0) == 0x0234);               // ADDR16_HA of 0x02345678 (bit 15 of the low half clear)
        CHECK(h16(base + 0x11E4) == 0x5678);               // ADDR16_LO
        CHECK(word(base + 0x11E8) == opd + 4);             // ADDR32 with an addend
        CHECK(word(base + 0x11C0) == var);
        CHECK(h16(base + 0x11C4) == 0x0124);               // HA: 0x0123ABCD rounds up
        CHECK(h16(base + 0x11C6) == uint16_t(var + 8));    // LO with an addend
        CHECK(h16(base + 0x11C8) == 0xABCF);               // LO_DS: bits 2..15 of the address, the field's low two bits kept
    }

    Analysis A = analyse(m, img);
    CHECK(A.toc == base + 0x9000);
    for (uint32_t e : { 0x100u, 0x108u, 0x110u, 0x154u })
        CHECK(A.functions.count(base + e) == 1);
    CHECK(A.functions.size() == 4);
    if (A.functions.count(base + 0x110))
    {
        const Function& d = A.functions.at(base + 0x110);
        CHECK(d.end == base + 0x154 && (d.origins & ORIGIN_OPD) && !(d.origins & ORIGIN_CALL));
    }
    if (A.functions.count(base + 0x154))
    {
        const Function& t = A.functions.at(base + 0x154);
        CHECK(t.import_thunk && t.import_slot == base + 0x1100 && (t.origins & ORIGIN_IMPORT_STUB));
    }
    if (A.functions.count(base + 0x100))
        CHECK((A.functions.at(base + 0x100).origins & ORIGIN_EXPORT));
    if (A.functions.count(base + 0x108))
        CHECK((A.functions.at(base + 0x108).origins & ORIGIN_CALL) && (A.functions.at(base + 0x108).origins & ORIGIN_EXPORT));
    CHECK(A.jump_tables.size() == 1 && A.stats.jump_tables_unresolved == 0 && A.stats.import_thunks == 1);
    if (A.jump_tables.size() == 1)
    {
        const JumpTable& jt = A.jump_tables.begin()->second;
        CHECK(jt.bctr == base + 0x130 && jt.table == base + 0x1004 && jt.relative && jt.bounded && jt.count == 3);
        CHECK(jt.targets == std::vector<uint32_t>({ base + 0x134, base + 0x13C, base + 0x144 }));
    }

    // emitted code of D: a switch over the target addresses, direct host calls for A -> B
    ppu::FunctionSpec spec;
    spec.name = "fD";
    spec.base = base + 0x110;
    for (uint32_t a = base + 0x110; a < base + 0x154; a += 4)
        spec.words.push_back(word(a));
    spec.jump_tables[base + 0x130] = A.jump_tables.begin()->second.targets;
    spec.data.emplace_back(base + 0x134, base + 0x134); // none: the table is in the data segment
    std::string code;
    ppu::emit_function(spec, code, nullptr);
    CHECK(code.find("switch (ctx.ctr.u32)") != std::string::npos);
    CHECK(code.find("case 0x1000134: goto loc_1000134;") != std::string::npos);
    CHECK(code.find("ps3rt_unimplemented") != std::string::npos); // out-of-range index guard
    CHECK(code.find("loc_100014C:;") != std::string::npos);        // default label

    std::printf(g_fail ? "front end: %d failures\n" : "front end: all checks passed\n", g_fail);
    return g_fail ? 1 : 0;
}
