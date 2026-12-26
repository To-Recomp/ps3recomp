// SPU instruction semantics: hand-computed vectors (expected values derived from the ISA by hand, not by running the code), edge values,
// algebraic property tests, branch/load/store programs, lane order. Every encoder of spu_asm.hpp is also checked against the decoder.
#include <cmath>
#include <initializer_list>
#include <utility>

#include "spu_asm.hpp"

using namespace st;
namespace s = sa;

namespace {

// Registers used by the vector tests: ra = r10, rb = r11, rc = r12, rt = r20.
constexpr u32 RA = 10, RB = 11, RC = 12, RT = 20;

struct Regs {
  Quad a = Quad::zero(), b = Quad::zero(), c = Quad::zero(), t = Quad::zero();
};

TestMem g_mem;

Quad ex(u32 word, const Regs& in, u32 rt = RT) {
  Spu cpu(&g_mem);
  cpu.r[RA] = in.a;
  cpu.r[RB] = in.b;
  cpu.r[RC] = in.c;
  cpu.r[RT] = in.t;
  load_program(cpu, {word, s::stop(0)});
  const StopReason r = cpu.run(10);
  if (r != StopReason::Stop) { std::fprintf(stderr, "instruction 0x%08x (%s) did not run to the stop (%d)\n", word, disassemble(word, 0).c_str(), static_cast<int>(r)); g_failures++; }
  return cpu.r[rt];
}

Quad rr_(u32 (*f)(u32, u32, u32), Quad a, Quad b, Quad t = Quad::zero()) { Regs r; r.a = a; r.b = b; r.t = t; return ex(f(RT, RA, RB), r); }
Quad r2_(u32 (*f)(u32, u32), Quad a, Quad t = Quad::zero()) { Regs r; r.a = a; r.t = t; return ex(f(RT, RA), r); }
Quad i7_(u32 (*f)(u32, u32, s32), Quad a, s32 imm) { Regs r; r.a = a; return ex(f(RT, RA, imm), r); }

const Quad kSeq = Q(0x00010203, 0x04050607, 0x08090A0B, 0x0C0D0E0F);

void test_encoders_match_decoder() {
  // every encoder helper must decode to the mnemonic it is named after
  struct E { u32 w; const char* n; };
  const E list[] = {
      {s::a(1, 2, 3), "a"}, {s::ah(1, 2, 3), "ah"}, {s::sf(1, 2, 3), "sf"}, {s::sfh(1, 2, 3), "sfh"}, {s::addx(1, 2, 3), "addx"}, {s::sfx(1, 2, 3), "sfx"},
      {s::cg(1, 2, 3), "cg"}, {s::cgx(1, 2, 3), "cgx"}, {s::bg(1, 2, 3), "bg"}, {s::bgx(1, 2, 3), "bgx"}, {s::mpy(1, 2, 3), "mpy"},
      {s::mpyu(1, 2, 3), "mpyu"}, {s::mpyh(1, 2, 3), "mpyh"}, {s::mpys(1, 2, 3), "mpys"}, {s::mpyhh(1, 2, 3), "mpyhh"}, {s::mpyhhu(1, 2, 3), "mpyhhu"},
      {s::mpyhha(1, 2, 3), "mpyhha"}, {s::mpyhhau(1, 2, 3), "mpyhhau"}, {s::and_(1, 2, 3), "and_"}, {s::or_(1, 2, 3), "or_"}, {s::xor_(1, 2, 3), "xor_"},
      {s::nand(1, 2, 3), "nand"}, {s::nor(1, 2, 3), "nor"}, {s::eqv(1, 2, 3), "eqv"}, {s::andc(1, 2, 3), "andc"}, {s::orc(1, 2, 3), "orc"},
      {s::ceq(1, 2, 3), "ceq"}, {s::ceqh(1, 2, 3), "ceqh"}, {s::ceqb(1, 2, 3), "ceqb"}, {s::cgt(1, 2, 3), "cgt"}, {s::cgth(1, 2, 3), "cgth"},
      {s::cgtb(1, 2, 3), "cgtb"}, {s::clgt(1, 2, 3), "clgt"}, {s::clgth(1, 2, 3), "clgth"}, {s::clgtb(1, 2, 3), "clgtb"}, {s::shl(1, 2, 3), "shl"},
      {s::shlh(1, 2, 3), "shlh"}, {s::rot(1, 2, 3), "rot"}, {s::roth(1, 2, 3), "roth"}, {s::rotm(1, 2, 3), "rotm"}, {s::rothm(1, 2, 3), "rothm"},
      {s::rotma(1, 2, 3), "rotma"}, {s::rotmah(1, 2, 3), "rotmah"}, {s::shlqbi(1, 2, 3), "shlqbi"}, {s::shlqby(1, 2, 3), "shlqby"},
      {s::shlqbybi(1, 2, 3), "shlqbybi"}, {s::rotqbi(1, 2, 3), "rotqbi"}, {s::rotqby(1, 2, 3), "rotqby"}, {s::rotqbybi(1, 2, 3), "rotqbybi"},
      {s::rotqmbi(1, 2, 3), "rotqmbi"}, {s::rotqmby(1, 2, 3), "rotqmby"}, {s::rotqmbybi(1, 2, 3), "rotqmbybi"}, {s::avgb(1, 2, 3), "avgb"},
      {s::absdb(1, 2, 3), "absdb"}, {s::sumb(1, 2, 3), "sumb"}, {s::fa(1, 2, 3), "fa"}, {s::fs(1, 2, 3), "fs"}, {s::fm(1, 2, 3), "fm"},
      {s::fceq(1, 2, 3), "fceq"}, {s::fcmeq(1, 2, 3), "fcmeq"}, {s::fcgt(1, 2, 3), "fcgt"}, {s::fcmgt(1, 2, 3), "fcmgt"}, {s::fi(1, 2, 3), "fi"},
      {s::dfa(1, 2, 3), "dfa"}, {s::dfs(1, 2, 3), "dfs"}, {s::dfm(1, 2, 3), "dfm"}, {s::dfma(1, 2, 3), "dfma"}, {s::dfms(1, 2, 3), "dfms"},
      {s::dfnms(1, 2, 3), "dfnms"}, {s::dfnma(1, 2, 3), "dfnma"}, {s::dfceq(1, 2, 3), "dfceq"}, {s::dfcmeq(1, 2, 3), "dfcmeq"},
      {s::dfcgt(1, 2, 3), "dfcgt"}, {s::dfcmgt(1, 2, 3), "dfcmgt"}, {s::lqx(1, 2, 3), "lqx"}, {s::stqx(1, 2, 3), "stqx"}, {s::cbx(1, 2, 3), "cbx"},
      {s::chx(1, 2, 3), "chx"}, {s::cwx(1, 2, 3), "cwx"}, {s::cdx(1, 2, 3), "cdx"}, {s::clz(1, 2), "clz"}, {s::cntb(1, 2), "cntb"}, {s::xsbh(1, 2), "xsbh"},
      {s::xshw(1, 2), "xshw"}, {s::xswd(1, 2), "xswd"}, {s::gb(1, 2), "gb"}, {s::gbh(1, 2), "gbh"}, {s::gbb(1, 2), "gbb"}, {s::fsm(1, 2), "fsm"},
      {s::fsmh(1, 2), "fsmh"}, {s::fsmb(1, 2), "fsmb"}, {s::frest(1, 2), "frest"}, {s::frsqest(1, 2), "frsqest"}, {s::orx(1, 2), "orx"},
      {s::fesd(1, 2), "fesd"}, {s::frds(1, 2), "frds"}, {s::stop(5), "stop"}, {s::nop(), "nop"}, {s::lnop(), "lnop"}, {s::sync(), "sync"},
      {s::rdch(1, 2), "rdch"}, {s::wrch(2, 1), "wrch"}, {s::rchcnt(1, 2), "rchcnt"}, {s::bi(1), "bi"}, {s::bisl(1, 2), "bisl"}, {s::biz(1, 2), "biz"},
      {s::binz(1, 2), "binz"}, {s::bihz(1, 2), "bihz"}, {s::bihnz(1, 2), "bihnz"}, {s::heq(1, 2), "heq"}, {s::hgt(1, 2), "hgt"}, {s::hlgt(1, 2), "hlgt"},
      {s::fscrrd(1), "fscrrd"}, {s::fscrwr(1), "fscrwr"}, {s::shli(1, 2, 3), "shli"}, {s::shlhi(1, 2, 3), "shlhi"}, {s::roti(1, 2, 3), "roti"},
      {s::rothi(1, 2, 3), "rothi"}, {s::rotmi(1, 2, 3), "rotmi"}, {s::rothmi(1, 2, 3), "rothmi"}, {s::rotmai(1, 2, 3), "rotmai"},
      {s::rotmahi(1, 2, 3), "rotmahi"}, {s::shlqbii(1, 2, 3), "shlqbii"}, {s::shlqbyi(1, 2, 3), "shlqbyi"}, {s::rotqbii(1, 2, 3), "rotqbii"},
      {s::rotqbyi(1, 2, 3), "rotqbyi"}, {s::rotqmbii(1, 2, 3), "rotqmbii"}, {s::rotqmbyi(1, 2, 3), "rotqmbyi"}, {s::cbd(1, 2, 3), "cbd"},
      {s::chd(1, 2, 3), "chd"}, {s::cwd(1, 2, 3), "cwd"}, {s::cdd(1, 2, 3), "cdd"}, {s::ai(1, 2, 3), "ai"}, {s::ahi(1, 2, 3), "ahi"},
      {s::sfi(1, 2, 3), "sfi"}, {s::sfhi(1, 2, 3), "sfhi"}, {s::andi(1, 2, 3), "andi"}, {s::andhi(1, 2, 3), "andhi"}, {s::andbi(1, 2, 3), "andbi"},
      {s::ori(1, 2, 3), "ori"}, {s::orhi(1, 2, 3), "orhi"}, {s::orbi(1, 2, 3), "orbi"}, {s::xori(1, 2, 3), "xori"}, {s::xorhi(1, 2, 3), "xorhi"},
      {s::xorbi(1, 2, 3), "xorbi"}, {s::ceqi(1, 2, 3), "ceqi"}, {s::ceqhi(1, 2, 3), "ceqhi"}, {s::ceqbi(1, 2, 3), "ceqbi"}, {s::cgti(1, 2, 3), "cgti"},
      {s::cgthi(1, 2, 3), "cgthi"}, {s::cgtbi(1, 2, 3), "cgtbi"}, {s::clgti(1, 2, 3), "clgti"}, {s::clgthi(1, 2, 3), "clgthi"},
      {s::clgtbi(1, 2, 3), "clgtbi"}, {s::mpyi(1, 2, 3), "mpyi"}, {s::mpyui(1, 2, 3), "mpyui"}, {s::lqd(1, 2, 3), "lqd"}, {s::stqd(1, 2, 3), "stqd"},
      {s::heqi(2, 3), "heqi"}, {s::hgti(2, 3), "hgti"}, {s::hlgti(2, 3), "hlgti"}, {s::cflts(1, 2, 3), "cflts"}, {s::cfltu(1, 2, 3), "cfltu"},
      {s::csflt(1, 2, 3), "csflt"}, {s::cuflt(1, 2, 3), "cuflt"}, {s::il(1, 3), "il"}, {s::ilh(1, 3), "ilh"}, {s::ilhu(1, 3), "ilhu"},
      {s::iohl(1, 3), "iohl"}, {s::fsmbi(1, 3), "fsmbi"}, {s::ila(1, 3), "ila"}, {s::br(3), "br"}, {s::bra(3), "bra"}, {s::brsl(1, 3), "brsl"},
      {s::brasl(1, 3), "brasl"}, {s::brz(1, 3), "brz"}, {s::brnz(1, 3), "brnz"}, {s::brhz(1, 3), "brhz"}, {s::brhnz(1, 3), "brhnz"},
      {s::lqa(1, 0x30), "lqa"}, {s::stqa(1, 0x30), "stqa"}, {s::lqr(1, 3), "lqr"}, {s::stqr(1, 3), "stqr"}, {s::selb(1, 2, 3, 4), "selb"},
      {s::shufb(1, 2, 3, 4), "shufb"}, {s::mpya(1, 2, 3, 4), "mpya"}, {s::fnms(1, 2, 3, 4), "fnms"}, {s::fma(1, 2, 3, 4), "fma"}, {s::fms(1, 2, 3, 4), "fms"}};
  for (const E& e : list) {
    std::string want = e.n;
    if (!want.empty() && want.back() == '_') want.pop_back();
    std::string got = mnemonic(e.w);
    if (!got.empty() && got.back() == '_') got.pop_back();
    if (got != want) { std::fprintf(stderr, "encoder %s decodes as '%s' (word %08x)\n", e.n, got.c_str(), e.w); g_failures++; }
    g_checks++;
  }
  // fields: rt/ra/rb/imm survive an encode/decode round trip in the text form
  CHECK(disassemble(s::a(3, 4, 5), 0) == "a $3, $4, $5");
  CHECK(disassemble(s::ai(3, 4, -3), 0) == "ai $3, $4, -3");
  CHECK(disassemble(s::selb(7, 8, 9, 10), 0) == "selb $7, $8, $9, $10");
  CHECK(disassemble(s::lqd(7, 1, 2), 0) == "lqd $7, 32($1)");
  CHECK(disassemble(s::br(-2), 0x100) == "br 0x000f8");
  CHECK(disassemble(0x00800000, 0) == ".word 0x00800000");  // 11 bit opcode 0x004 is not an instruction
  // hand assembled words taken from the ISA examples: nop = 0x40200000, lnop = 0x00200000, stop 0 = 0, bi $0 = 0x35000000
  CHECK_EQ(s::nop(), 0x40200000u);
  CHECK_EQ(s::lnop(), 0x00200000u);
  CHECK_EQ(s::bi(0), 0x35000000u);
  CHECK_EQ(s::il(3, 1), 0x40800083u);  // il $3, 1
  CHECK_EQ(s::ai(1, 1, -80), 0x1CEC0081u);  // ai $1,$1,-80: the prologue of the shipped SPU images
  CHECK_EQ(s::stqd(0, 1, 1), 0x24004080u);  // stqd $0, 16($1)
}

void test_arith() {
  CHECK_Q(rr_(s::a, Q(1, 0xFFFFFFFF, 0x7FFFFFFF, 0), Q(2, 1, 1, 0)), Q(3, 0, 0x80000000, 0));
  CHECK_Q(rr_(s::ah, Q(0x0001FFFF, 0x7FFF8000, 0, 0xFFFFFFFF), Q(0x00020001, 0x00010001, 0, 0x00010001)), Q(0x00030000, 0x80008001, 0, 0));
  CHECK_Q(i7_(s::ai, Q(5, 0xFFFFFFFF, 0, 0x80000000), -3), Q(2, 0xFFFFFFFC, 0xFFFFFFFD, 0x7FFFFFFD));
  CHECK_Q(i7_(s::ai, Q(0x7FFFFFFF, 0, 0, 0), 511), Q(0x800001FE, 511, 511, 511));
  CHECK_Q(i7_(s::ai, Q(0, 0, 0, 0), -512), Q(0xFFFFFE00, 0xFFFFFE00, 0xFFFFFE00, 0xFFFFFE00));
  CHECK_Q(i7_(s::ahi, Q(0x00010002, 0xFFFF0000, 0, 0), -1), Q(0x00000001, 0xFFFEFFFF, 0xFFFFFFFF, 0xFFFFFFFF));
  CHECK_Q(rr_(s::sf, Q(1, 5, 0, 0xFFFFFFFF), Q(3, 2, 0, 0)), Q(2, 0xFFFFFFFD, 0, 1));
  CHECK_Q(i7_(s::sfi, Q(1, 0x10, 0xFFFFFFFF, 0), 0x20), Q(0x1F, 0x10, 0x21, 0x20));
  CHECK_Q(i7_(s::sfi, Q(1, 0, 0, 0), -1), Q(0xFFFFFFFE, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF));
  CHECK_Q(rr_(s::sfh, Q(0x00010002, 0, 0, 0), Q(0x00030001, 0, 0, 0)), Q(0x0002FFFF, 0, 0, 0));
  CHECK_Q(i7_(s::sfhi, Q(0x00010006, 0, 0, 0), 5), Q(0x0004FFFF, 5 << 16 | 5, 5 << 16 | 5, 5 << 16 | 5));
  CHECK_Q(rr_(s::addx, Q(1, 0xFFFFFFFF, 5, 5), Q(1, 0, 5, 5), Q(1, 1, 0, 2)), Q(3, 0, 10, 10));
  CHECK_Q(rr_(s::sfx, Q(1, 1, 5, 0), Q(3, 3, 5, 0), Q(1, 0, 1, 0)), Q(2, 1, 0, 0xFFFFFFFF));
  CHECK_Q(rr_(s::cg, Q(0xFFFFFFFF, 1, 0x80000000, 0), Q(1, 1, 0x80000000, 0)), Q(1, 0, 1, 0));
  CHECK_Q(rr_(s::cgx, Q(0xFFFFFFFF, 0xFFFFFFFF, 0, 0x80000000), Q(0, 0, 0xFFFFFFFF, 0x7FFFFFFF), Q(1, 0, 1, 1)), Q(1, 0, 1, 1));
  CHECK_Q(rr_(s::bg, Q(1, 2, 0, 5), Q(2, 1, 0, 4)), Q(1, 0, 1, 0));
  CHECK_Q(rr_(s::bgx, Q(1, 1, 2, 0), Q(1, 1, 1, 0), Q(1, 0, 1, 0)), Q(1, 0, 0, 0));
}

void test_multiply() {
  CHECK_Q(rr_(s::mpy, Q(0xFFFF0003, 0x00007FFF, 0x8000FFFF, 0), Q(0x0000FFFE, 0x00007FFF, 0x00008000, 5)), Q(0xFFFFFFFA, 0x3FFF0001, 0x00008000, 0));
  CHECK_Q(rr_(s::mpyu, Q(0xFFFFFFFF, 3, 0, 0x10000), Q(0x0000FFFF, 0xFFFF0004, 0, 5)), Q(0xFFFE0001, 12, 0, 0));
  CHECK_Q(rr_(s::mpyh, Q(0x00030005, 0xFFFF0000, 0x80000000, 1), Q(7, 2, 2, 0x00010000)), Q(0x00150000, 0xFFFE0000, 0, 0));
  CHECK_Q(rr_(s::mpys, Q(0x7FFF, 0xFFFE, 0x8000, 0x100), Q(0x7FFF, 3, 0x8000, 0x100)), Q(0x3FFF, 0xFFFFFFFF, 0x4000, 1));
  CHECK_Q(rr_(s::mpyhh, Q(0x00020000, 0xFFFF0000, 0x80000000, 0x7FFF0000), Q(0xFFFD0000, 0x00050000, 0x80000000, 0x7FFF0000)),
          Q(0xFFFFFFFA, 0xFFFFFFFB, 0x40000000, 0x3FFF0001));
  CHECK_Q(rr_(s::mpyhhu, Q(0xFFFF0000, 0x00020000, 0, 0x00010000), Q(0xFFFF0000, 0x00030000, 5, 0xFFFF0000)), Q(0xFFFE0001, 6, 0, 0xFFFF));
  CHECK_Q(rr_(s::mpyhha, Q(0x00020000, 0x00020000, 0xFFFF0000, 0), Q(0x00030000, 0x00030000, 0x00010000, 0), Q(10, 0xFFFFFFFF, 0, 1)), Q(16, 5, 0xFFFFFFFF, 1));
  CHECK_Q(rr_(s::mpyhhau, Q(0xFFFF0000, 0x00010000, 0x00010000, 0), Q(0xFFFF0000, 0x00010000, 0x00010000, 0), Q(10, 0, 0xFFFFFFFF, 0)),
          Q(0xFFFE000B, 1, 0, 0));
  {
    Regs r;
    r.a = Q(3, 0xFFFF, 0x7FFF, 0);
    r.b = Q(0xFFFE, 0xFFFF, 0x7FFF, 0);
    r.c = Q(100, 1, 0xFFFFFFFF, 7);
    CHECK_Q(ex(s::mpya(RT, RA, RB, RC), r), Q(94, 2, 0x3FFF0000, 7));
  }
  CHECK_Q(i7_(s::mpyi, Q(0xFFFD, 5, 0x8000, 0xFFFF0003), 5), Q(0xFFFFFFF1, 25, 0xFFFD8000, 15));
  CHECK_Q(i7_(s::mpyi, Q(0xFFFD, 0, 0, 0), -2), Q(6, 0, 0, 0));
  CHECK_Q(i7_(s::mpyui, Q(0xFFFF, 5, 0x12340000, 3), 3), Q(0x2FFFD, 15, 0, 9));
  CHECK_Q(i7_(s::mpyui, Q(0xFFFF, 0, 0, 3), -1), Q(0xFFFE0001, 0, 0, 0x2FFFD));
}

void test_logic() {
  const Quad a = Q(0xF0F0F0F0, 0xFFFF0000, 0x12345678, 0), b = Q(0xFF00FF00, 0x0F0F0F0F, 0xFFFFFFFF, 0xFFFFFFFF);
  CHECK_Q(rr_(s::and_, a, b), Q(0xF000F000, 0x0F0F0000, 0x12345678, 0));
  CHECK_Q(rr_(s::or_, a, b), Q(0xFFF0FFF0, 0xFFFF0F0F, 0xFFFFFFFF, 0xFFFFFFFF));
  CHECK_Q(rr_(s::xor_, a, b), Q(0x0FF00FF0, 0xF0F00F0F, 0xEDCBA987, 0xFFFFFFFF));
  CHECK_Q(rr_(s::nand, a, b), Q(0x0FFF0FFF, 0xF0F0FFFF, 0xEDCBA987, 0xFFFFFFFF));
  CHECK_Q(rr_(s::nor, a, b), Q(0x000F000F, 0x0000F0F0, 0, 0));
  CHECK_Q(rr_(s::eqv, a, b), Q(0xF00FF00F, 0x0F0FF0F0, 0x12345678, 0));
  CHECK_Q(rr_(s::andc, a, b), Q(0x00F000F0, 0xF0F00000, 0, 0));
  CHECK_Q(rr_(s::orc, a, b), Q(0xF0FFF0FF, 0xFFFFF0F0, 0x12345678, 0));
  CHECK_Q(i7_(s::andi, Q(0xFFFFFFFF, 0x12345678, 0, 0xF), 0xF0), Q(0xF0, 0x70, 0, 0));
  CHECK_Q(i7_(s::andi, Q(0xDEADBEEF, 0, 0, 0), -1), Q(0xDEADBEEF, 0, 0, 0));
  CHECK_Q(i7_(s::ori, Q(0, 0x100, 0, 0), -1), Q(0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF));
  CHECK_Q(i7_(s::ori, Q(0, 0x100, 0, 0), 0x100), Q(0x100, 0x100, 0x100, 0x100));
  CHECK_Q(i7_(s::xori, Q(0xFFFF0000, 5, 0, 0), -1), Q(0x0000FFFF, 0xFFFFFFFA, 0xFFFFFFFF, 0xFFFFFFFF));
  CHECK_Q(i7_(s::andhi, Q(0xFFFF1234, 0, 0, 0), 0x1FF), Q(0x01FF0034, 0, 0, 0));
  CHECK_Q(i7_(s::orhi, Q(0x00010000, 0, 0, 0), -1), Q(0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF));
  CHECK_Q(i7_(s::xorhi, Q(0xFFFF0000, 0, 0, 0), 0xFF), Q(0xFF0000FF, 0x00FF00FF, 0x00FF00FF, 0x00FF00FF));
  CHECK_Q(i7_(s::andbi, Q(0xFF8A1234, 0, 0, 0), 0x0F), Q(0x0F0A0204, 0, 0, 0));
  CHECK_Q(i7_(s::orbi, Q(0x00010203, 0, 0, 0), 0x80), Q(0x80818283, 0x80808080, 0x80808080, 0x80808080));
  CHECK_Q(i7_(s::xorbi, Q(0x00FF0F80, 0, 0, 0), -1), Q(0xFF00F07F, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF));
  Regs r;
  r.a = Q(0x11111111, 0x11111111, 0x11111111, 0x11111111);
  r.b = Q(0x22222222, 0x22222222, 0x22222222, 0x22222222);
  r.c = Q(0xFF00FF00, 0xF0F0F0F0, 0, 0xFFFFFFFF);
  CHECK_Q(ex(s::selb(RT, RA, RB, RC), r), Q(0x22112211, 0x21212121, 0x11111111, 0x22222222));
}

void test_compare() {
  CHECK_Q(rr_(s::ceq, Q(1, 2, 0xFFFFFFFF, 0), Q(1, 3, 0xFFFFFFFF, 1)), Q(~0u, 0, ~0u, 0));
  CHECK_Q(rr_(s::ceqh, Q(0x00010002, 0xFFFF0000, 0, 0), Q(0x00010003, 0xFFFF0001, 0, 0)), Q(0xFFFF0000, 0xFFFF0000, ~0u, ~0u));
  CHECK_Q(rr_(s::ceqb, Q(0x01020304, 0xFF000000, 0, 0), Q(0x01FF0304, 0xFF0000FF, 0, 0)), Q(0xFF00FFFF, 0xFFFFFF00, ~0u, ~0u));
  CHECK_Q(i7_(s::ceqi, Q(0xFFFFFFFF, 0, 1, 0x7FFFFFFF), -1), Q(~0u, 0, 0, 0));
  CHECK_Q(i7_(s::ceqi, Q(5, 6, 0, 0), 5), Q(~0u, 0, 0, 0));
  CHECK_Q(i7_(s::ceqhi, Q(0xFFFF0000, 0x0000FFFF, 0, 0), -1), Q(0xFFFF0000, 0x0000FFFF, 0, 0));
  CHECK_Q(i7_(s::ceqbi, Q(0x80008000, 0, 0, 0), 0x80), Q(0xFF00FF00, 0, 0, 0));
  CHECK_Q(i7_(s::ceqbi, Q(0x80008000, 0, 0, 0), -128), Q(0xFF00FF00, 0, 0, 0));
  CHECK_Q(rr_(s::cgt, Q(0x80000000, 1, 0xFFFFFFFF, 5), Q(1, 0xFFFFFFFF, 0xFFFFFFFE, 5)), Q(0, ~0u, ~0u, 0));
  CHECK_Q(rr_(s::cgth, Q(0x80007FFF, 0xFFFF0001, 0, 0), Q(0x00018000, 0x00010000, 0, 0)), Q(0x0000FFFF, 0x0000FFFF, 0, 0));
  CHECK_Q(rr_(s::cgtb, Q(0x80017F00, 0, 0, 0), Q(0x01FF807F, 0, 0, 0)), Q(0x00FFFF00, 0, 0, 0));
  CHECK_Q(rr_(s::clgt, Q(0x80000000, 1, 0xFFFFFFFF, 5), Q(1, 0xFFFFFFFF, 0xFFFFFFFE, 5)), Q(~0u, 0, ~0u, 0));
  CHECK_Q(rr_(s::clgth, Q(0x80007FFF, 0, 0, 0), Q(0x00018000, 0, 0, 0)), Q(0xFFFF0000, 0, 0, 0));
  CHECK_Q(rr_(s::clgtb, Q(0x80017F00, 0, 0, 0), Q(0x01FF807F, 0, 0, 0)), Q(0xFF000000, 0, 0, 0));
  CHECK_Q(i7_(s::cgti, Q(0, 0xFFFFFFFF, 0xFFFFFFFE, 0x7FFFFFFF), -1), Q(~0u, 0, 0, ~0u));
  CHECK_Q(i7_(s::cgthi, Q(0x0000FFFE, 0, 0, 0), -1), Q(0xFFFF0000, ~0u, ~0u, ~0u));
  CHECK_Q(i7_(s::cgtbi, Q(0x007F80FF, 0, 0, 0), -1), Q(0xFFFF0000, ~0u, ~0u, ~0u));
  CHECK_Q(i7_(s::clgti, Q(0, 1, 2, 0xFFFFFFFF), -1), Q(0, 0, 0, 0));
  CHECK_Q(i7_(s::clgti, Q(0, 1, 2, 0xFFFFFFFF), 1), Q(0, 0, ~0u, ~0u));
  CHECK_Q(i7_(s::clgthi, Q(0x00010002, 0xFFFFFFFF, 0, 0), 1), Q(0x0000FFFF, 0xFFFFFFFF, 0, 0));
  CHECK_Q(i7_(s::clgthi, Q(0x00010002, 0xFFFFFFFF, 0, 0), -1), Q(0, 0, 0, 0));
  CHECK_Q(i7_(s::clgtbi, Q(0x7F80FF00, 0, 0, 0), 0x7F), Q(0x00FFFF00, 0, 0, 0));
  CHECK_Q(i7_(s::clgtbi, Q(0x7F80FF00, 0, 0, 0), -1), Q(0, 0, 0, 0));
}

void test_constants() {
  Regs r;
  CHECK_Q(ex(s::il(RT, -1), r), Q(~0u, ~0u, ~0u, ~0u));
  CHECK_Q(ex(s::il(RT, 0x7FFF), r), Q(0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF));
  CHECK_Q(ex(s::il(RT, -32768), r), Q(0xFFFF8000, 0xFFFF8000, 0xFFFF8000, 0xFFFF8000));
  CHECK_Q(ex(s::ilh(RT, 0x1234), r), Q(0x12341234, 0x12341234, 0x12341234, 0x12341234));
  CHECK_Q(ex(s::ilhu(RT, 0x8001), r), Q(0x80010000, 0x80010000, 0x80010000, 0x80010000));
  CHECK_Q(ex(s::ila(RT, 0x3FFFF), r), Q(0x3FFFF, 0x3FFFF, 0x3FFFF, 0x3FFFF));
  r.t = Q(0x12340000, 0xFFFF0000, 0x00001111, 0);
  CHECK_Q(ex(s::iohl(RT, 0x5678), r), Q(0x12345678, 0xFFFF5678, 0x00005779, 0x5678));
  r.t = Quad::zero();
  CHECK_Q(ex(s::fsmbi(RT, 0x8001), r), Q(0xFF000000, 0, 0, 0xFF));
  CHECK_Q(ex(s::fsmbi(RT, 0xFFFF), r), Q(~0u, ~0u, ~0u, ~0u));
  CHECK_Q(ex(s::fsmbi(RT, 0x0F00), r), Q(0, ~0u, 0, 0));
  CHECK_Q(ex(s::fsmbi(RT, 0), r), Q(0, 0, 0, 0));
}

void test_shifts() {
  const Quad v = Q(0x80000001, 0x80000001, 0x80000001, 0x80000001);
  CHECK_Q(rr_(s::shl, v, Q(1, 31, 32, 63)), Q(2, 0x80000000, 0, 0));
  CHECK_Q(rr_(s::shl, v, Q(64, 0xFFFFFFC1, 0x3F, 0)), Q(0x80000001, 2, 0, 0x80000001));
  const Quad p = Q(0x12345678, 0x12345678, 0x12345678, 0x12345678);
  CHECK_Q(rr_(s::rot, p, Q(8, 32, 33, 0xFFFFFFE4)), Q(0x34567812, 0x12345678, 0x2468ACF0, 0x23456781));
  const Quad f0 = Q(0xF0000000, 0xF0000000, 0xF0000000, 0xF0000000);
  CHECK_Q(rr_(s::rotm, f0, Q(0xFFFFFFFC, 0, 0xFFFFFFE0, 0xFFFFFFDF)), Q(0x0F000000, 0xF0000000, 0, 0));
  CHECK_Q(rr_(s::rotm, f0, Q(0xFFFFFFFF, 0xFFFFFFC1, 0xFFFFFFE1, 0x1)), Q(0x78000000, 0, 0x1, 0));
  const Quad m = Q(0x80000000, 0x80000000, 0x80000000, 0x7FFFFFFF);
  CHECK_Q(rr_(s::rotma, m, Q(0xFFFFFFFF, 0xFFFFFFE1, 0xFFFFFFD8, 0xFFFFFFD8)), Q(0xC0000000, 0xFFFFFFFF, 0xFFFFFFFF, 0));
  CHECK_Q(i7_(s::shli, Q(0x0F00F00F, 0x0F00F00F, 0x0F00F00F, 0x0F00F00F), 4), Q(0xF00F00F0, 0xF00F00F0, 0xF00F00F0, 0xF00F00F0));
  CHECK_Q(i7_(s::shli, p, 32), Q(0, 0, 0, 0));
  CHECK_Q(i7_(s::shli, p, 63), Q(0, 0, 0, 0));
  CHECK_Q(i7_(s::shli, p, 64), p);  // count & 0x3f == 0
  CHECK_Q(i7_(s::roti, p, 36), Q(0x23456781, 0x23456781, 0x23456781, 0x23456781));
  CHECK_Q(i7_(s::roti, p, -4), Q(0x81234567, 0x81234567, 0x81234567, 0x81234567));
  CHECK_Q(i7_(s::rotmi, Q(0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000), -8), Q(0x00FF0000, 0x00FF0000, 0x00FF0000, 0x00FF0000));
  CHECK_Q(i7_(s::rotmi, p, -32), Q(0, 0, 0, 0));
  CHECK_Q(i7_(s::rotmi, p, 0), p);
  CHECK_Q(i7_(s::rotmi, p, -64), p);  // (0 - (-64)) & 0x3f == 0
  CHECK_Q(i7_(s::rotmai, m, -4), Q(0xF8000000, 0xF8000000, 0xF8000000, 0x07FFFFFF));
  CHECK_Q(i7_(s::rotmai, m, -31), Q(0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0));
  CHECK_Q(i7_(s::rotmai, m, -63), Q(0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0));
  const Quad h8 = Q(0x80018001, 0x80018001, 0x80018001, 0x80018001);
  CHECK_Q(rr_(s::shlh, h8, Q(0x00010010, 0x000F0011, 0, 0x001F0000)), Q(0x00020000, 0x80000000, 0x80018001, 0x00008001));
  const Quad ab = Q(0x1234ABCD, 0x1234ABCD, 0x1234ABCD, 0x1234ABCD);
  CHECK_Q(rr_(s::roth, ab, Q(0x00040008, 0x000C0010, 0, 0x0014001C)), Q(0x2341CDAB, 0x4123ABCD, 0x1234ABCD, 0x2341DABC));
  CHECK_Q(rr_(s::rothm, Q(0xF000000F, 0xF000000F, 0xF000000F, 0xF000000F), Q(0xFFFC0000, 0xFFF0FFFF, 0, 0)), Q(0x0F00000F, 0x00000007, 0xF000000F, 0xF000000F));
  CHECK_Q(rr_(s::rotmah, Q(0x8000F000, 0x8000F000, 0, 0), Q(0xFFFFFFF0, 0xFFFF0000, 0, 0)), Q(0xC000FFFF, 0xC000F000, 0, 0));
  CHECK_Q(i7_(s::shlhi, Q(0x0F0F0F0F, 0, 0, 0), 4), Q(0xF0F0F0F0, 0, 0, 0));
  CHECK_Q(i7_(s::shlhi, Q(0x0F0F0F0F, 0, 0, 0), 16), Q(0, 0, 0, 0));
  CHECK_Q(i7_(s::rothi, ab, 4), Q(0x2341BCDA, 0x2341BCDA, 0x2341BCDA, 0x2341BCDA));
  CHECK_Q(i7_(s::rothi, ab, 20), Q(0x2341BCDA, 0x2341BCDA, 0x2341BCDA, 0x2341BCDA));
  CHECK_Q(i7_(s::rothmi, Q(0xF000F000, 0, 0, 0), -4), Q(0x0F000F00, 0, 0, 0));
  CHECK_Q(i7_(s::rothmi, Q(0xF000F000, 0, 0, 0), -16), Q(0, 0, 0, 0));
  CHECK_Q(i7_(s::rotmahi, Q(0x8000F000, 0, 0, 0), -4), Q(0xF800FF00, 0, 0, 0));
  CHECK_Q(i7_(s::rotmahi, Q(0x8000F000, 0, 0, 0), -16), Q(0xFFFFFFFF, 0, 0, 0));
}

void test_quadword_shifts() {
  const Quad k = kSeq;
  CHECK_Q(i7_(s::shlqbyi, k, 4), Q(0x04050607, 0x08090A0B, 0x0C0D0E0F, 0));
  CHECK_Q(i7_(s::shlqbyi, k, 16), Q(0, 0, 0, 0));
  CHECK_Q(i7_(s::shlqbyi, k, 31), Q(0, 0, 0, 0));
  CHECK_Q(i7_(s::shlqbyi, k, 32), k);
  CHECK_Q(i7_(s::rotqbyi, k, 4), Q(0x04050607, 0x08090A0B, 0x0C0D0E0F, 0x00010203));
  CHECK_Q(i7_(s::rotqbyi, k, 20), Q(0x04050607, 0x08090A0B, 0x0C0D0E0F, 0x00010203));
  CHECK_Q(i7_(s::rotqmbyi, k, -4), Q(0, 0x00010203, 0x04050607, 0x08090A0B));
  CHECK_Q(i7_(s::rotqmbyi, k, -16), Q(0, 0, 0, 0));
  CHECK_Q(i7_(s::rotqmbyi, k, -17), Q(0, 0, 0, 0));
  CHECK_Q(i7_(s::rotqmbyi, k, 0), k);
  const Quad sh5 = Q(0x05060708, 0x090A0B0C, 0x0D0E0F00, 0), ro5 = Q(0x05060708, 0x090A0B0C, 0x0D0E0F00, 0x01020304);
  CHECK_Q(rr_(s::shlqby, k, Q(5)), sh5);
  CHECK_Q(rr_(s::shlqby, k, Q(0x25)), sh5);
  CHECK_Q(rr_(s::shlqby, k, Q(17)), Q(0, 0, 0, 0));
  CHECK_Q(rr_(s::rotqby, k, Q(5)), ro5);
  CHECK_Q(rr_(s::rotqby, k, Q(0x15)), ro5);
  const Quad mr5 = Q(0, 0x00000102, 0x03040506, 0x0708090A);
  CHECK_Q(rr_(s::rotqmby, k, Q(0xFFFFFFFB)), mr5);
  CHECK_Q(rr_(s::rotqmby, k, Q(0)), k);
  CHECK_Q(rr_(s::rotqmby, k, Q(0xFFFFFFF0)), Q(0, 0, 0, 0));
  CHECK_Q(rr_(s::shlqbybi, k, Q(0x28)), sh5);
  CHECK_Q(rr_(s::rotqbybi, k, Q(0x28)), ro5);
  CHECK_Q(rr_(s::rotqmbybi, k, Q(0xFFFFFFD8)), mr5);
  CHECK_Q(i7_(s::shlqbii, Q(0, 0, 0, 0x80000001), 1), Q(0, 0, 1, 2));
  CHECK_Q(rr_(s::shlqbi, Q(0, 0, 0, 0x80000001), Q(9)), Q(0, 0, 1, 2));
  CHECK_Q(i7_(s::rotqbii, Q(0x80000000, 0, 0, 1), 1), Q(0, 0, 0, 3));
  CHECK_Q(rr_(s::rotqbi, Q(0x80000000, 0, 0, 0), Q(7)), Q(0, 0, 0, 0x40));
  CHECK_Q(i7_(s::rotqmbii, Q(1, 0, 0, 0), -1), Q(0, 0x80000000, 0, 0));
  CHECK_Q(rr_(s::rotqmbi, Q(0, 0, 0, 0x80), Q(0xFFFFFFFD)), Q(0, 0, 0, 0x10));
  CHECK_Q(rr_(s::rotqmbi, Q(0, 0, 1, 0), Q(0xFFFFFFFD)), Q(0, 0, 0, 0x20000000));
  CHECK_Q(i7_(s::shlqbii, k, 0), k);
  CHECK_Q(i7_(s::shlqbii, k, 8), k);   // bit count is imm & 7
  CHECK_Q(i7_(s::rotqbii, k, 8), k);
  CHECK_Q(i7_(s::rotqbyi, k, 0), k);
}

void test_byte_ops() {
  CHECK_Q(rr_(s::avgb, Q(0x01020304, 0xFF00FFFE, 0x7F7F8080, 0), Q(0x02020202, 0x00010001, 0x01FF7F00, 0)), Q(0x02020303, 0x80018080, 0x40BF8040, 0));
  CHECK_Q(rr_(s::absdb, Q(0x01020304, 0xFF000010, 0, 0), Q(0x04030201, 0x00FF0020, 0, 0)), Q(0x03010103, 0xFFFF0010, 0, 0));
  CHECK_Q(rr_(s::sumb, Q(0x01020304, 0xFFFFFFFF, 0, 0x80808080), Q(0x0A141E28, 0x01010101, 0, 0x01020304)), Q(0x0064000A, 0x000403FC, 0, 0x000A0200));
  CHECK_Q(r2_(s::cntb, Q(0xFF0F8001, 0x00FFAA55, 0, 0x7E000000)), Q(0x08040101, 0x00080404, 0, 0x06000000));
  CHECK_Q(r2_(s::clz, Q(0, 1, 0x80000000, 0x00010000)), Q(32, 31, 0, 15));
  CHECK_Q(r2_(s::xsbh, Q(0x0080007F, 0x00FF0100, 0, 0)), Q(0xFF80007F, 0xFFFF0000, 0, 0));
  CHECK_Q(r2_(s::xshw, Q(0x00008000, 0x00007FFF, 0xFFFF1234, 0x12348001)), Q(0xFFFF8000, 0x00007FFF, 0x00001234, 0xFFFF8001));
  CHECK_Q(r2_(s::xswd, Q(0x11111111, 0x80000000, 0x22222222, 0x7FFFFFFF)), Q(0xFFFFFFFF, 0x80000000, 0, 0x7FFFFFFF));
  CHECK_Q(r2_(s::gb, Q(1, 2, 3, 0xFFFFFFFF)), Q(11, 0, 0, 0));
  CHECK_Q(r2_(s::gbh, Q(0x00010000, 0x00010001, 0, 0x00000001)), Q(0xB1, 0, 0, 0));
  CHECK_Q(r2_(s::gbb, Q(0x01000100, 0x00000001, 0xFF000000, 0x00000003)), Q(0xA181, 0, 0, 0));
  CHECK_Q(r2_(s::fsm, Q(0xFFFFFFF5, 7, 7, 7)), Q(0, ~0u, 0, ~0u));
  CHECK_Q(r2_(s::fsm, Q(0xA, 0, 0, 0)), Q(~0u, 0, ~0u, 0));
  CHECK_Q(r2_(s::fsmh, Q(0x81, 0, 0, 0)), Q(0xFFFF0000, 0, 0, 0x0000FFFF));
  CHECK_Q(r2_(s::fsmb, Q(0x8001, 0, 0, 0)), Q(0xFF000000, 0, 0, 0xFF));
  CHECK_Q(r2_(s::orx, Q(1, 2, 4, 8)), Q(15, 0, 0, 0));
  CHECK_Q(r2_(s::orx, Q(0, 0, 0, 0)), Q(0, 0, 0, 0));
}

void test_shufb_and_inserts() {
  Regs r;
  r.a = kSeq;
  r.b = Q(0x10111213, 0x14151617, 0x18191A1B, 0x1C1D1E1F);
  // control bytes: 00 1F 80 C0 | E0 FF 0F 10 | BF DF F0 05 | 7F 9F EF 11
  r.c = Q(0x001F80C0, 0xE0FF0F10, 0xBFDFF005, 0x7F9FEF11);
  // 7F -> index 0x1F? (0x7F & 0x1F = 0x1F -> rb[15] = 0x1F); 9F -> 10xxxxxx -> 0x00; EF -> 111xxxxx -> 0x80; 11 -> rb[1] = 0x11
  CHECK_Q(ex(s::shufb(RT, RA, RB, RC), r), Q(0x001F00FF, 0x80800F10, 0x00FF8005, 0x1F008011));
  // inserting a word into the quadword at a given address: cwd builds the control, shufb merges
  Regs ins;
  ins.a = Q(0xAABBCCDD, 0x11111111, 0x22222222, 0x33333333);   // value to insert in the preferred slot
  ins.b = Q(0x01010101, 0x02020202, 0x03030303, 0x04040404);   // old quadword
  ins.c = Q(0x2008, 0, 0, 0);                                  // address register (word 0) = 0x2008
  const Quad ctl = ex(s::cwd(RT, RC, 0), ins);
  CHECK_Q(ctl, Q(0x10111213, 0x14151617, 0x00010203, 0x1C1D1E1F));
  ins.t = ctl;
  Regs ins2 = ins;
  ins2.c = ctl;
  CHECK_Q(ex(s::shufb(RT, RA, RB, RC), ins2), Q(0x01010101, 0x02020202, 0xAABBCCDD, 0x04040404));
  Regs cb;
  cb.c = Q(0x2005, 0, 0, 0);
  CHECK_Q(ex(s::cbd(RT, RC, 0), cb), Q(0x10111213, 0x14031617, 0x18191A1B, 0x1C1D1E1F));
  cb.c = Q(0x2000, 0, 0, 0);
  CHECK_Q(ex(s::cbd(RT, RC, 15), cb), Q(0x10111213, 0x14151617, 0x18191A1B, 0x1C1D1E03));
  CHECK_Q(ex(s::chd(RT, RC, 6), cb), Q(0x10111213, 0x14150203, 0x18191A1B, 0x1C1D1E1F));
  CHECK_Q(ex(s::cdd(RT, RC, 9), cb), Q(0x10111213, 0x14151617, 0x00010203, 0x04050607));
  CHECK_Q(ex(s::cdd(RT, RC, 0), cb), Q(0x00010203, 0x04050607, 0x18191A1B, 0x1C1D1E1F));
  // the x forms add rb
  Regs x;
  x.a = Q(0x1000);
  x.b = Q(0x0F);
  CHECK_Q(ex(s::cbx(RT, RA, RB), x), Q(0x10111213, 0x14151617, 0x18191A1B, 0x1C1D1E03));
  x.b = Q(0x0C);
  CHECK_Q(ex(s::cwx(RT, RA, RB), x), Q(0x10111213, 0x14151617, 0x18191A1B, 0x00010203));
  CHECK_Q(ex(s::chx(RT, RA, RB), x), Q(0x10111213, 0x14151617, 0x18191A1B, 0x02031E1F));
}

void test_float() {
  auto fa = [](u32 a, u32 b) { return rr_(s::fa, Quad::splat_w(a), Quad::splat_w(b)).w(0); };
  auto fs = [](u32 a, u32 b) { return rr_(s::fs, Quad::splat_w(a), Quad::splat_w(b)).w(0); };
  auto fm = [](u32 a, u32 b) { return rr_(s::fm, Quad::splat_w(a), Quad::splat_w(b)).w(0); };
  CHECK_EQ(fa(0x3F800000, 0x3F800000), 0x40000000u);           // 1 + 1
  CHECK_EQ(fa(0x3F800000, 0x33C00000), 0x3F800000u);           // 1 + 1.5 * 2^-24: truncated (nearest-even would give 0x3F800001)
  CHECK_EQ(fs(0x3F800000, 0x33000000), 0x3F7FFFFFu);           // 1 - 2^-25 truncates to the float below 1
  CHECK_EQ(fa(0xBF800000, 0x3F800000), 0x00000000u);           // x - x is +0
  CHECK_EQ(fa(0x00000001, 0x3F800000), 0x3F800000u);           // denormal operand treated as zero
  CHECK_EQ(fa(0x80400000, 0x80000000), 0x00000000u);           // both zero-like: +0
  CHECK_EQ(fa(0x7FFFFFFF, 0x7FFFFFFF), 0x7FFFFFFFu);           // overflow clamps to the largest magnitude (exponent 255 is a number)
  CHECK_EQ(fa(0xFFFFFFFF, 0xFFFFFFFF), 0xFFFFFFFFu);
  CHECK_EQ(fa(0x7F800000, 0x7F800000), 0x7FFFFFFFu);           // 2^128 + 2^128 = 2^129 > max
  CHECK_EQ(fa(0x7F800000, 0x3F800000), 0x7F800000u);           // 2^128 + 1: truncation keeps 2^128
  CHECK_EQ(fa(0x00800000, 0x80800001), 0x00000000u);           // 2^-126 - (2^-126 + eps) negative tiny: result below normal range -> +0
  CHECK_EQ(fs(0x40400000, 0x3FC00000), 0x3FC00000u);           // 3 - 1.5
  CHECK_EQ(fm(0x3FC00000, 0x3FC00000), 0x40100000u);           // 1.5 * 1.5 = 2.25
  CHECK_EQ(fm(0x7F000000, 0x7F000000), 0x7FFFFFFFu);           // 2^127 * 2^127 overflows
  CHECK_EQ(fm(0xFF000000, 0x7F000000), 0xFFFFFFFFu);
  CHECK_EQ(fm(0x7FFFFFFF, 0x3F000000), 0x7F7FFFFFu);           // extended range value halved: exact
  CHECK_EQ(fm(0x1F800000, 0x1F800000), 0x00000000u);           // underflow: +0
  CHECK_EQ(fm(0x80800000, 0x3F000000), 0x00000000u);           // -2^-126 * 0.5 below the normal range: +0
  CHECK_EQ(fm(0x00400000, 0x40000000), 0x00000000u);           // denormal operand
  CHECK_EQ(fm(0x3F800001, 0x3F800001), 0x3F800002u);           // (1 + 2^-23)^2 = 1 + 2^-22 + 2^-46: truncated
  CHECK_EQ(fm(0xBF800000, 0x40000000), 0xC0000000u);
  Regs r;
  r.a = Quad::splat_w(0x40000000);  // 2
  r.b = Quad::splat_w(0x40400000);  // 3
  r.c = Quad::splat_w(0x3F800000);  // 1
  CHECK_EQ(ex(s::fma(RT, RA, RB, RC), r).w(0), 0x40E00000u);   // 2*3 + 1 = 7
  CHECK_EQ(ex(s::fms(RT, RA, RB, RC), r).w(0), 0x40A00000u);   // 2*3 - 1 = 5
  CHECK_EQ(ex(s::fnms(RT, RA, RB, RC), r).w(0), 0xC0A00000u);  // 1 - 2*3 = -5
  r.a = Quad::splat_w(0x3F800001);  // fused: (1 + 2^-23) * (1 + 2^-23) - (1 + 2^-22) = 2^-46 exactly (no intermediate rounding)
  r.b = r.a;
  r.c = Quad::splat_w(0x3F800002);
  CHECK_EQ(ex(s::fms(RT, RA, RB, RC), r).w(0), 0x28800000u);   // 2^-46: exponent 127-46 = 81 = 0x51 -> 0x28800000
  // comparisons
  CHECK_Q(rr_(s::fcgt, Q(0x3F800000, 0xBF800000, 0x00000000, 0x00400000), Q(0x40000000, 0xC0000000, 0x00000001, 0x80000000)), Q(0, ~0u, 0, 0));
  CHECK_Q(rr_(s::fceq, Q(0x3F800000, 0x00000000, 0x00400000, 0x80000000), Q(0x3F800000, 0x80000000, 0x00000000, 0x00000000)), Q(~0u, ~0u, ~0u, ~0u));
  CHECK_Q(rr_(s::fcmgt, Q(0xBF800000, 0x3F800000, 0xC0000000, 0), Q(0x3F800000, 0xBF800000, 0x3F800000, 0x00400000)), Q(0, 0, ~0u, 0));
  CHECK_Q(rr_(s::fcmeq, Q(0xBF800000, 0x3F800000, 0xC0000000, 0), Q(0x3F800000, 0xBF800000, 0x3F800000, 0x00400000)), Q(~0u, ~0u, 0, ~0u));
  // estimates (tables of the hardware) and interpolation
  CHECK_EQ(r2_(s::frest, Quad::splat_w(0x40000000)).w(0), 0x3EFFFBE0u);        // 1/2 ~ 0.4999
  CHECK_EQ(r2_(s::frest, Quad::splat_w(0xC0000000)).w(0), 0xBEFFFBE0u);        // sign kept
  CHECK_EQ(r2_(s::frest, Quad::splat_w(0x3F800000)).w(0), 0x3F7FFBE0u);        // 1/1: exponent 253 - 127 = 126 -> 0x3F000000 | 0x7FFBE0
  CHECK_EQ(r2_(s::frsqest, Quad::splat_w(0x40800000)).w(0), 0x3EFFFDF4u);      // 1/sqrt(4) ~ 0.4999
  CHECK_EQ(r2_(s::frsqest, Quad::splat_w(0xC0800000)).w(0), 0x3EFFFDF4u);      // sign dropped
  CHECK_EQ(rr_(s::fi, Quad::splat_w(0x40000000), Quad::splat_w(0x3EFFFBE0)).w(0), 0x3EFFF800u);
  // base = 0xFFF00000, step 0x3E0 * y (0x40000) = 0x0F800000: (0xFFF00000 - 0x0F800000) >> 9 = 0x783800
  CHECK_EQ(rr_(s::fi, Quad::splat_w(0x40040000), Quad::splat_w(0x3EFFFBE0)).w(0), 0x3EF83800u);
  // conversions: i8 = 173 / 155 mean no scaling
  CHECK_Q(r2_([](u32 t, u32 a) { return s::cflts(t, a, 173); }, Q(0x3FC00000, 0xBFC00000, 0x4F000000, 0xCF000001)), Q(1, 0xFFFFFFFF, 0x7FFFFFFF, 0x80000000));
  CHECK_Q(r2_([](u32 t, u32 a) { return s::cflts(t, a, 169); }, Q(0x3FC00000, 0xBFC00000, 0x00000000, 0x40000000)), Q(24, 0xFFFFFFE8, 0, 32));
  CHECK_Q(r2_([](u32 t, u32 a) { return s::cfltu(t, a, 173); }, Q(0x3FC00000, 0xBFC00000, 0x4F800000, 0x4F7FFFFF)), Q(1, 0, 0xFFFFFFFF, 0xFFFFFF00));
  CHECK_Q(r2_([](u32 t, u32 a) { return s::csflt(t, a, 155); }, Q(3, 0xFFFFFFFD, 0, 0x7FFFFFFF)), Q(0x40400000, 0xC0400000, 0, 0x4EFFFFFF));
  CHECK_Q(r2_([](u32 t, u32 a) { return s::csflt(t, a, 154); }, Q(3, 0, 0, 0)), Q(0x3FC00000, 0, 0, 0));
  CHECK_Q(r2_([](u32 t, u32 a) { return s::cuflt(t, a, 155); }, Q(0xFFFFFFFF, 0x80000000, 1, 0)), Q(0x4F7FFFFF, 0x4F000000, 0x3F800000, 0));
}

void test_double() {
  auto dq = [](double a, double b) { Quad q; q.set_d(0, 0); q.set_d(1, 0); std::uint64_t x, y; std::memcpy(&x, &a, 8); std::memcpy(&y, &b, 8); q.set_d(0, x); q.set_d(1, y); return q; };
  auto dv = [](const Quad& q, int i) { std::uint64_t x = q.d(i); double d; std::memcpy(&d, &x, 8); return d; };
  CHECK_EQ(rr_(s::dfa, dq(1.0, 1e300), dq(2.0, 1e300)).d(0), 0x4008000000000000ull);
  CHECK(dv(rr_(s::dfa, dq(1.0, 1e300), dq(2.0, 1e300)), 1) == 2e300);
  CHECK(dv(rr_(s::dfs, dq(1.0, 5.0), dq(2.0, 7.5)), 0) == -1.0);
  CHECK(dv(rr_(s::dfs, dq(1.0, 5.0), dq(2.0, 7.5)), 1) == -2.5);
  CHECK(dv(rr_(s::dfm, dq(1.5, -2.0), dq(4.0, 3.0)), 0) == 6.0);
  CHECK(dv(rr_(s::dfm, dq(1.5, -2.0), dq(4.0, 3.0)), 1) == -6.0);
  CHECK(dv(rr_(s::dfma, dq(2.0, 1.0), dq(3.0, 4.0), dq(4.0, 0.5)), 0) == 10.0);   // a*b + rt
  CHECK(dv(rr_(s::dfma, dq(2.0, 1.0), dq(3.0, 4.0), dq(4.0, 0.5)), 1) == 4.5);
  CHECK(dv(rr_(s::dfms, dq(2.0, 1.0), dq(3.0, 4.0), dq(4.0, 0.5)), 0) == 2.0);    // a*b - rt
  CHECK(dv(rr_(s::dfnms, dq(2.0, 1.0), dq(3.0, 4.0), dq(4.0, 0.5)), 0) == -2.0);  // rt - a*b
  CHECK(dv(rr_(s::dfnma, dq(2.0, 1.0), dq(3.0, 4.0), dq(4.0, 0.5)), 0) == -10.0); // -(a*b + rt)
  // fused: (1+2^-52)*(1-2^-52) - 1 = -2^-104 exactly with a single rounding
  // fused: (1 + 2^-52) * (1 - 2^-53) - 1 = 2^-53 - 2^-105 exactly (an unfused multiply would round the product to 1.0 and give 0)
  CHECK(dv(rr_(s::dfms, dq(1.0 + std::ldexp(1.0, -52), 0), dq(1.0 - std::ldexp(1.0, -53), 0), dq(1.0, 0)), 0) == std::ldexp(1.0, -53) - std::ldexp(1.0, -105));
  CHECK_EQ(rr_(s::dfa, dq(std::nan(""), 1.0), dq(1.0, 1.0)).d(0), 0x7FFFFFFFFFFFFFFFull);
  CHECK_Q(rr_(s::dfceq, dq(1.0, 2.0), dq(1.0, 3.0)), Q(~0u, ~0u, 0, 0));
  CHECK_Q(rr_(s::dfcgt, dq(2.0, -1.0), dq(1.0, 3.0)), Q(~0u, ~0u, 0, 0));
  CHECK_Q(rr_(s::dfcmgt, dq(-2.0, -1.0), dq(1.0, 3.0)), Q(~0u, ~0u, 0, 0));
  CHECK_Q(rr_(s::dfcmeq, dq(-2.0, -1.0), dq(2.0, 3.0)), Q(~0u, ~0u, 0, 0));
  // float <-> double (even words)
  CHECK_EQ(r2_(s::fesd, Q(0x3FC00000, 0x12345678, 0xC0000000, 0x9ABCDEF0)).d(0), 0x3FF8000000000000ull);
  CHECK_EQ(r2_(s::fesd, Q(0x3FC00000, 0x12345678, 0xC0000000, 0x9ABCDEF0)).d(1), 0xC000000000000000ull);
  CHECK_Q(r2_(s::frds, dq(1.5, -2.0)), Q(0x3FC00000, 0, 0xC0000000, 0));
  CHECK_Q(r2_(s::frds, dq(1e300, 1e-300)), Q(0x7FFFFFFF, 0, 0, 0));
}

void test_properties() {
  // deterministic pseudo random quadwords
  std::uint64_t seed = 0x9E3779B97F4A7C15ull;
  auto next = [&]() { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return static_cast<u32>(seed >> 16); };
  for (int it = 0; it < 64; it++) {
    const Quad x = Q(next(), next(), next(), next()), y = Q(next(), next(), next(), next());
    // rotate left n then left 16-n bytes is the identity; same for bits with 128-n expressed through 8 - n and byte rotation
    for (int n = 0; n < 16; n++) {
      const Quad t = i7_(s::rotqbyi, x, n);
      CHECK_Q(i7_(s::rotqbyi, t, (16 - n) & 15), x);
      if (n < 8) {
        const Quad u = i7_(s::rotqbii, x, n);
        if (n) CHECK_Q(i7_(s::rotqbii, u, 8 - n), i7_(s::rotqbyi, x, 1));  // n bits then 8 - n bits = one byte
      }
    }
    // (a + b) - b == a and a - b == ~(~a + b)
    CHECK_Q(rr_(s::sf, y, rr_(s::a, x, y)), x);
    auto inv = [](const Quad& v) { return rr_(s::nor, v, v); };
    CHECK_Q(rr_(s::sf, y, x), inv(rr_(s::a, inv(x), y)));  // x - y == ~(~x + y)
    // and/or/xor/andc identities
    CHECK_Q(rr_(s::xor_, rr_(s::xor_, x, y), y), x);
    CHECK_Q(rr_(s::or_, rr_(s::and_, x, y), rr_(s::andc, x, y)), x);
    // selb with mask y selects y bits of x and the rest of zero-register: (x & y) | (0 & ~y)
    Regs r; r.a = Quad::zero(); r.b = x; r.c = y;
    CHECK_Q(ex(s::selb(RT, RA, RB, RC), r), rr_(s::and_, x, y));
    // shufb with the identity control copies ra; with the 0x10.. control copies rb
    Regs sh; sh.a = x; sh.b = y; sh.c = kSeq;
    CHECK_Q(ex(s::shufb(RT, RA, RB, RC), sh), x);
    sh.c = Q(0x10111213, 0x14151617, 0x18191A1B, 0x1C1D1E1F);
    CHECK_Q(ex(s::shufb(RT, RA, RB, RC), sh), y);
    // gbb of a byte mask and fsmb round trip
    const Quad mask = rr_(s::ceqb, x, y);
    const Quad bits = r2_(s::gbb, mask);
    CHECK_Q(r2_(s::fsmb, bits), mask);
    const Quad maskw = rr_(s::ceq, x, y);
    CHECK_Q(r2_(s::fsm, r2_(s::gb, maskw)), maskw);
    // clz against the definition
    const Quad c = r2_(s::clz, x);
    for (int i = 0; i < 4; i++) { u32 v = x.w(i), n = 0; while (n < 32 && !(v & (0x80000000u >> n))) n++; CHECK_EQ(c.w(i), n); }
    // multiply: mpyu = mpyhhu of shifted operands, mpyh(a,b) + mpyh(b,a) + mpyu(a,b) = a*b (mod 2^32)
    const Quad full = rr_(s::a, rr_(s::a, rr_(s::mpyh, x, y), rr_(s::mpyh, y, x)), rr_(s::mpyu, x, y));
    for (int i = 0; i < 4; i++) CHECK_EQ(full.w(i), x.w(i) * y.w(i));
    // float add/sub are inverse operations on exactly representable results: (x + 0) == x for normal values
    const Quad norm = rr_(s::or_, rr_(s::and_, x, Quad::splat_w(0x807FFFFF)), Quad::splat_w(0x3F800000));  // random sign and mantissa, exponent 0
    CHECK_Q(rr_(s::fa, norm, Quad::zero()), norm);
    CHECK_Q(rr_(s::fm, norm, Quad::splat_w(0x3F800000)), norm);
  }
}

// Programs: branches, link, loads/stores with the local store wrap.
void test_programs() {
  {  // countdown loop: r5 = 10; do { r6 += 3; r5 -= 1 } while (r5 != 0)
    Spu cpu(&g_mem);
    load_program(cpu, {s::il(5, 10), s::il(6, 0), s::ai(6, 6, 3), s::ai(5, 5, -1), s::brnz(5, -2), s::stop(0)});
    CHECK(cpu.run(1000) == StopReason::Stop);
    CHECK_EQ(cpu.r[6].w(0), 30u);
    CHECK_EQ(cpu.r[5].w(0), 0u);
    CHECK_EQ(cpu.instructions(), 2u + 3 * 10 + 1);
  }
  {  // brsl/bi: call a subroutine at 0x10 that sets r7 and returns; the link is [pc+4, 0, 0, 0]
    Spu cpu(&g_mem);
    load_program(cpu, {s::brsl(0, 3), s::il(8, 9), s::stop(0), s::nop(), s::il(7, 77), s::bi(0)});
    CHECK(cpu.run(100) == StopReason::Stop);
    CHECK_EQ(cpu.r[7].w(0), 77u);
    CHECK_EQ(cpu.r[8].w(0), 9u);
    CHECK_Q(cpu.r[0], Q(4, 0, 0, 0));
  }
  {  // bisl, brasl, bra
    Spu cpu(&g_mem);
    load_program(cpu, {s::il(3, 0x20), s::bisl(2, 3), s::stop(0)});
    cpu.ls_w32(0x20, s::il(9, 5));
    cpu.ls_w32(0x24, s::bi(2));
    CHECK(cpu.run(100) == StopReason::Stop);
    CHECK_EQ(cpu.r[9].w(0), 5u);
    CHECK_EQ(cpu.r[2].w(0), 8u);
    Spu c2(&g_mem);
    load_program(c2, {s::brasl(1, 0x40 >> 2), s::stop(0)});
    c2.ls_w32(0x40, s::il(4, 4));
    c2.ls_w32(0x44, s::bi(1));
    CHECK(c2.run(100) == StopReason::Stop);
    CHECK_EQ(c2.r[4].w(0), 4u);
    Spu c3(&g_mem);
    load_program(c3, {s::bra(0x30 >> 2)});
    c3.ls_w32(0x30, s::il(6, 6));
    c3.ls_w32(0x34, s::stop(0));
    CHECK(c3.run(100) == StopReason::Stop);
    CHECK_EQ(c3.r[6].w(0), 6u);
  }
  {  // conditional branches test the preferred slot (word) / its low halfword
    struct C { u32 v; bool taken_z, taken_nz, taken_hz, taken_hnz; };
    const C cases[] = {{0, true, false, true, false}, {1, false, true, false, true}, {0x10000, false, true, true, false}, {0x8000, false, true, false, true}};
    for (const C& c : cases) {
      for (int k = 0; k < 4; k++) {
        Spu cpu(&g_mem);
        cpu.r[3] = Q(c.v, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF);
        const u32 br_ = k == 0 ? s::brz(3, 2) : k == 1 ? s::brnz(3, 2) : k == 2 ? s::brhz(3, 2) : s::brhnz(3, 2);
        load_program(cpu, {br_, s::il(5, 1), s::stop(0)});
        CHECK(cpu.run(10) == StopReason::Stop);
        const bool taken = k == 0 ? c.taken_z : k == 1 ? c.taken_nz : k == 2 ? c.taken_hz : c.taken_hnz;
        CHECK_EQ(cpu.r[5].w(0), taken ? 0u : 1u);
        // indirect forms
        Spu c2(&g_mem);
        c2.r[3] = Q(c.v, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF);
        c2.r[4] = Q(8, 0, 0, 0);
        const u32 bi_ = k == 0 ? s::biz(3, 4) : k == 1 ? s::binz(3, 4) : k == 2 ? s::bihz(3, 4) : s::bihnz(3, 4);
        load_program(c2, {bi_, s::il(5, 1), s::stop(0)});
        CHECK(c2.run(10) == StopReason::Stop);
        CHECK_EQ(c2.r[5].w(0), taken ? 0u : 1u);
      }
    }
  }
  {  // loads and stores: quadword alignment, wrap of the local store, relative and absolute forms
    Spu cpu(&g_mem);
    cpu.r[2] = Q(0x1233, 0, 0, 0);  // unaligned base: low 4 bits ignored
    cpu.r[3] = Q(1, 2, 3, 4);
    cpu.r[4] = Q(0x3FFF0, 0, 0, 0);
    load_program(cpu, {s::stqd(3, 2, 2),        // 0x1233 + 32 = 0x1253 -> 0x1250
                       s::lqd(5, 2, 2),
                       s::stqd(3, 4, 0x11),     // (0x3FFF0 + 0x110) & 0x3FFF0 = 0x00100
                       s::lqa(6, 0x100),
                       s::stqa(3, 0x2000),
                       s::lqa(7, 0x2000),
                       s::stqr(3, 0x3000 / 4),  // relative to pc = 0x18: 0x18 + 0x3000 = 0x3018 -> 0x3010
                       s::lqr(8, 0x3000 / 4 - 1),  // pc = 0x1c: 0x1c + 0x3000 - 4 = 0x3018 -> 0x3010
                       s::stop(0)});
    CHECK(cpu.run(100) == StopReason::Stop);
    CHECK_Q(cpu.r[5], Q(1, 2, 3, 4));
    CHECK_Q(cpu.r[6], Q(1, 2, 3, 4));
    CHECK_Q(cpu.r[7], Q(1, 2, 3, 4));
    CHECK_Q(cpu.ls_rq(0x1250), Q(1, 2, 3, 4));
    CHECK_Q(cpu.ls_rq(0x00100), Q(1, 2, 3, 4));
    CHECK_Q(cpu.ls_rq(0x3010), Q(1, 2, 3, 4));
    CHECK_Q(cpu.r[8], Q(1, 2, 3, 4));
    // indexed forms
    Spu c2(&g_mem);
    c2.r[2] = Q(0x100, 0, 0, 0);
    c2.r[3] = Q(0x2A, 0, 0, 0);
    c2.r[4] = Q(0xA5A5A5A5, 0xF00DF00D, 0, 1);
    load_program(c2, {s::stqx(4, 2, 3), s::lqx(5, 2, 3), s::stop(0)});
    CHECK(c2.run(10) == StopReason::Stop);
    CHECK_Q(c2.ls_rq(0x120), c2.r[4]);
    CHECK_Q(c2.r[5], c2.r[4]);
  }
  {  // lane order: words/bytes in registers are the bytes in memory, big-endian
    Spu cpu(&g_mem);
    cpu.r[3] = Q(0x01020304, 0x05060708, 0x090A0B0C, 0x0D0E0F10);
    load_program(cpu, {s::stqa(3, 0x100), s::stop(0)});
    CHECK(cpu.run(10) == StopReason::Stop);
    for (int i = 0; i < 16; i++) CHECK_EQ(cpu.ls()[0x100 + i], static_cast<u8>(i + 1));
    CHECK_EQ(cpu.ls_r32(0x100), 0x01020304u);
    CHECK_EQ(cpu.r[3].byte(0), 0x01);
    CHECK_EQ(cpu.r[3].h(1), 0x0304u);
    CHECK_EQ(cpu.r[3].d(0), 0x0102030405060708ull);
  }
  {  // halt instructions stop with StopReason::Halt; the others fall through
    struct H { u32 w; u32 a, b; bool halt; };
    const H hs[] = {{s::heq(3, 4), 5, 5, true}, {s::heq(3, 4), 5, 6, false}, {s::hgt(3, 4), 0xFFFFFFFF, 0, false}, {s::hgt(3, 4), 1, 0xFFFFFFFF, true},
                    {s::hlgt(3, 4), 0xFFFFFFFF, 0, true}, {s::hlgt(3, 4), 1, 2, false}, {s::heqi(3, -1), 0xFFFFFFFF, 0, true}, {s::hgti(3, -1), 0, 0, true},
                    {s::hlgti(3, -1), 0xFFFFFFFE, 0, false}, {s::heqi(3, 4), 5, 0, false}};
    for (const H& h : hs) {
      Spu cpu(&g_mem);
      cpu.r[3] = Q(h.a, 9, 9, 9);
      cpu.r[4] = Q(h.b, 9, 9, 9);
      load_program(cpu, {h.w, s::stop(0)});
      CHECK((cpu.run(10) == StopReason::Halt) == h.halt);
    }
  }
  {  // stop code is reported and illegal instructions are a loud fault
    Spu cpu(&g_mem);
    load_program(cpu, {s::stop(0x1234)});
    CHECK(cpu.run(10) == StopReason::Stop);
    CHECK_EQ(cpu.stop_code(), 0x1234u);
    CHECK_EQ(cpu.pc, 4u);
    Spu bad(&g_mem);
    load_program(bad, {0x00800000u});
    CHECK(bad.run(10) == StopReason::Fault);
    CHECK(bad.fault_message().find("illegal") != std::string::npos);
    Spu lim(&g_mem);
    load_program(lim, {s::br(0)});
    CHECK(lim.run(100) == StopReason::None);
    CHECK_EQ(lim.instructions(), 100u);
  }
  {  // fpscr round trip; non default rounding is refused loudly
    Spu cpu(&g_mem);
    cpu.r[3] = Q(0, 0x1234, 0, 0);
    load_program(cpu, {s::fscrwr(3), s::fscrrd(4), s::stop(0)});
    CHECK(cpu.run(10) == StopReason::Stop);
    CHECK_Q(cpu.r[4], Q(0, 0x1234, 0, 0));
    Spu r2(&g_mem);
    r2.r[3] = Q(0x0100, 0, 0, 0);
    load_program(r2, {s::fscrwr(3), s::stop(0)});
    CHECK(r2.run(10) == StopReason::Fault);
  }
}

}  // namespace

