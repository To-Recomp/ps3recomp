// Decoded-instruction cache of one SPU: one entry per word of the local store. An entry remembers the raw word it was decoded from and
// is trusted only while the local store still holds that word, so nothing has to tell the cache about stores, DMA or program loads.
#pragma once
#include <memory>
#include <vector>

#include "ps3rt/spu.hpp"
#include "spu_isa.hpp"

namespace ps3rt::spu {

struct DecodedInsn {
  u32 raw;      // the local store word as read from memory (big-endian bytes, host order unswapped)
  Op op;
  u8 rt, ra, rb;
  u8 rc;        // RRR forms: third source
  s32 imm;      // RI7/RI10/RI16: sign extended field, RI8/RI18: unsigned field
};

struct DecodeCache {
  std::vector<DecodedInsn> e;
  DecodeCache();
};

// Decodes the instruction word `word` (architectural value, not byte swapped).
DecodedInsn decode_insn(u32 word);

}  // namespace ps3rt::spu
