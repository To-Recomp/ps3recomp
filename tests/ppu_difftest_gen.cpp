// ppu-difftest-gen <outdir> <words per op> <seed> [families]: writes outdir/programs.txt and outdir/gen.cpp for tools/ppu_difftest.py.
// Programs are random encodings of every integer / branch / load-store / CR / SPR instruction of the table (and, with the `fp` and
// `vec` families, floating point and AltiVec), translated by the same emitter as the game. families: int (default), fp, vec, all.
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "emit.hpp"

using ppu::Op;

enum Kind { K_ALU = 0, K_MEMD = 1, K_MEMX = 2, K_BC = 3, K_BCLR = 4, K_BCCTR = 5, K_RESERVE = 6, K_STRING = 7, K_FP = 8, K_VEC = 9, K_FPMEMD = 10, K_FPMEMX = 11, K_VMEM = 12 };

static bool in(Op op, std::initializer_list<Op> l)
{
    for (Op o : l)
        if (o == op) return true;
    return false;
}

static int classify(Op op, bool want_int, bool want_fp, bool want_vec)
{
    using O = Op;
    if (in(op, { O::SC, O::TW, O::TD, O::TWI, O::TDI, O::RFID, O::MFMSR, O::MTMSR, O::MTMSRD, O::MFTB, O::MCRXR, O::DST, O::DSTST, O::DSS,
                 O::DCBT, O::DCBTST, O::DCBF, O::DCBST, O::ICBI, O::B, O::LWARX, O::LDARX, O::STWCX_, O::STDCX_, O::LVLX, O::LVLXL, O::LVRX, O::LVRXL,
                 O::STVLX, O::STVLXL, O::STVRX, O::STVRXL, O::LDBRX, O::STDBRX, O::POPCNTB }))
        return -1;
    if (in(op, { O::LWZ, O::LWZU, O::LBZ, O::LBZU, O::STW, O::STWU, O::STB, O::STBU, O::LHZ, O::LHZU, O::LHA, O::LHAU, O::STH, O::STHU, O::LMW, O::STMW,
                 O::LD, O::LDU, O::LWA, O::STD, O::STDU }))
        return want_int ? K_MEMD : -1;
    if (in(op, { O::LWZX, O::LWZUX, O::LBZX, O::LBZUX, O::LHZX, O::LHZUX, O::LHAX, O::LHAUX, O::LWAX, O::LWAUX, O::LDX, O::LDUX, O::STWX, O::STWUX, O::STBX,
                 O::STBUX, O::STHX, O::STHUX, O::STDX, O::STDUX, O::LWBRX, O::LHBRX, O::STWBRX, O::STHBRX, O::DCBZ, O::LSWX, O::STSWX }))
        return want_int ? K_MEMX : -1;
    if (in(op, { O::LSWI, O::STSWI }))
        return want_int ? K_STRING : -1;
    if (in(op, { O::LFS, O::LFSU, O::LFD, O::LFDU, O::STFS, O::STFSU, O::STFD, O::STFDU }))
        return want_fp ? K_FPMEMD : -1;
    if (in(op, { O::LFSX, O::LFSUX, O::LFDX, O::LFDUX, O::STFSX, O::STFSUX, O::STFDX, O::STFDUX, O::STFIWX }))
        return want_fp ? K_FPMEMX : -1;
    if (in(op, { O::LVX, O::LVXL, O::STVX, O::STVXL, O::LVEBX, O::LVEHX, O::LVEWX, O::STVEBX, O::STVEHX, O::STVEWX, O::LVSL, O::LVSR }))
        return want_vec ? K_VMEM : -1;
    if (op == O::BC) return want_int ? K_BC : -1;
    if (op == O::BCLR) return want_int ? K_BCLR : -1;
    if (op == O::BCCTR) return want_int ? K_BCCTR : -1;
    if (op >= O::FDIVS && op <= O::FCFID)
        return want_fp ? K_FP : -1;
    if (op >= O::VMHADDSHS && op <= O::VSUMSWS)
        return want_vec ? K_VEC : -1;
    return want_int ? K_ALU : -1;
}

