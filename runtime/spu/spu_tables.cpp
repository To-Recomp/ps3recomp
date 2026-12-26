// Estimate tables of frest / frsqest (hardware constants of the Cell SPU: 5/6 bit fraction index, 13 bit base + 10 bit step) and the
// opcode decode table.
#include "spu_decode.hpp"
#include "spu_float.hpp"
#include "spu_isa.hpp"

namespace ps3rt::spu {
namespace {
s32 sext_field(u32 v, int bits) { return static_cast<s32>(v << (32 - bits)) >> (32 - bits); }
}  // namespace
namespace fp {

const u32 kFrestFraction[32] = {
    0x7FFBE0, 0x7F87A6, 0x70EF72, 0x708B40, 0x638B12, 0x633AEA, 0x5792C4, 0x574AA0, 0x4CCA7E, 0x4C9262, 0x430A44,
    0x42D62A, 0x3A2E12, 0x39FDFA, 0x3215E4, 0x31F1D2, 0x2AA9BE, 0x2A85AC, 0x23D59A, 0x23BD8E, 0x1D8576, 0x1D8576,
    0x17AD5A, 0x17AD5A, 0x124543, 0x124543, 0x0D392D, 0x0D392D, 0x08851A, 0x08851A, 0x041D07, 0x041D07};

const u32 kFrsqestFraction[64] = {
    0x350160, 0x34E954, 0x2F993D, 0x2F993D, 0x2AA523, 0x2AA523, 0x26190D, 0x26190D, 0x21E4F9, 0x21E4F9, 0x1E00E9, 0x1E00E9, 0x1A5CD9,
    0x1A5CD9, 0x16F8CB, 0x16F8CB, 0x13CCC0, 0x13CCC0, 0x10CCB3, 0x10CCB3, 0x0E00AA, 0x0E00AA, 0x0B58A1, 0x0B58A1, 0x08D498, 0x08D498,
    0x067491, 0x067491, 0x043089, 0x043089, 0x020C83, 0x020C83, 0x7FFDF4, 0x7FD1DE, 0x7859C8, 0x783DBA, 0x71559C, 0x71559C, 0x6AE57C,
    0x6AE57C, 0x64F561, 0x64F561, 0x5F7149, 0x5F7149, 0x5A4D33, 0x5A4D33, 0x55811F, 0x55811F, 0x51050F, 0x51050F, 0x4CC8FE, 0x4CC8FE,
    0x48D0F0, 0x48D0F0, 0x4510E4, 0x4510E4, 0x4180D7, 0x4180D7, 0x3E24CC, 0x3E24CC, 0x3AF4C3, 0x3AF4C3, 0x37E8BA, 0x37E8BA};

}  // namespace fp

namespace {
const OpInfo kInfos[] = {
    {"", 0, 0},
#define X(n, m, v) {#n, m, v},
    SPU_OPS(X)
#undef X
};

struct DecodeTable {
  Op t[2048];
  DecodeTable() {
    for (auto& x : t) x = Op::invalid;
    // every table entry fills the 2^magn 11-bit slots that share its top (11 - magn) bits
    for (unsigned i = 1; i < static_cast<unsigned>(Op::COUNT); i++) {
      const OpInfo& o = kInfos[i];
      for (unsigned k = 0; k < (1u << o.magn); k++) t[(o.value << o.magn) | k] = static_cast<Op>(i);
    }
  }
};
}  // namespace

const OpInfo& op_info(Op op) { return kInfos[static_cast<unsigned>(op)]; }
const Op* decode_table() {
  static const DecodeTable d;
  return d.t;
}

DecodedInsn decode_insn(u32 w) {
  DecodedInsn e;
  const Op op = decode(w);
  const int magn = op_info(op).magn;
  e.op = op;
  e.ra = (w >> 7) & 127;
  e.rb = (w >> 14) & 127;
  e.rc = w & 127;
  e.rt = magn == 7 ? (w >> 21) & 127 : w & 127;
  switch (magn) {
    case 1: e.imm = static_cast<s32>((w >> 14) & 0xFF); break;
    case 2: e.imm = sext_field((w >> 7) & 0xFFFF, 16); break;
    case 3: e.imm = sext_field((w >> 14) & 0x3FF, 10); break;
    case 4: e.imm = static_cast<s32>((w >> 7) & 0x3FFFF); break;
    case 7: e.imm = 0; break;
    default: e.imm = sext_field((w >> 14) & 0x7F, 7); break;
  }
  e.raw = be32(w);  // the word as it sits in memory
  return e;
}

}  // namespace ps3rt::spu
