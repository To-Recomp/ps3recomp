// Cell PPU (PowerPC 64, big endian, AltiVec/VMX with the Cell additions lvlx/lvrx/stvlx/stvrx) instruction decoder.
// The table in ops.def is the single description of the instruction set: the decoder, the assembler-text formatter used by
// the tests and the emitter all derive from it.
#pragma once

#include <cstdint>
#include <string>

namespace ppu
{
enum Flags : uint8_t
{
    F_RC = 1,   // bit 31 is the record bit (adds '.')
    F_OE = 2,   // bit 21 is the overflow-enable bit (adds 'o')
    F_LK = 4,   // bit 31 is link
    F_AA = 8,   // bit 30 is absolute address
    F_NORT = 16, // not covered by the LLVM round-trip test (cache hints, popcntb ...)
    F_CELL = 32, // instruction that exists on the Cell PPU but not in LLVM's PowerPC target
    F_VRC = 64   // AltiVec compare: bit 21 is the record bit
};

enum class Op : uint16_t
{
#define X(id, name, value, mask, flags, fmt) id,
#include "ops.def"
#undef X
    COUNT,
    INVALID = 0xFFFF
};

struct OpInfo
{
    const char* name;
    uint32_t value, mask;
    uint8_t flags;
    const char* fmt;
};

const OpInfo& info(Op op);

struct Insn
{
    Op op = Op::INVALID;
    uint32_t raw = 0;
    uint32_t addr = 0;
    uint8_t d = 0, a = 0, b = 0, c = 0; // 5-bit register fields at IBM bits 6-10, 11-15, 16-20, 21-25
    bool rc = false;   // record form (bit 31 for F_RC, bit 21 for F_VRC)
    bool oe = false;   // overflow-enable form
    bool lk = false;
    bool aa = false;
    int32_t simm = 0;  // D-form signed immediate / displacement (DS-form: already multiplied by 4)
    uint32_t uimm = 0; // 16-bit unsigned immediate
    uint8_t sh5 = 0, mb5 = 0, me5 = 0; // M form
    uint8_t sh6 = 0, mb6 = 0;          // MD/MDS form (me6 of rldicr/rldcr is mb6)
    uint32_t target = 0; // branches: absolute destination (b, bc)
    uint32_t bd = 0;     // raw 16/26 bit displacement field already sign extended, as unsigned
    const OpInfo& i() const { return info(op); }
    bool valid() const { return op != Op::INVALID; }
};

// Decode one instruction word fetched from `addr`. On failure `out.op == Op::INVALID` and false is returned.
bool decode(uint32_t raw, uint32_t addr, Insn& out);

// Assembler text with numeric registers (LLVM / GNU syntax, base mnemonics, no simplified aliases).
std::string format(const Insn& insn);

// Branch classification used by the analysis.
bool is_branch(const Insn& insn);
// An instruction word of `op` whose operand fields (and only those) are filled from `rnd`.
uint32_t encode_random(Op op, uint32_t (*rnd)(void*), void* ctx);
} // namespace ppu
