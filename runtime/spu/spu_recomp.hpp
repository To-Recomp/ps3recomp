// Ahead of time translated SPU code. ps3-gen turns every basic block of the game's embedded SPU images into a function that calls
// Spu::exec<OP> with constant operands. Spu::run() enters a block only while the local store holds exactly the words it was translated
// from, so overlays, self loading kernels and unknown code simply run on the interpreter.
#pragma once
#include <cstddef>

#include "spu_exec.hpp"

namespace ps3rt::spu {

struct Block {
  u32 addr;          // local store address of the first instruction
  u32 len;           // instructions
  const u32* words;  // the `len` words as they sit in the local store (host order load of the big-endian bytes)
  StopReason (*fn)(Spu&, u8* __restrict ls);
  Block* next;       // other images with a block at the same address (set by register_blocks)
};

// Adds `n` blocks (they must stay alive). Not thread safe: call before any SPU runs. Blocks compiled for AVX2 (`avx2`) are dropped on a
// processor without it: their code then runs on the interpreter.
void register_blocks(Block* blocks, std::size_t n, bool avx2 = false);
// The registered block at `pc` whose words match the local store, or null.
const Block* find_block(u32 pc, const u8* ls);
// False when PS3RT_SPU_INTERP=1: everything runs on the interpreter (to compare the two).
bool translated_enabled();

}  // namespace ps3rt::spu

// One instruction of a translated block; `s`, `ls` and `next` are the block function's locals.
#define PS3RT_SPU_I(OP, PC, RAW, RT, RA, RB, RC, IMM) PS3RT_SPU_I_(OP, false, PC, RAW, RT, RA, RB, RC, IMM)
// the same in a block that holds a fp::RoundZero
#define PS3RT_SPU_IZ(OP, PC, RAW, RT, RA, RB, RC, IMM) PS3RT_SPU_I_(OP, true, PC, RAW, RT, RA, RB, RC, IMM)

#define PS3RT_SPU_I_(OP, RZ, PC, RAW, RT, RA, RB, RC, IMM)                                                              \
  {                                                                                                                \
    next = ((PC) + 4) & 0x3FFFC;                                                                                   \
    const ps3rt::spu::StopReason s_ =                                                                              \
        s.exec<ps3rt::spu::Op::OP, RZ>(ps3rt::spu::DecodedInsn{RAW, ps3rt::spu::Op::OP, RT, RA, RB, RC, IMM}, PC, next, ls, false); \
    if (s_ != ps3rt::spu::StopReason::None) return s_;                                                             \
  }
