// SPU instruction table: name, opcode field width class and value (Cell SPU ISA, public documentation).
// Formats (opcode in the top bits of the word, `magn` = number of low opcode bits of the 11-bit field that are operand bits):
//   0  RR / RI7 / no operand  11-bit opcode
//   1  RI8                    10-bit opcode  (cflts, cfltu, csflt, cuflt)
//   2  RI16                    9-bit opcode  (branches, lqa/lqr/stqa/stqr, il*, fsmbi, iohl)
//   3  RI10                    8-bit opcode
//   4  RI18                    7-bit opcode  (ila, hbra, hbrr)
//   7  RRR                     4-bit opcode  (selb, shufb, mpya, fma family)
#pragma once
#include <cstdint>

#define SPU_OPS(X) \
  X(stop, 0, 0x000) X(lnop, 0, 0x001) X(sync, 0, 0x002) X(dsync, 0, 0x003) X(mfspr, 0, 0x00c) X(rdch, 0, 0x00d) X(rchcnt, 0, 0x00f) \
  X(sf, 0, 0x040) X(or_, 0, 0x041) X(bg, 0, 0x042) X(sfh, 0, 0x048) X(nor, 0, 0x049) X(absdb, 0, 0x053) X(rot, 0, 0x058) \
  X(rotm, 0, 0x059) X(rotma, 0, 0x05a) X(shl, 0, 0x05b) X(roth, 0, 0x05c) X(rothm, 0, 0x05d) X(rotmah, 0, 0x05e) X(shlh, 0, 0x05f) \
  X(roti, 0, 0x078) X(rotmi, 0, 0x079) X(rotmai, 0, 0x07a) X(shli, 0, 0x07b) X(rothi, 0, 0x07c) X(rothmi, 0, 0x07d) \
  X(rotmahi, 0, 0x07e) X(shlhi, 0, 0x07f) X(a, 0, 0x0c0) X(and_, 0, 0x0c1) X(cg, 0, 0x0c2) X(ah, 0, 0x0c8) X(nand, 0, 0x0c9) \
  X(avgb, 0, 0x0d3) X(mtspr, 0, 0x10c) X(wrch, 0, 0x10d) X(biz, 0, 0x128) X(binz, 0, 0x129) X(bihz, 0, 0x12a) X(bihnz, 0, 0x12b) \
  X(stopd, 0, 0x140) X(stqx, 0, 0x144) X(bi, 0, 0x1a8) X(bisl, 0, 0x1a9) X(iret, 0, 0x1aa) X(bisled, 0, 0x1ab) X(hbr, 0, 0x1ac) \
  X(gb, 0, 0x1b0) X(gbh, 0, 0x1b1) X(gbb, 0, 0x1b2) X(fsm, 0, 0x1b4) X(fsmh, 0, 0x1b5) X(fsmb, 0, 0x1b6) X(frest, 0, 0x1b8) \
  X(frsqest, 0, 0x1b9) X(lqx, 0, 0x1c4) X(rotqbybi, 0, 0x1cc) X(rotqmbybi, 0, 0x1cd) X(shlqbybi, 0, 0x1cf) X(cbx, 0, 0x1d4) \
  X(chx, 0, 0x1d5) X(cwx, 0, 0x1d6) X(cdx, 0, 0x1d7) X(rotqbi, 0, 0x1d8) X(rotqmbi, 0, 0x1d9) X(shlqbi, 0, 0x1db) \
  X(rotqby, 0, 0x1dc) X(rotqmby, 0, 0x1dd) X(shlqby, 0, 0x1df) X(orx, 0, 0x1f0) X(cbd, 0, 0x1f4) X(chd, 0, 0x1f5) X(cwd, 0, 0x1f6) \
  X(cdd, 0, 0x1f7) X(rotqbii, 0, 0x1f8) X(rotqmbii, 0, 0x1f9) X(shlqbii, 0, 0x1fb) X(rotqbyi, 0, 0x1fc) X(rotqmbyi, 0, 0x1fd) \
  X(shlqbyi, 0, 0x1ff) X(nop, 0, 0x201) X(cgt, 0, 0x240) X(xor_, 0, 0x241) X(cgth, 0, 0x248) X(eqv, 0, 0x249) X(cgtb, 0, 0x250) \
  X(sumb, 0, 0x253) X(hgt, 0, 0x258) X(clz, 0, 0x2a5) X(xswd, 0, 0x2a6) X(xshw, 0, 0x2ae) X(cntb, 0, 0x2b4) X(xsbh, 0, 0x2b6) \
  X(clgt, 0, 0x2c0) X(andc, 0, 0x2c1) X(fcgt, 0, 0x2c2) X(dfcgt, 0, 0x2c3) X(fa, 0, 0x2c4) X(fs, 0, 0x2c5) X(fm, 0, 0x2c6) \
  X(clgth, 0, 0x2c8) X(orc, 0, 0x2c9) X(fcmgt, 0, 0x2ca) X(dfcmgt, 0, 0x2cb) X(dfa, 0, 0x2cc) X(dfs, 0, 0x2cd) X(dfm, 0, 0x2ce) \
  X(clgtb, 0, 0x2d0) X(hlgt, 0, 0x2d8) X(dfma, 0, 0x35c) X(dfms, 0, 0x35d) X(dfnms, 0, 0x35e) X(dfnma, 0, 0x35f) X(ceq, 0, 0x3c0) \
  X(mpyhhu, 0, 0x3ce) X(addx, 0, 0x340) X(sfx, 0, 0x341) X(cgx, 0, 0x342) X(bgx, 0, 0x343) X(mpyhha, 0, 0x346) X(mpyhhau, 0, 0x34e) \
  X(fscrrd, 0, 0x398) X(fesd, 0, 0x3b8) X(frds, 0, 0x3b9) X(fscrwr, 0, 0x3ba) X(dftsv, 0, 0x3bf) X(fceq, 0, 0x3c2) X(dfceq, 0, 0x3c3) \
  X(mpy, 0, 0x3c4) X(mpyh, 0, 0x3c5) X(mpyhh, 0, 0x3c6) X(mpys, 0, 0x3c7) X(ceqh, 0, 0x3c8) X(fcmeq, 0, 0x3ca) X(dfcmeq, 0, 0x3cb) \
  X(mpyu, 0, 0x3cc) X(ceqb, 0, 0x3d0) X(fi, 0, 0x3d4) X(heq, 0, 0x3d8) \
  X(cflts, 1, 0x1d8) X(cfltu, 1, 0x1d9) X(csflt, 1, 0x1da) X(cuflt, 1, 0x1db) \
  X(brz, 2, 0x40) X(stqa, 2, 0x41) X(brnz, 2, 0x42) X(brhz, 2, 0x44) X(brhnz, 2, 0x46) X(stqr, 2, 0x47) X(bra, 2, 0x60) \
  X(lqa, 2, 0x61) X(brasl, 2, 0x62) X(br, 2, 0x64) X(fsmbi, 2, 0x65) X(brsl, 2, 0x66) X(lqr, 2, 0x67) X(il, 2, 0x81) \
  X(ilhu, 2, 0x82) X(ilh, 2, 0x83) X(iohl, 2, 0xc1) \
  X(ori, 3, 0x04) X(orhi, 3, 0x05) X(orbi, 3, 0x06) X(sfi, 3, 0x0c) X(sfhi, 3, 0x0d) X(andi, 3, 0x14) X(andhi, 3, 0x15) \
  X(andbi, 3, 0x16) X(ai, 3, 0x1c) X(ahi, 3, 0x1d) X(stqd, 3, 0x24) X(lqd, 3, 0x34) X(xori, 3, 0x44) X(xorhi, 3, 0x45) \
  X(xorbi, 3, 0x46) X(cgti, 3, 0x4c) X(cgthi, 3, 0x4d) X(cgtbi, 3, 0x4e) X(hgti, 3, 0x4f) X(clgti, 3, 0x5c) X(clgthi, 3, 0x5d) \
  X(clgtbi, 3, 0x5e) X(hlgti, 3, 0x5f) X(mpyi, 3, 0x74) X(mpyui, 3, 0x75) X(ceqi, 3, 0x7c) X(ceqhi, 3, 0x7d) X(ceqbi, 3, 0x7e) \
  X(heqi, 3, 0x7f) \
  X(hbra, 4, 0x08) X(hbrr, 4, 0x09) X(ila, 4, 0x21) \
  X(selb, 7, 0x8) X(shufb, 7, 0xb) X(mpya, 7, 0xc) X(fnms, 7, 0xd) X(fma, 7, 0xe) X(fms, 7, 0xf)

namespace ps3rt::spu {

enum class Op : std::uint8_t {
  invalid = 0,
#define X(n, m, v) n,
  SPU_OPS(X)
#undef X
  COUNT
};

struct OpInfo {
  const char* name;
  int magn;
  unsigned value;
};

// Name/format of an op (names with a trailing underscore are printed without it).
const OpInfo& op_info(Op op);
// 2048-entry decode table indexed by word >> 21.
const Op* decode_table();
inline Op decode(std::uint32_t w) { return decode_table()[w >> 21]; }

}  // namespace ps3rt::spu
