// Tiny SPU assembler for the tests: instruction encoders written from the ISA field layouts with the opcode numbers typed in here (so a typo
// in the library's decode table is caught: spu_test_isa checks every encoder against the library's decoder) and a test harness.
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "ps3rt/spu.hpp"

namespace sa {
using u32 = std::uint32_t;
using s32 = std::int32_t;

inline u32 rr(u32 op, u32 rt, u32 ra, u32 rb) { return (op << 21) | (rb << 14) | (ra << 7) | rt; }
inline u32 ri7(u32 op, u32 rt, u32 ra, s32 i7) { return (op << 21) | ((static_cast<u32>(i7) & 127) << 14) | (ra << 7) | rt; }
inline u32 ri8(u32 op10, u32 rt, u32 ra, u32 i8) { return (op10 << 22) | ((i8 & 255) << 14) | (ra << 7) | rt; }
inline u32 ri10(u32 op8, u32 rt, u32 ra, s32 i10) { return (op8 << 24) | ((static_cast<u32>(i10) & 0x3FF) << 14) | (ra << 7) | rt; }
inline u32 ri16(u32 op9, u32 rt, s32 i16) { return (op9 << 23) | ((static_cast<u32>(i16) & 0xFFFF) << 7) | rt; }
inline u32 ri18(u32 op7, u32 rt, u32 i18) { return (op7 << 25) | ((i18 & 0x3FFFF) << 7) | rt; }
inline u32 rrr(u32 op4, u32 rt, u32 ra, u32 rb, u32 rc) { return (op4 << 28) | (rt << 21) | (rb << 14) | (ra << 7) | rc; }

// RR form (opcode numbers from the Cell SPU ISA)
#define SA_RR(name, op) inline u32 name(u32 rt, u32 ra, u32 rb) { return rr(op, rt, ra, rb); }
SA_RR(a, 0x0c0) SA_RR(ah, 0x0c8) SA_RR(sf, 0x040) SA_RR(sfh, 0x048) SA_RR(addx, 0x340) SA_RR(sfx, 0x341) SA_RR(cg, 0x0c2) SA_RR(cgx, 0x342)
SA_RR(bg, 0x042) SA_RR(bgx, 0x343) SA_RR(mpy, 0x3c4) SA_RR(mpyu, 0x3cc) SA_RR(mpyh, 0x3c5) SA_RR(mpys, 0x3c7) SA_RR(mpyhh, 0x3c6)
SA_RR(mpyhhu, 0x3ce) SA_RR(mpyhha, 0x346) SA_RR(mpyhhau, 0x34e) SA_RR(and_, 0x0c1) SA_RR(or_, 0x041) SA_RR(xor_, 0x241) SA_RR(nand, 0x0c9)
SA_RR(nor, 0x049) SA_RR(eqv, 0x249) SA_RR(andc, 0x2c1) SA_RR(orc, 0x2c9) SA_RR(ceq, 0x3c0) SA_RR(ceqh, 0x3c8) SA_RR(ceqb, 0x3d0)
SA_RR(cgt, 0x240) SA_RR(cgth, 0x248) SA_RR(cgtb, 0x250) SA_RR(clgt, 0x2c0) SA_RR(clgth, 0x2c8) SA_RR(clgtb, 0x2d0) SA_RR(shl, 0x05b)
SA_RR(shlh, 0x05f) SA_RR(rot, 0x058) SA_RR(roth, 0x05c) SA_RR(rotm, 0x059) SA_RR(rothm, 0x05d) SA_RR(rotma, 0x05a) SA_RR(rotmah, 0x05e)
SA_RR(shlqbi, 0x1db) SA_RR(shlqby, 0x1df) SA_RR(shlqbybi, 0x1cf) SA_RR(rotqbi, 0x1d8) SA_RR(rotqby, 0x1dc) SA_RR(rotqbybi, 0x1cc)
SA_RR(rotqmbi, 0x1d9) SA_RR(rotqmby, 0x1dd) SA_RR(rotqmbybi, 0x1cd) SA_RR(avgb, 0x0d3) SA_RR(absdb, 0x053) SA_RR(sumb, 0x253)
SA_RR(fa, 0x2c4) SA_RR(fs, 0x2c5) SA_RR(fm, 0x2c6) SA_RR(fceq, 0x3c2) SA_RR(fcmeq, 0x3ca) SA_RR(fcgt, 0x2c2) SA_RR(fcmgt, 0x2ca) SA_RR(fi, 0x3d4)
SA_RR(dfa, 0x2cc) SA_RR(dfs, 0x2cd) SA_RR(dfm, 0x2ce) SA_RR(dfma, 0x35c) SA_RR(dfms, 0x35d) SA_RR(dfnms, 0x35e) SA_RR(dfnma, 0x35f)
SA_RR(dfceq, 0x3c3) SA_RR(dfcmeq, 0x3cb) SA_RR(dfcgt, 0x2c3) SA_RR(dfcmgt, 0x2cb) SA_RR(lqx, 0x1c4) SA_RR(stqx, 0x144)
SA_RR(cbx, 0x1d4) SA_RR(chx, 0x1d5) SA_RR(cwx, 0x1d6) SA_RR(cdx, 0x1d7)
#undef SA_RR
// two operand RR forms (rt, ra)
#define SA_R2(name, op) inline u32 name(u32 rt, u32 ra) { return rr(op, rt, ra, 0); }
SA_R2(clz, 0x2a5) SA_R2(cntb, 0x2b4) SA_R2(xsbh, 0x2b6) SA_R2(xshw, 0x2ae) SA_R2(xswd, 0x2a6) SA_R2(gb, 0x1b0) SA_R2(gbh, 0x1b1) SA_R2(gbb, 0x1b2)
SA_R2(fsm, 0x1b4) SA_R2(fsmh, 0x1b5) SA_R2(fsmb, 0x1b6) SA_R2(frest, 0x1b8) SA_R2(frsqest, 0x1b9) SA_R2(orx, 0x1f0) SA_R2(fesd, 0x3b8) SA_R2(frds, 0x3b9)
#undef SA_R2
inline u32 stop(u32 code = 0) { return code & 0x3FFF; }
inline u32 nop() { return rr(0x201, 0, 0, 0); }
inline u32 lnop() { return rr(0x001, 0, 0, 0); }
inline u32 sync() { return rr(0x002, 0, 0, 0); }
inline u32 rdch(u32 rt, u32 ch) { return rr(0x00d, rt, ch, 0); }
inline u32 wrch(u32 ch, u32 rt) { return rr(0x10d, rt, ch, 0); }
inline u32 rchcnt(u32 rt, u32 ch) { return rr(0x00f, rt, ch, 0); }
inline u32 bi(u32 ra) { return rr(0x1a8, 0, ra, 0); }
inline u32 bisl(u32 rt, u32 ra) { return rr(0x1a9, rt, ra, 0); }
inline u32 biz(u32 rt, u32 ra) { return rr(0x128, rt, ra, 0); }
inline u32 binz(u32 rt, u32 ra) { return rr(0x129, rt, ra, 0); }
inline u32 bihz(u32 rt, u32 ra) { return rr(0x12a, rt, ra, 0); }
inline u32 bihnz(u32 rt, u32 ra) { return rr(0x12b, rt, ra, 0); }
inline u32 heq(u32 ra, u32 rb) { return rr(0x3d8, 0, ra, rb); }
inline u32 hgt(u32 ra, u32 rb) { return rr(0x258, 0, ra, rb); }
inline u32 hlgt(u32 ra, u32 rb) { return rr(0x2d8, 0, ra, rb); }
inline u32 fscrrd(u32 rt) { return rr(0x398, rt, 0, 0); }
inline u32 fscrwr(u32 ra) { return rr(0x3ba, 0, ra, 0); }
// RI7 forms
#define SA_I7(name, op) inline u32 name(u32 rt, u32 ra, s32 i) { return ri7(op, rt, ra, i); }
SA_I7(shli, 0x07b) SA_I7(shlhi, 0x07f) SA_I7(roti, 0x078) SA_I7(rothi, 0x07c) SA_I7(rotmi, 0x079) SA_I7(rothmi, 0x07d) SA_I7(rotmai, 0x07a)
SA_I7(rotmahi, 0x07e) SA_I7(shlqbii, 0x1fb) SA_I7(shlqbyi, 0x1ff) SA_I7(rotqbii, 0x1f8) SA_I7(rotqbyi, 0x1fc) SA_I7(rotqmbii, 0x1f9)
SA_I7(rotqmbyi, 0x1fd) SA_I7(cbd, 0x1f4) SA_I7(chd, 0x1f5) SA_I7(cwd, 0x1f6) SA_I7(cdd, 0x1f7)
#undef SA_I7
// RI10 forms
#define SA_I10(name, op) inline u32 name(u32 rt, u32 ra, s32 i) { return ri10(op, rt, ra, i); }
SA_I10(ai, 0x1c) SA_I10(ahi, 0x1d) SA_I10(sfi, 0x0c) SA_I10(sfhi, 0x0d) SA_I10(andi, 0x14) SA_I10(andhi, 0x15) SA_I10(andbi, 0x16) SA_I10(ori, 0x04)
SA_I10(orhi, 0x05) SA_I10(orbi, 0x06) SA_I10(xori, 0x44) SA_I10(xorhi, 0x45) SA_I10(xorbi, 0x46) SA_I10(ceqi, 0x7c) SA_I10(ceqhi, 0x7d)
SA_I10(ceqbi, 0x7e) SA_I10(cgti, 0x4c) SA_I10(cgthi, 0x4d) SA_I10(cgtbi, 0x4e) SA_I10(clgti, 0x5c) SA_I10(clgthi, 0x5d) SA_I10(clgtbi, 0x5e)
SA_I10(mpyi, 0x74) SA_I10(mpyui, 0x75) SA_I10(lqd, 0x34) SA_I10(stqd, 0x24)
#undef SA_I10
inline u32 heqi(u32 ra, s32 i) { return ri10(0x7f, 0, ra, i); }
inline u32 hgti(u32 ra, s32 i) { return ri10(0x4f, 0, ra, i); }
inline u32 hlgti(u32 ra, s32 i) { return ri10(0x5f, 0, ra, i); }
// RI8 conversions
inline u32 cflts(u32 rt, u32 ra, u32 i8) { return ri8(0x1d8, rt, ra, i8); }
inline u32 cfltu(u32 rt, u32 ra, u32 i8) { return ri8(0x1d9, rt, ra, i8); }
inline u32 csflt(u32 rt, u32 ra, u32 i8) { return ri8(0x1da, rt, ra, i8); }
inline u32 cuflt(u32 rt, u32 ra, u32 i8) { return ri8(0x1db, rt, ra, i8); }
// RI16 forms
inline u32 il(u32 rt, s32 i) { return ri16(0x081, rt, i); }
inline u32 ilh(u32 rt, s32 i) { return ri16(0x083, rt, i); }
inline u32 ilhu(u32 rt, s32 i) { return ri16(0x082, rt, i); }
inline u32 iohl(u32 rt, s32 i) { return ri16(0x0c1, rt, i); }
inline u32 fsmbi(u32 rt, s32 i) { return ri16(0x065, rt, i); }
inline u32 ila(u32 rt, u32 i) { return ri18(0x21, rt, i); }
inline u32 br(s32 words) { return ri16(0x064, 0, words); }
inline u32 bra(s32 words) { return ri16(0x060, 0, words); }
inline u32 brsl(u32 rt, s32 words) { return ri16(0x066, rt, words); }
inline u32 brasl(u32 rt, s32 words) { return ri16(0x062, rt, words); }
inline u32 brz(u32 rt, s32 words) { return ri16(0x040, rt, words); }
inline u32 brnz(u32 rt, s32 words) { return ri16(0x042, rt, words); }
inline u32 brhz(u32 rt, s32 words) { return ri16(0x044, rt, words); }
inline u32 brhnz(u32 rt, s32 words) { return ri16(0x046, rt, words); }
inline u32 lqa(u32 rt, u32 addr) { return ri16(0x061, rt, static_cast<s32>(addr >> 2)); }
inline u32 stqa(u32 rt, u32 addr) { return ri16(0x041, rt, static_cast<s32>(addr >> 2)); }
inline u32 lqr(u32 rt, s32 words) { return ri16(0x067, rt, words); }
inline u32 stqr(u32 rt, s32 words) { return ri16(0x047, rt, words); }
// RRR forms
inline u32 selb(u32 rt, u32 ra, u32 rb, u32 rc) { return rrr(0x8, rt, ra, rb, rc); }
inline u32 shufb(u32 rt, u32 ra, u32 rb, u32 rc) { return rrr(0xb, rt, ra, rb, rc); }
inline u32 mpya(u32 rt, u32 ra, u32 rb, u32 rc) { return rrr(0xc, rt, ra, rb, rc); }
inline u32 fnms(u32 rt, u32 ra, u32 rb, u32 rc) { return rrr(0xd, rt, ra, rb, rc); }
inline u32 fma(u32 rt, u32 ra, u32 rb, u32 rc) { return rrr(0xe, rt, ra, rb, rc); }
inline u32 fms(u32 rt, u32 ra, u32 rb, u32 rc) { return rrr(0xf, rt, ra, rb, rc); }
}  // namespace sa