int main(int argc, char** argv)
{
    if (argc < 4)
    {
        std::fprintf(stderr, "usage: ppu-difftest-gen <outdir> <words per op> <seed> [int|fp|vec|all]\n");
        return 2;
    }
    std::string dir = argv[1];
    unsigned per_op = unsigned(std::atoi(argv[2]));
    std::mt19937 rng(unsigned(std::atoi(argv[3])));
    std::string fam = argc > 4 ? argv[4] : "int";
    bool want_int = fam == "int" || fam == "all", want_fp = fam == "fp" || fam == "all", want_vec = fam == "vec" || fam == "all";
    auto rnd = [&]() { return uint32_t(rng()); };
    auto rndfn = [](void* r) { return uint32_t((*static_cast<std::mt19937*>(r))()); };

    struct Prog { std::vector<uint32_t> w; int kind; };
    std::vector<Prog> progs;
    auto X = [](unsigned op, unsigned d, unsigned a, unsigned b, unsigned xo, unsigned rc = 0) { return (op << 26) | (d << 21) | (a << 16) | (b << 11) | (xo << 1) | rc; };
    auto D = [](unsigned op, unsigned d, unsigned a, int imm) { return (op << 26) | (d << 21) | (a << 16) | (uint32_t(imm) & 0xFFFF); };

    for (size_t i = 0; i < size_t(Op::COUNT); i++)
    {
        Op op = Op(i);
        int kind = classify(op, want_int, want_fp, want_vec);
        if (kind < 0) continue;
        for (unsigned n = 0; n < per_op; n++)
        {
            uint32_t w = ppu::encode_random(op, rndfn, &rng);
            ppu::Insn in;
            if (!ppu::decode(w, 0x1000, in) || in.op != op) continue;
            unsigned a = in.a, b = in.b, d = in.d;
            switch (kind)
            {
            case K_MEMD:
            case K_FPMEMD:
            {
                bool load_update = ::in(op, { Op::LWZU, Op::LBZU, Op::LHZU, Op::LHAU, Op::LDU, Op::LFSU, Op::LFDU });
                bool store_update = ::in(op, { Op::STWU, Op::STBU, Op::STHU, Op::STDU, Op::STFSU, Op::STFDU });
                if ((load_update || store_update) && a == 0) continue;
                if (a == 0) continue; // the harness points RA into the memory window
                if (load_update && a == d && kind == K_MEMD) continue;
                if (op == Op::LMW && a >= d) continue;
                int disp = int(rnd() % 0x180) - 0x100;
                if (op == Op::LD || op == Op::LDU || op == Op::LWA || op == Op::STD || op == Op::STDU) disp &= ~3;
                if (op == Op::LMW || op == Op::STMW) disp &= ~3;
                w = (w & ~0xFFFFu) | (uint32_t(disp) & 0xFFFF);
                if (op == Op::LD || op == Op::LDU || op == Op::LWA || op == Op::STD || op == Op::STDU) w = (w & ~3u) | (uint32_t(ppu::info(op).value) & 3);
                break;
            }
            case K_MEMX:
            case K_FPMEMX:
            case K_VMEM:
            {
                bool load_update = ::in(op, { Op::LWZUX, Op::LBZUX, Op::LHZUX, Op::LHAUX, Op::LWAUX, Op::LDUX, Op::LFSUX, Op::LFDUX });
                bool store_update = ::in(op, { Op::STWUX, Op::STBUX, Op::STHUX, Op::STDUX, Op::STFSUX, Op::STFDUX });
                if (a == b && a != 0) continue;
                if ((load_update || store_update) && a == 0) continue;
                if (load_update && a == d && kind == K_MEMX) continue;
                if (op == Op::LSWX || op == Op::STSWX)
                {
                    if (op == Op::LSWX) { bool clash = false; for (unsigned k = 0; k < 10; k++) { unsigned r = (d + k) & 31; if (r == a || r == b) clash = true; } if (clash) continue; }
                    if (a == 0 && b == 0) continue;
                }
                break;
            }
            case K_STRING:
            {
                if (a == 0) continue;
                unsigned nb = (w >> 11) & 31, cnt = nb ? nb : 32, regs = (cnt + 3) / 4;
                if (op == Op::LSWI) { bool clash = false; for (unsigned k = 0; k < regs; k++) if (((d + k) & 31) == a) clash = true; if (clash) continue; }
                break;
            }
            case K_ALU:
            {
                if ((op == Op::MFSPR || op == Op::MTSPR) && (((w >> 16) & 31) | (((w >> 11) & 31) << 5)) == 256) continue;
                break;
            }
            case K_BCCTR:
                if (!(in.d & 4)) w |= 4u << 21; // BO[2] must be 1: bcctr cannot decrement CTR
                w &= ~1u; // no link
                break;
            case K_BCLR:
                w &= ~1u;
                break;
            case K_BC:
                w = (w & ~0xFFFFu) | 8u; // target .+8, no link, relative
                break;
            default:
                break;
            }
            Prog p;
            p.kind = kind;
            if (kind == K_BC || kind == K_BCLR || kind == K_BCCTR)
            {
                p.w = { w, D(14, 3, 3, 1) }; // addi r3,r3,1 : executed only when the branch is not taken
            }
            else
                p.w = { w };
            progs.push_back(p);
        }
    }
    if (want_int)
    {
        // reservations: r4 = address, r8 = another address; r6/r7 data
        for (unsigned n = 0; n < per_op; n++)
        {
            progs.push_back({ { X(31, 5, 0, 4, 20), X(31, 5, 5, 6, 266), X(31, 5, 0, 4, 150, 1) }, K_RESERVE });                     // lwarx; add; stwcx.
            progs.push_back({ { X(31, 5, 0, 4, 20), D(36, 7, 4, 0), X(31, 6, 0, 4, 150, 1) }, K_RESERVE });                         // lwarx; stw; stwcx.
            progs.push_back({ { X(31, 6, 0, 4, 150, 1) }, K_RESERVE });                                                            // stwcx. without reservation
            progs.push_back({ { X(31, 5, 0, 4, 84), X(31, 5, 5, 6, 266), X(31, 5, 0, 4, 214, 1) }, K_RESERVE });                     // ldarx; add; stdcx.
            progs.push_back({ { X(31, 5, 0, 4, 20), X(31, 9, 0, 8, 20), X(31, 6, 0, 4, 150, 1) }, K_RESERVE });                      // lwarx a; lwarx b; stwcx. a
            progs.push_back({ { X(31, 5, 0, 4, 20), X(31, 6, 0, 4, 150, 1), X(31, 6, 0, 4, 150, 1) }, K_RESERVE });                  // reservation consumed
            progs.push_back({ { X(31, 5, 0, 4, 20), X(31, 6, 0, 8, 150, 1) }, K_RESERVE });                                         // stwcx. to another address
        }
    }
    // programs.txt and gen.cpp
    std::string txt, code, table = "const DtProg kProgs[] = {\n";
    ppu::FunctionSpec spec;
    spec.base = 0x1000;
    spec.poll = false;
    spec.comments = false;
    size_t emitted = 0;
    for (size_t i = 0; i < progs.size(); i++)
    {
        spec.name = "p" + std::to_string(i);
        spec.words = progs[i].w;
        spec.words.push_back(0x4E800020);
        ppu::FunctionStats st;
        std::string body;
        ppu::emit_function(spec, body, &st);
        if (st.unimplemented)
        {
            std::fprintf(stderr, "ppu-difftest-gen: program %zu is not translated: %s\n", i, st.notes.empty() ? "?" : st.notes[0].c_str());
            return 1;
        }
        code += body + "\n";
        std::string text;
        for (size_t k = 0; k < progs[i].w.size(); k++)
        {
            ppu::Insn in;
            ppu::decode(progs[i].w[k], 0x1000 + 4 * uint32_t(k), in);
            text += (text.empty() ? "" : " ; ") + ppu::format(in);
        }
        char hdr[64];
        std::snprintf(hdr, sizeof hdr, "%zu|%d|", i, progs[i].kind);
        txt += hdr + text + "|";
        for (size_t k = 0; k < progs[i].w.size(); k++)
        {
            char b[16];
            std::snprintf(b, sizeof b, "%s%08x", k ? "," : "", progs[i].w[k]);
            txt += b;
        }
        txt += "\n";
        table += "    { p" + std::to_string(i) + ", \"" + text + "\" },\n";
        emitted++;
    }
    table += "};\nconst size_t kProgCount = " + std::to_string(emitted) + ";\n";
    std::string full = "// generated by ppu-difftest-gen\n#include <algorithm>\n#include <ps3rt/abi.hpp>\n#include \"difftest_runner.hpp\"\n\n" + code + table;
    std::ofstream(dir + "/gen.cpp") << full;
    std::ofstream(dir + "/programs.txt") << txt;
    std::printf("%zu programs\n", emitted);
    return 0;
}