// Instructions are decoded once per local store word and the decoded copy is trusted only while the word is unchanged: a program that
// is loaded again, or one that rewrites an instruction it has already run (here the word at 0x10, executed in the first run), runs the new word.
void test_decoded_instructions_follow_the_local_store() {
  Spu cpu(&g_mem);
  load_program(cpu, {s::nop(), s::nop(), s::nop(), s::nop(), s::il(5, 7), s::stop(0)});
  CHECK(cpu.run(20) == StopReason::Stop);
  CHECK_EQ(cpu.r[5].w(0), 7u);
  cpu.r[3] = Q(s::il(5, 9), 0, 0, 0);
  cpu.ls_w32(0, s::stqa(3, 0x10));  // the program now stores `il r5, 9` over the word at 0x10 and runs on into it
  cpu.pc = 0;
  CHECK(cpu.run(20) == StopReason::Stop);
  CHECK_EQ(cpu.r[5].w(0), 9u);
  load_program(cpu, {s::il(5, 3), s::stop(0)});  // and a different program at the same addresses
  cpu.pc = 0;
  CHECK(cpu.run(20) == StopReason::Stop);
  CHECK_EQ(cpu.r[5].w(0), 3u);
}

// shufb against the definition in the ISA (control byte 10x -> 00, 110 -> FF, 111 -> 80, else byte 0..31 of ra:rb), random operands and every control class.
void test_shufb_random_against_definition() {
  u32 seed = 12345;
  auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return seed >> 8; };
  for (int it = 0; it < 3000; it++) {
    Quad a, b, c, want;
    u8 ab[16], bb[16], cb[16];
    for (int i = 0; i < 16; i++) { ab[i] = static_cast<u8>(rnd()); bb[i] = static_cast<u8>(rnd()); cb[i] = static_cast<u8>(rnd()); }
    a = Quad::from_bytes(ab); b = Quad::from_bytes(bb); c = Quad::from_bytes(cb);
    for (int i = 0; i < 16; i++) {
      const u8 k = cb[i];
      u8 v;
      if ((k & 0xC0) == 0x80) v = 0x00;
      else if ((k & 0xE0) == 0xC0) v = 0xFF;
      else if ((k & 0xE0) == 0xE0) v = 0x80;
      else v = (k & 0x1F) < 16 ? ab[k & 0x1F] : bb[(k & 0x1F) - 16];
      want.set_byte(i, v);
    }
    Regs r; r.a = a; r.b = b; r.c = c;
    CHECK_Q(ex(s::shufb(RT, RA, RB, RC), r), want);
  }
}

int main() {
  test_encoders_match_decoder();
  test_shufb_random_against_definition();
  test_arith();
  test_multiply();
  test_logic();
  test_compare();
  test_constants();
  test_shifts();
  test_quadword_shifts();
  test_byte_ops();
  test_shufb_and_inserts();
  test_float();
  test_double();
  test_properties();
  test_programs();
  test_decoded_instructions_follow_the_local_store();
  return finish("spu_test_isa");
}