namespace st {
using namespace ps3rt::spu;

inline int g_failures = 0;
inline int g_checks = 0;

#define CHECK(cond) \
  do { st::g_checks++; if (!(cond)) { st::g_failures++; std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_EQ(a, b) \
  do { st::g_checks++; const auto va_ = (a); const auto vb_ = (b); if (!(va_ == vb_)) { st::g_failures++; std::fprintf(stderr, "%s:%d: CHECK_EQ failed: %s == %s (0x%llx vs 0x%llx)\n", __FILE__, __LINE__, #a, #b, static_cast<unsigned long long>(va_), static_cast<unsigned long long>(vb_)); } } while (0)

inline std::string qstr(const Quad& q) {
  char b[48];
  std::snprintf(b, sizeof b, "%08x %08x %08x %08x", q.w(0), q.w(1), q.w(2), q.w(3));
  return b;
}
#define CHECK_Q(got, want) \
  do { st::g_checks++; const Quad g_ = (got); const Quad w_ = (want); if (g_ != w_) { st::g_failures++; std::fprintf(stderr, "%s:%d: CHECK_Q failed: %s\n    got  %s\n    want %s\n", __FILE__, __LINE__, #got, st::qstr(g_).c_str(), st::qstr(w_).c_str()); } } while (0)

inline int finish(const char* name) {
  std::printf("%s: %d checks, %d failures\n", name, g_checks, g_failures);
  return g_failures ? 1 : 0;
}

inline Quad Q(u32 a = 0, u32 b = 0, u32 c = 0, u32 d = 0) { return Quad::from_words(a, b, c, d); }

// Flat main storage for tests: ea -> ram[ea] for ea < size.
struct TestMem : SpuEnv {
  std::vector<u8> ram;
  explicit TestMem(size_t n = 1 << 20) : ram(n, 0) {}
  u8* map_ea(u64 ea, u32 size) override { return ea + size <= ram.size() ? ram.data() + ea : nullptr; }
  void put32(u32 ea, u32 v) { v = be32(v); std::memcpy(ram.data() + ea, &v, 4); }
  u32 get32(u32 ea) const { u32 v; std::memcpy(&v, ram.data() + ea, 4); return be32(v); }
};

inline void load_program(Spu& s, const std::vector<u32>& words, u32 at = 0) {
  for (size_t i = 0; i < words.size(); i++) s.ls_w32(at + static_cast<u32>(i) * 4, words[i]);
  s.pc = at;
}

// ---- ELF builder (SPU ELF32, big-endian) ----
inline void be32w(std::vector<u8>& v, size_t at, u32 x) { for (int i = 0; i < 4; i++) v[at + i] = static_cast<u8>(x >> (24 - 8 * i)); }
inline void be16w(std::vector<u8>& v, size_t at, u32 x) { v[at] = static_cast<u8>(x >> 8); v[at + 1] = static_cast<u8>(x); }

struct Seg { u32 type, vaddr, memsz; std::vector<u8> data; u32 flags = 5; };

inline std::vector<u8> make_elf(u32 entry, const std::vector<Seg>& segs) {
  std::vector<u8> v(0x34 + 0x20 * segs.size(), 0);
  v[0] = 0x7F; v[1] = 'E'; v[2] = 'L'; v[3] = 'F'; v[4] = 1; v[5] = 2; v[6] = 1;
  be16w(v, 16, 2); be16w(v, 18, 0x17); be32w(v, 20, 1); be32w(v, 24, entry); be32w(v, 28, 0x34); be16w(v, 40, 0x34); be16w(v, 42, 0x20);
  be16w(v, 44, static_cast<u32>(segs.size()));
  size_t at = 0x34;
  for (const Seg& sg : segs) {
    while (v.size() % 16) v.push_back(0);
    const u32 off = static_cast<u32>(v.size());
    v.insert(v.end(), sg.data.begin(), sg.data.end());
    be32w(v, at, sg.type); be32w(v, at + 4, off); be32w(v, at + 8, sg.vaddr); be32w(v, at + 12, sg.vaddr);
    be32w(v, at + 16, static_cast<u32>(sg.data.size())); be32w(v, at + 20, sg.memsz); be32w(v, at + 24, sg.flags); be32w(v, at + 28, 0x80);
    at += 0x20;
  }
  return v;
}

inline std::vector<u8> words_to_bytes(const std::vector<u32>& w) {
  std::vector<u8> b;
  for (u32 x : w) for (int i = 0; i < 4; i++) b.push_back(static_cast<u8>(x >> (24 - 8 * i)));
  return b;
}

}  // namespace st
