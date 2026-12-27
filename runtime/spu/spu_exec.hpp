// Semantics of every SPU instruction: Spu::exec<OP>. The interpreter instantiates it with Op::COUNT (the opcode is read from the decoded
// instruction); translated code (spu_recomp.hpp) instantiates it per opcode with constant operands, so the compiler folds the switch.
#pragma once
#include <cmath>
#include <cstdio>
#if (defined(__x86_64__) || defined(__i386__)) && (defined(__GNUC__) || defined(__clang__))
#include <immintrin.h>
#endif

#include "ps3rt/spu.hpp"
#include "spu_decode.hpp"
#include "spu_float.hpp"
#include "spu_isa.hpp"

#if defined(__GNUC__) || defined(__clang__)
#define PS3RT_SPU_LIKELY(x) __builtin_expect(!!(x), 1)
#define PS3RT_SPU_UNLIKELY(x) __builtin_expect(!!(x), 0)
#define PS3RT_SPU_INLINE inline __attribute__((always_inline))
#else
#define PS3RT_SPU_LIKELY(x) (x)
#define PS3RT_SPU_UNLIKELY(x) (x)
#define PS3RT_SPU_INLINE __forceinline
#endif

namespace ps3rt::spu {

namespace ops {

// 128 bit shifts and rotates of the whole register (bit counts as the ISA gives them: left = towards word 0).
inline Quad shl128(const Quad& a, unsigned n) {  // n 0..255
  Quad o;
  const u64 lo = a.d_[0], hi = a.d_[1];
  if (n >= 128) { o.d_[0] = o.d_[1] = 0; }
  else if (n >= 64) { o.d_[1] = lo << (n - 64); o.d_[0] = 0; }
  else if (n) { o.d_[1] = (hi << n) | (lo >> (64 - n)); o.d_[0] = lo << n; }
  else o = a;
  return o;
}
inline Quad shr128(const Quad& a, unsigned n) {  // logical, n 0..255
  Quad o;
  const u64 lo = a.d_[0], hi = a.d_[1];
  if (n >= 128) { o.d_[0] = o.d_[1] = 0; }
  else if (n >= 64) { o.d_[0] = hi >> (n - 64); o.d_[1] = 0; }
  else if (n) { o.d_[0] = (lo >> n) | (hi << (64 - n)); o.d_[1] = hi >> n; }
  else o = a;
  return o;
}
inline Quad rotl128(const Quad& a, unsigned n) {  // n 0..127
  u64 lo = a.d_[0], hi = a.d_[1];
  if (n & 64) { const u64 t = lo; lo = hi; hi = t; }
  n &= 63;
  Quad o;
  if (n) { o.d_[1] = (hi << n) | (lo >> (64 - n)); o.d_[0] = (lo << n) | (hi >> (64 - n)); }
  else { o.d_[0] = lo; o.d_[1] = hi; }
  return o;
}
inline void shl_bits(Quad& q, unsigned n) { q = shl128(q, n); }
inline void rot_bits(Quad& q, unsigned n) { q = rotl128(q, n); }
inline void shr_bits(Quad& q, unsigned n) { q = shr128(q, n); }
PS3RT_SPU_FP_INLINE Quad shl_bytes(const Quad& a, unsigned n) { return shl128(a, n * 8); }   // n 0..31
inline Quad rot_bytes(const Quad& a, unsigned n) { return rotl128(a, n * 8); }  // n 0..15
PS3RT_SPU_FP_INLINE Quad shr_bytes(const Quad& a, unsigned n) { return shr128(a, n * 8); }   // logical, n 0..31

inline Quad ld_q(const u8* ls, u32 la) {
  u64 lo, hi;
  std::memcpy(&lo, ls + la, 8);
  std::memcpy(&hi, ls + la + 8, 8);
  Quad q;
  q.d_[0] = bswap64(hi);
  q.d_[1] = bswap64(lo);
  return q;
}
inline void st_q(u8* ls, u32 la, const Quad& q) {
  const u64 lo = bswap64(q.d_[1]), hi = bswap64(q.d_[0]);
  std::memcpy(ls + la, &lo, 8);
  std::memcpy(ls + la + 8, &hi, 8);
}

// shufb: every byte of the control selects a byte of ra:rb (0..31) or a constant. The registers are reversed, so the byte `c & 31` of the
// concatenation is raw[(c & 31) ^ 15] of the raw bytes of ra followed by those of rb.
inline Quad shufb_scalar(const Quad& A, const Quad& B, const Quad& C) {
  u8 raw[32];
  std::memcpy(raw, A.b_, 16);
  std::memcpy(raw + 16, B.b_, 16);
  Quad o;
  for (int j = 0; j < 16; j++) {
    const u8 c = C.b_[j];
    u8 v = raw[(c ^ 15) & 31];
    if (c & 0x80) v = (c & 0x40) ? ((c & 0x20) ? 0x80 : 0xFF) : 0x00;  // 10x: 00, 110: FF, 111: 80
    o.b_[j] = v;
  }
  return o;
}

#if (defined(__x86_64__) || defined(__i386__)) && (defined(__GNUC__) || defined(__clang__))
#define PS3RT_SHUFB_SSSE3 1
// Same selection with two pshufb: the index (c ^ 15) & 31 picks from ra (bit 4 clear) or rb, the constants come from the top three bits of c.
#if defined(__SSSE3__)
PS3RT_SPU_FP_INLINE  // the translated blocks: clang leaves it a call without this
#else
__attribute__((target("ssse3"))) inline
#endif
Quad shufb_ssse3(const Quad& A, const Quad& B, const Quad& C) {
  const __m128i a = _mm_load_si128(reinterpret_cast<const __m128i*>(A.b_));
  const __m128i b = _mm_load_si128(reinterpret_cast<const __m128i*>(B.b_));
  const __m128i c = _mm_load_si128(reinterpret_cast<const __m128i*>(C.b_));
  const __m128i idx = _mm_and_si128(_mm_xor_si128(c, _mm_set1_epi8(15)), _mm_set1_epi8(31));
  const __m128i high = _mm_and_si128(idx, _mm_set1_epi8(16));                       // 16: the byte comes from rb
  const __m128i ia = _mm_or_si128(idx, _mm_slli_epi16(_mm_and_si128(high, _mm_set1_epi8(16)), 3));  // bit 7: zero that lane
  const __m128i ib = _mm_or_si128(_mm_and_si128(idx, _mm_set1_epi8(15)), _mm_slli_epi16(_mm_xor_si128(high, _mm_set1_epi8(16)), 3));
  __m128i res = _mm_or_si128(_mm_shuffle_epi8(a, ia), _mm_shuffle_epi8(b, ib));
  const __m128i m7 = _mm_cmpgt_epi8(_mm_setzero_si128(), c);                        // control byte 10x, 110 or 111: a constant
  const __m128i t6 = _mm_cmpeq_epi8(_mm_and_si128(c, _mm_set1_epi8(0x40)), _mm_set1_epi8(0x40));
  const __m128i t5 = _mm_cmpeq_epi8(_mm_and_si128(c, _mm_set1_epi8(0x20)), _mm_set1_epi8(0x20));
  const __m128i spec = _mm_and_si128(t6, _mm_xor_si128(_mm_set1_epi8(static_cast<char>(0xFF)), _mm_and_si128(t5, _mm_set1_epi8(0x7F))));  // 00, FF (110), 80 (111)
  res = _mm_or_si128(_mm_and_si128(m7, spec), _mm_andnot_si128(m7, res));
  Quad o;
  _mm_store_si128(reinterpret_cast<__m128i*>(o.b_), res);
  return o;
}
#if !defined(__SSSE3__)
inline bool have_ssse3() {
  static const bool v = __builtin_cpu_supports("ssse3");
  return v;
}
#endif
#endif

// Forced inline: clang (the Windows build) otherwise calls it, and the movie decoders execute it all the time.
PS3RT_SPU_FP_INLINE Quad shufb(const Quad& A, const Quad& B, const Quad& C) {
#if defined(__SSSE3__)
  return shufb_ssse3(A, B, C);  // the translated blocks are compiled for it
#else
#ifdef PS3RT_SHUFB_SSSE3
  if (PS3RT_SPU_LIKELY(have_ssse3())) return shufb_ssse3(A, B, C);
#endif
  return shufb_scalar(A, B, C);
#endif
}

inline u32 clz32(u32 v) {
#if defined(__GNUC__) || defined(__clang__)
  return v ? static_cast<u32>(__builtin_clz(v)) : 32u;
#else
  if (!v) return 32;
  u32 n = 0;
  while (!(v & 0x80000000u)) { v <<= 1; n++; }
  return n;
#endif
}
inline u32 popcnt8(u32 v) {
  v = v - ((v >> 1) & 0x55);
  v = (v & 0x33) + ((v >> 2) & 0x33);
  return (v + (v >> 4)) & 0x0F;
}

constexpr u64 kDefaultNanBits = 0x7FFFFFFFFFFFFFFFull;
inline double dp_in(u64 bits) {  // double precision operand: denormals are treated as zero (sign kept)
  const u64 e = (bits >> 52) & 0x7FF;
  if (e == 0) return fp::bits_to_double(bits & 0x8000000000000000ull);
  return fp::bits_to_double(bits);
}
inline u64 dp_out(double d) {
  if (std::isnan(d)) return kDefaultNanBits;
  return fp::double_to_bits(d);
}

}  // namespace ops

// Executes one instruction. `next` comes in as PC + 4 and goes out as the address of the next instruction. StopReason::None: keep running;
// anything else: run() returns it (this->pc is set).
template <Op SOP, bool RZ>
PS3RT_SPU_INLINE StopReason Spu::exec(const DecodedInsn& d, const u32 PC, u32& next, u8* __restrict const LS, const bool watch) {
  using namespace ops;
  Quad* const r = this->r;
  const u32 npc = next;
#define RT r[d.rt]
#define RA r[d.ra]
#define RB r[d.rb]
#define RC r[d.rc]
#define IMM d.imm
#define UI16 (static_cast<u32>(d.imm) & 0xFFFFu)
#define UI7 (static_cast<u32>(d.imm) & 0x7Fu)
#define UI8 (static_cast<u32>(d.imm) & 0xFFu)
// lane loops over the host lanes: a, b = lanes of ra/rb, t = lane of rt (before the write)
#define W4(expr) { Quad o_; for (int i = 0; i < 4; i++) { const u32 a = RA.w_[i]; const u32 b = RB.w_[i]; const u32 t = RT.w_[i]; (void)a; (void)b; (void)t; o_.w_[i] = static_cast<u32>(expr); } RT = o_; }
#define H8(expr) { Quad o_; for (int i = 0; i < 8; i++) { const u32 a = RA.h_[i]; const u32 b = RB.h_[i]; const u32 t = RT.h_[i]; (void)a; (void)b; (void)t; o_.h_[i] = static_cast<u16>(expr); } RT = o_; }
#define B16(expr) { Quad o_; for (int i = 0; i < 16; i++) { const u32 a = RA.b_[i]; const u32 b = RB.b_[i]; (void)a; (void)b; o_.b_[i] = static_cast<u8>(expr); } RT = o_; }
#define WI(expr) { Quad o_; for (int i = 0; i < 4; i++) { const u32 a = RA.w_[i]; (void)a; o_.w_[i] = static_cast<u32>(expr); } RT = o_; }
#define HI(expr) { Quad o_; for (int i = 0; i < 8; i++) { const u32 a = RA.h_[i]; (void)a; o_.h_[i] = static_cast<u16>(expr); } RT = o_; }
#define BI(expr) { Quad o_; for (int i = 0; i < 16; i++) { const u32 a = RA.b_[i]; (void)a; o_.b_[i] = static_cast<u8>(expr); } RT = o_; }
#define MASKW(c) ((c) ? 0xFFFFFFFFu : 0u)
#define MASKH(c) ((c) ? 0xFFFFu : 0u)
#define MASKB(c) ((c) ? 0xFFu : 0u)
  switch (SOP == Op::COUNT ? d.op : SOP) {
      case Op::invalid: {
        char buf[96];
        std::snprintf(buf, sizeof buf, "illegal SPU instruction 0x%08x at 0x%05x", be32(d.raw), PC);
        pc = PC;
        fault(buf);
        return StopReason::Fault;
      }
      // ---- control ----
      case Op::stop: case Op::stopd: {
        pc = npc;
        stop_code_ = be32(d.raw) & 0x3FFF;
        if (d.op == Op::stopd) return StopReason::Stop;
        if (env_ && env_->on_stop(*this, stop_code_)) { next = pc & 0x3FFFC; break; }
        return StopReason::Stop;
      }
      case Op::lnop: case Op::nop: case Op::hbr: case Op::hbra: case Op::hbrr: case Op::dsync: break;
      case Op::sync: std::atomic_thread_fence(std::memory_order_seq_cst); break;
      case Op::mfspr: case Op::mtspr: {
        char buf[96];
        std::snprintf(buf, sizeof buf, "%s of SPR %u at 0x%05x is not supported", d.op == Op::mfspr ? "mfspr" : "mtspr", d.ra, PC);
        pc = PC;
        fault(buf);
        return StopReason::Fault;
      }
      case Op::rdch: {
        pc = PC;
        u32 v;
        if (!rdch(d.ra, v)) return stop_req_.load() ? StopReason::Terminated : StopReason::Fault;
        RT = Quad::from_words(v, 0, 0, 0);
        break;
      }
      case Op::rchcnt: RT = Quad::from_words(rchcnt(d.ra), 0, 0, 0); break;
      case Op::wrch: {
        pc = PC;
        if (!wrch(d.ra, RT.w(0))) return stop_req_.load() ? StopReason::Terminated : StopReason::Fault;
        break;
      }
      // ---- loads / stores ----
      case Op::lqd: { const u32 la = (RA.w(0) + static_cast<u32>(IMM * 16)) & 0x3FFF0; if (PS3RT_SPU_UNLIKELY(watch)) lswatch(false, la, PC); RT = ld_q(LS, la); break; }
      case Op::lqx: { const u32 la = (RA.w(0) + RB.w(0)) & 0x3FFF0; if (PS3RT_SPU_UNLIKELY(watch)) lswatch(false, la, PC); RT = ld_q(LS, la); break; }
      case Op::lqa: { const u32 la = static_cast<u32>(IMM * 4) & 0x3FFF0; if (PS3RT_SPU_UNLIKELY(watch)) lswatch(false, la, PC); RT = ld_q(LS, la); break; }
      case Op::lqr: { const u32 la = (PC + static_cast<u32>(IMM * 4)) & 0x3FFF0; if (PS3RT_SPU_UNLIKELY(watch)) lswatch(false, la, PC); RT = ld_q(LS, la); break; }
      case Op::stqd: { const u32 la = (RA.w(0) + static_cast<u32>(IMM * 16)) & 0x3FFF0; if (PS3RT_SPU_UNLIKELY(watch)) lswatch(true, la, PC); st_q(LS, la, RT); break; }
      case Op::stqx: { const u32 la = (RA.w(0) + RB.w(0)) & 0x3FFF0; if (PS3RT_SPU_UNLIKELY(watch)) lswatch(true, la, PC); st_q(LS, la, RT); break; }
      case Op::stqa: { const u32 la = static_cast<u32>(IMM * 4) & 0x3FFF0; if (PS3RT_SPU_UNLIKELY(watch)) lswatch(true, la, PC); st_q(LS, la, RT); break; }
      case Op::stqr: { const u32 la = (PC + static_cast<u32>(IMM * 4)) & 0x3FFF0; if (PS3RT_SPU_UNLIKELY(watch)) lswatch(true, la, PC); st_q(LS, la, RT); break; }
      // ---- constants ----
      case Op::il: RT = Quad::splat_w(static_cast<u32>(IMM)); break;
      case Op::ilh: { Quad o; for (int i = 0; i < 8; i++) o.h_[i] = static_cast<u16>(UI16); RT = o; break; }
      case Op::ilhu: RT = Quad::splat_w(UI16 << 16); break;
      case Op::ila: RT = Quad::splat_w(static_cast<u32>(IMM)); break;
      case Op::iohl: WI(RT.w_[i] | UI16) break;
      case Op::fsmbi: { Quad o; for (int i = 0; i < 16; i++) o.set_byte(i, ((UI16 >> (15 - i)) & 1) ? 0xFF : 0); RT = o; break; }
      // ---- word add/sub ----
      case Op::a: W4(a + b) break;
      case Op::ah: H8(a + b) break;
      case Op::ai: WI(a + static_cast<u32>(IMM)) break;
      case Op::ahi: HI(a + static_cast<u32>(IMM)) break;
      case Op::sf: W4(b - a) break;
      case Op::sfh: H8(b - a) break;
      case Op::sfi: WI(static_cast<u32>(IMM) - a) break;
      case Op::sfhi: HI(static_cast<u32>(IMM) - a) break;
      case Op::addx: W4(a + b + (t & 1)) break;
      case Op::sfx: W4(b + ~a + (t & 1)) break;
      case Op::cg: W4((static_cast<u64>(a) + b) >> 32) break;
      case Op::cgx: W4((static_cast<u64>(a) + b + (t & 1)) >> 32) break;
      case Op::bg: W4(b >= a ? 1u : 0u) break;
      case Op::bgx: W4(((static_cast<u64>(b) + static_cast<u32>(~a) + (t & 1)) >> 32) & 1) break;
      // ---- multiply ----
      case Op::mpy: W4(static_cast<s32>(static_cast<s16>(a)) * static_cast<s32>(static_cast<s16>(b))) break;
      case Op::mpyu: W4((a & 0xFFFF) * (b & 0xFFFF)) break;
      case Op::mpyh: W4(static_cast<u32>((static_cast<s32>(static_cast<s16>(a >> 16)) * static_cast<s32>(static_cast<s16>(b))) << 16)) break;
      case Op::mpys: W4(static_cast<u32>((static_cast<s32>(static_cast<s16>(a)) * static_cast<s32>(static_cast<s16>(b))) >> 16)) break;
      case Op::mpyhh: W4(static_cast<s32>(static_cast<s16>(a >> 16)) * static_cast<s32>(static_cast<s16>(b >> 16))) break;
      case Op::mpyhhu: W4((a >> 16) * (b >> 16)) break;
      case Op::mpyhha: W4(t + static_cast<u32>(static_cast<s32>(static_cast<s16>(a >> 16)) * static_cast<s32>(static_cast<s16>(b >> 16)))) break;
      case Op::mpyhhau: W4(t + (a >> 16) * (b >> 16)) break;
      case Op::mpyi: WI(static_cast<u32>(static_cast<s32>(static_cast<s16>(a)) * IMM)) break;
      case Op::mpyui: WI((a & 0xFFFF) * (static_cast<u32>(IMM) & 0xFFFF)) break;
      case Op::mpya: {
        Quad o;
        for (int i = 0; i < 4; i++) o.w_[i] = static_cast<u32>(static_cast<s32>(static_cast<s16>(RA.w_[i])) * static_cast<s32>(static_cast<s16>(RB.w_[i]))) + RC.w_[i];
        RT = o;
        break;
      }
      // ---- logical ----
      case Op::and_: W4(a & b) break;
      case Op::or_: W4(a | b) break;
      case Op::xor_: W4(a ^ b) break;
      case Op::nand: W4(~(a & b)) break;
      case Op::nor: W4(~(a | b)) break;
      case Op::eqv: W4(~(a ^ b)) break;
      case Op::andc: W4(a & ~b) break;
      case Op::orc: W4(a | ~b) break;
      case Op::andi: WI(a & static_cast<u32>(IMM)) break;
      case Op::ori: WI(a | static_cast<u32>(IMM)) break;
      case Op::xori: WI(a ^ static_cast<u32>(IMM)) break;
      case Op::andhi: HI(a & static_cast<u32>(IMM)) break;
      case Op::orhi: HI(a | static_cast<u32>(IMM)) break;
      case Op::xorhi: HI(a ^ static_cast<u32>(IMM)) break;
      case Op::andbi: BI(a & UI8) break;
      case Op::orbi: BI(a | UI8) break;
      case Op::xorbi: BI(a ^ UI8) break;
      case Op::selb: {
        const Quad &A = RA, &B = RB, &C = RC;
        Quad o;
        o.d_[0] = (B.d_[0] & C.d_[0]) | (A.d_[0] & ~C.d_[0]);
        o.d_[1] = (B.d_[1] & C.d_[1]) | (A.d_[1] & ~C.d_[1]);
        RT = o;
        break;
      }
      case Op::shufb: RT = shufb(RA, RB, RC); break;
      // ---- byte ops ----
      case Op::avgb: B16((a + b + 1) >> 1) break;
      case Op::absdb: B16(a > b ? a - b : b - a) break;
      case Op::sumb: {
        Quad o;
        for (int i = 0; i < 4; i++) {
          u32 sa = 0, sb = 0;
          for (int k = 0; k < 4; k++) { sa += RA.b_[4 * i + k]; sb += RB.b_[4 * i + k]; }
          o.w_[i] = (sb << 16) | sa;
        }
        RT = o;
        break;
      }
      case Op::cntb: BI(popcnt8(a)) break;
      case Op::clz: WI(clz32(a)) break;
      case Op::xsbh: HI(static_cast<u32>(static_cast<s8>(a))) break;
      case Op::xshw: WI(static_cast<u32>(static_cast<s16>(a))) break;
      case Op::xswd: { Quad o; for (int i = 0; i < 2; i++) o.set_d(i, static_cast<u64>(static_cast<s64>(static_cast<s32>(RA.w(2 * i + 1))))); RT = o; break; }
      case Op::orx: RT = Quad::from_words(RA.w(0) | RA.w(1) | RA.w(2) | RA.w(3), 0, 0, 0); break;
      case Op::gb: RT = Quad::from_words(((RA.w(0) & 1) << 3) | ((RA.w(1) & 1) << 2) | ((RA.w(2) & 1) << 1) | (RA.w(3) & 1), 0, 0, 0); break;
      case Op::gbh: { u32 v = 0; for (int i = 0; i < 8; i++) v |= (RA.h(i) & 1u) << (7 - i); RT = Quad::from_words(v, 0, 0, 0); break; }
      case Op::gbb: { u32 v = 0; for (int i = 0; i < 16; i++) v |= (RA.byte(i) & 1u) << (15 - i); RT = Quad::from_words(v, 0, 0, 0); break; }
      case Op::fsm: { const u32 m = RA.w(0); Quad o; for (int i = 0; i < 4; i++) o.set_w(i, MASKW((m >> (3 - i)) & 1)); RT = o; break; }
      case Op::fsmh: { const u32 m = RA.w(0); Quad o; for (int i = 0; i < 8; i++) o.set_h(i, static_cast<u16>(MASKH((m >> (7 - i)) & 1))); RT = o; break; }
      case Op::fsmb: { const u32 m = RA.w(0); Quad o; for (int i = 0; i < 16; i++) o.set_byte(i, static_cast<u8>(MASKB((m >> (15 - i)) & 1))); RT = o; break; }
      // ---- compare ----
      case Op::ceq: W4(MASKW(a == b)) break;
      case Op::ceqh: H8(MASKH(a == b)) break;
      case Op::ceqb: B16(MASKB(a == b)) break;
      case Op::ceqi: WI(MASKW(a == static_cast<u32>(IMM))) break;
      case Op::ceqhi: HI(MASKH(a == (static_cast<u32>(IMM) & 0xFFFF))) break;
      case Op::ceqbi: BI(MASKB(a == (UI8))) break;
      case Op::cgt: W4(MASKW(static_cast<s32>(a) > static_cast<s32>(b))) break;
      case Op::cgth: H8(MASKH(static_cast<s16>(a) > static_cast<s16>(b))) break;
      case Op::cgtb: B16(MASKB(static_cast<s8>(a) > static_cast<s8>(b))) break;
      case Op::cgti: WI(MASKW(static_cast<s32>(a) > IMM)) break;
      case Op::cgthi: HI(MASKH(static_cast<s16>(a) > static_cast<s16>(IMM))) break;
      case Op::cgtbi: BI(MASKB(static_cast<s8>(a) > static_cast<s8>(UI8))) break;
      case Op::clgt: W4(MASKW(a > b)) break;
      case Op::clgth: H8(MASKH(a > b)) break;
      case Op::clgtb: B16(MASKB(a > b)) break;
      case Op::clgti: WI(MASKW(a > static_cast<u32>(IMM))) break;
      case Op::clgthi: HI(MASKH(a > (static_cast<u32>(IMM) & 0xFFFF))) break;
      case Op::clgtbi: BI(MASKB(a > UI8)) break;
      case Op::heq: if (RA.w(0) == RB.w(0)) { pc = npc; stop_code_ = 0; return StopReason::Halt; } break;
      case Op::heqi: if (static_cast<s32>(RA.w(0)) == IMM) { pc = npc; stop_code_ = 0; return StopReason::Halt; } break;
      case Op::hgt: if (static_cast<s32>(RA.w(0)) > static_cast<s32>(RB.w(0))) { pc = npc; stop_code_ = 0; return StopReason::Halt; } break;
      case Op::hgti: if (static_cast<s32>(RA.w(0)) > IMM) { pc = npc; stop_code_ = 0; return StopReason::Halt; } break;
      case Op::hlgt: if (RA.w(0) > RB.w(0)) { pc = npc; stop_code_ = 0; return StopReason::Halt; } break;
      case Op::hlgti: if (RA.w(0) > static_cast<u32>(IMM)) { pc = npc; stop_code_ = 0; return StopReason::Halt; } break;
      // ---- shifts and rotates (word / halfword) ----
      case Op::shl: W4((b & 0x3F) > 31 ? 0u : a << (b & 0x3F)) break;
      case Op::rot: W4((a << (b & 31)) | (b & 31 ? a >> (32 - (b & 31)) : 0)) break;
      case Op::rotm: W4(((0u - b) & 0x3F) > 31 ? 0u : a >> ((0u - b) & 0x3F)) break;
      case Op::rotma: W4(((0u - b) & 0x3F) > 31 ? static_cast<u32>(static_cast<s32>(a) >> 31) : static_cast<u32>(static_cast<s32>(a) >> ((0u - b) & 0x3F))) break;
      case Op::shli: WI((UI7 & 0x3F) > 31 ? 0u : a << (UI7 & 0x3F)) break;
      case Op::roti: WI((a << (UI7 & 31)) | (UI7 & 31 ? a >> (32 - (UI7 & 31)) : 0)) break;
      case Op::rotmi: WI(((0u - static_cast<u32>(IMM)) & 0x3F) > 31 ? 0u : a >> ((0u - static_cast<u32>(IMM)) & 0x3F)) break;
      case Op::rotmai: WI(((0u - static_cast<u32>(IMM)) & 0x3F) > 31 ? static_cast<u32>(static_cast<s32>(a) >> 31) : static_cast<u32>(static_cast<s32>(a) >> ((0u - static_cast<u32>(IMM)) & 0x3F))) break;
      case Op::shlh: H8((b & 0x1F) > 15 ? 0u : (a << (b & 0x1F)) & 0xFFFF) break;
      case Op::roth: H8((a << (b & 15)) | (a >> ((16 - (b & 15)) & 15))) break;
      case Op::rothm: H8(((0u - b) & 0x1F) > 15 ? 0u : a >> ((0u - b) & 0x1F)) break;
      case Op::rotmah: H8(((0u - b) & 0x1F) > 15 ? static_cast<u32>(static_cast<s16>(a) >> 15) : static_cast<u32>(static_cast<s16>(a) >> ((0u - b) & 0x1F))) break;
      case Op::shlhi: HI((UI7 & 0x1F) > 15 ? 0u : (a << (UI7 & 0x1F)) & 0xFFFF) break;
      case Op::rothi: HI(((a << (UI7 & 15)) | (a >> ((16 - (UI7 & 15)) & 15))) & 0xFFFF) break;
      case Op::rothmi: HI(((0u - static_cast<u32>(IMM)) & 0x1F) > 15 ? 0u : a >> ((0u - static_cast<u32>(IMM)) & 0x1F)) break;
      case Op::rotmahi: HI(((0u - static_cast<u32>(IMM)) & 0x1F) > 15 ? static_cast<u32>(static_cast<s16>(a) >> 15) : static_cast<u32>(static_cast<s16>(a) >> ((0u - static_cast<u32>(IMM)) & 0x1F))) break;
      // ---- quadword shifts and rotates ----
      case Op::shlqbi: { Quad o = RA; shl_bits(o, RB.w(0) & 7); RT = o; break; }
      case Op::shlqbii: { Quad o = RA; shl_bits(o, UI7 & 7); RT = o; break; }
      case Op::rotqbi: { Quad o = RA; rot_bits(o, RB.w(0) & 7); RT = o; break; }
      case Op::rotqbii: { Quad o = RA; rot_bits(o, UI7 & 7); RT = o; break; }
      case Op::rotqmbi: { Quad o = RA; shr_bits(o, (0u - RB.w(0)) & 7); RT = o; break; }
      case Op::rotqmbii: { Quad o = RA; shr_bits(o, (0u - static_cast<u32>(IMM)) & 7); RT = o; break; }
      case Op::shlqby: { const u32 s = RB.w(0) & 0x1F; RT = shl_bytes(RA, s); break; }
      case Op::shlqbyi: RT = shl_bytes(RA, UI7 & 0x1F); break;
      case Op::shlqbybi: RT = shl_bytes(RA, (RB.w(0) >> 3) & 0x1F); break;
      case Op::rotqby: RT = rot_bytes(RA, RB.w(0) & 0xF); break;
      case Op::rotqbyi: RT = rot_bytes(RA, UI7 & 0xF); break;
      case Op::rotqbybi: RT = rot_bytes(RA, (RB.w(0) >> 3) & 0xF); break;
      case Op::rotqmby: RT = shr_bytes(RA, (0u - RB.w(0)) & 0x1F); break;
      case Op::rotqmbyi: RT = shr_bytes(RA, (0u - static_cast<u32>(IMM)) & 0x1F); break;
      case Op::rotqmbybi: RT = shr_bytes(RA, (0u - (RB.w(0) >> 3)) & 0x1F); break;
      // ---- insertion controls ----
      case Op::cbd: case Op::cbx: case Op::chd: case Op::chx: case Op::cwd: case Op::cwx: case Op::cdd: case Op::cdx: {
        const bool x = d.op == Op::cbx || d.op == Op::chx || d.op == Op::cwx || d.op == Op::cdx;
        const u32 addr = RA.w(0) + (x ? RB.w(0) : static_cast<u32>(IMM));
        Quad o;
        for (int i = 0; i < 16; i++) o.set_byte(i, static_cast<u8>(0x10 + i));
        switch (d.op) {
          case Op::cbd: case Op::cbx: o.set_byte(addr & 0xF, 0x03); break;
          case Op::chd: case Op::chx: { const u32 t = addr & 0xE; o.set_byte(t, 0x02); o.set_byte(t + 1, 0x03); break; }
          case Op::cwd: case Op::cwx: { const u32 t = addr & 0xC; for (int k = 0; k < 4; k++) o.set_byte(t + k, static_cast<u8>(k)); break; }
          default: { const u32 t = addr & 0x8; for (int k = 0; k < 8; k++) o.set_byte(t + k, static_cast<u8>(k)); break; }
        }
        RT = o;
        break;
      }
      // ---- branches ----
      case Op::br: next = (PC + static_cast<u32>(IMM * 4)) & 0x3FFFC; break;
      case Op::bra: next = static_cast<u32>(IMM * 4) & 0x3FFFC; break;
      case Op::brsl: RT = Quad::from_words(npc, 0, 0, 0); next = (PC + static_cast<u32>(IMM * 4)) & 0x3FFFC; break;
      case Op::brasl: RT = Quad::from_words(npc, 0, 0, 0); next = static_cast<u32>(IMM * 4) & 0x3FFFC; break;
      case Op::brz: if (RT.w(0) == 0) next = (PC + static_cast<u32>(IMM * 4)) & 0x3FFFC; break;
      case Op::brnz: if (RT.w(0) != 0) next = (PC + static_cast<u32>(IMM * 4)) & 0x3FFFC; break;
      case Op::brhz: if ((RT.w(0) & 0xFFFF) == 0) next = (PC + static_cast<u32>(IMM * 4)) & 0x3FFFC; break;
      case Op::brhnz: if ((RT.w(0) & 0xFFFF) != 0) next = (PC + static_cast<u32>(IMM * 4)) & 0x3FFFC; break;
      case Op::bi: next = RA.w(0) & 0x3FFFC; break;
      case Op::bisl: { const u32 tgt = RA.w(0) & 0x3FFFC; RT = Quad::from_words(npc, 0, 0, 0); next = tgt; break; }
      case Op::biz: if (RT.w(0) == 0) next = RA.w(0) & 0x3FFFC; break;
      case Op::binz: if (RT.w(0) != 0) next = RA.w(0) & 0x3FFFC; break;
      case Op::bihz: if ((RT.w(0) & 0xFFFF) == 0) next = RA.w(0) & 0x3FFFC; break;
      case Op::bihnz: if ((RT.w(0) & 0xFFFF) != 0) next = RA.w(0) & 0x3FFFC; break;
      case Op::iret: next = srr0_ & 0x3FFFC; break;
      case Op::bisled: {
        pc = PC;
        std::unique_lock<std::mutex> lk(m_);
        const bool ev = (event_status_locked() & ev_mask_) != 0;
        lk.unlock();
        if (ev) { const u32 tgt = RA.w(0) & 0x3FFFC; RT = Quad::from_words(npc, 0, 0, 0); next = tgt; }
        break;
      }
      // ---- single precision ----
#ifdef PS3RT_SPU_FP_HOST
// RZ: the block holds a fp::RoundZero; the scalar fallback needs the default rounding mode again
#define PS3RT_SPU_ARITH(KIND, C, SCALAR)                                                        \
  {                                                                                             \
    if constexpr (RZ) {                                                                         \
      u32 o_[4];                                                                                \
      if (PS3RT_SPU_LIKELY(fp::host_arith4<fp::Arith::KIND>(RA.w_, RB.w_, C, o_))) {            \
        std::memcpy(RT.w_, o_, 16);                                                             \
        break;                                                                                  \
      }                                                                                         \
      const unsigned csr_ = _mm_getcsr();                                                       \
      asm volatile("" ::: "memory");                                                            \
      _mm_setcsr(csr_ & ~0xE040u);                                                              \
      Quad q_;                                                                                  \
      for (int i = 0; i < 4; i++) q_.w_[i] = SCALAR;                                            \
      RT = q_;                                                                                  \
      asm volatile("" ::: "memory");                                                            \
      _mm_setcsr(csr_);                                                                         \
      break;                                                                                    \
    }                                                                                           \
    Quad q_;                                                                                    \
    for (int i = 0; i < 4; i++) q_.w_[i] = SCALAR;                                              \
    RT = q_;                                                                                    \
    break;                                                                                      \
  }
#else
#define PS3RT_SPU_ARITH(KIND, C, SCALAR)           \
  {                                                \
    Quad q_;                                       \
    for (int i = 0; i < 4; i++) q_.w_[i] = SCALAR; \
    RT = q_;                                       \
    break;                                         \
  }
#endif
      case Op::fa: PS3RT_SPU_ARITH(add, RB.w_, fp::fa(RA.w_[i], RB.w_[i]))
      case Op::fs: PS3RT_SPU_ARITH(sub, RB.w_, fp::fs(RA.w_[i], RB.w_[i]))
      case Op::fm: PS3RT_SPU_ARITH(mul, RB.w_, fp::fm(RA.w_[i], RB.w_[i]))
      case Op::fma: PS3RT_SPU_ARITH(madd, RC.w_, fp::fma_(RA.w_[i], RB.w_[i], RC.w_[i]))
      case Op::fms: PS3RT_SPU_ARITH(msub, RC.w_, fp::fms_(RA.w_[i], RB.w_[i], RC.w_[i]))
      case Op::fnms: PS3RT_SPU_ARITH(nmsub, RC.w_, fp::fnms_(RA.w_[i], RB.w_[i], RC.w_[i]))
#undef PS3RT_SPU_ARITH
      case Op::fceq: W4(MASKW(fp::feq(a, b))) break;
      case Op::fcmeq: W4(MASKW(fp::fmeq(a, b))) break;
      case Op::fcgt: W4(MASKW(fp::fgt(a, b))) break;
      case Op::fcmgt: W4(MASKW(fp::fmgt(a, b))) break;
      case Op::frest: WI(fp::frest(a)) break;
      case Op::frsqest: WI(fp::frsqest(a)) break;
      case Op::fi: W4(fp::fi(a, b)) break;
      case Op::cflts: WI(fp::cflts(a, UI8)) break;
      case Op::cfltu: WI(fp::cfltu(a, UI8)) break;
      case Op::csflt: WI(fp::csflt(a, UI8)) break;
      case Op::cuflt: WI(fp::cuflt(a, UI8)) break;
      case Op::fscrrd: RT = Quad::from_words(fpscr[0], fpscr[1], fpscr[2], fpscr[3]); break;
      case Op::fscrwr:
        for (int i = 0; i < 4; i++) fpscr[i] = RA.w(i);
        if (fpscr[0] & 0x0F00u) {  // rounding mode bits of the double precision slices: only round to nearest even is implemented
          char buf[96];
          std::snprintf(buf, sizeof buf, "fscrwr: non-default double precision rounding mode 0x%08x at 0x%05x is not implemented", fpscr[0], PC);
          pc = PC;
          fault(buf);
          return StopReason::Fault;
        }
        break;
      // ---- double precision ----
      case Op::dfa: case Op::dfs: case Op::dfm: {
        Quad o;
        for (int i = 0; i < 2; i++) {
          const double x = dp_in(RA.d(i)), y = dp_in(RB.d(i));
          double v = d.op == Op::dfa ? x + y : d.op == Op::dfs ? x - y : x * y;
          o.set_d(i, dp_out(v));
        }
        RT = o;
        break;
      }
      case Op::dfma: case Op::dfms: case Op::dfnms: case Op::dfnma: {
        Quad o;
        for (int i = 0; i < 2; i++) {
          const double x = dp_in(RA.d(i)), y = dp_in(RB.d(i)), z = dp_in(RT.d(i));
          double v;
          switch (d.op) {
            case Op::dfma: v = std::fma(x, y, z); break;
            case Op::dfms: v = std::fma(x, y, -z); break;
            case Op::dfnms: v = std::fma(-x, y, z); break;
            default: v = -std::fma(x, y, z); break;
          }
          o.set_d(i, dp_out(v));
        }
        RT = o;
        break;
      }
      case Op::dfceq: case Op::dfcmeq: case Op::dfcgt: case Op::dfcmgt: {
        Quad o;
        for (int i = 0; i < 2; i++) {
          double x = dp_in(RA.d(i)), y = dp_in(RB.d(i));
          if (d.op == Op::dfcmeq || d.op == Op::dfcmgt) { x = std::fabs(x); y = std::fabs(y); }
          const bool c = (d.op == Op::dfceq || d.op == Op::dfcmeq) ? x == y : x > y;
          o.set_d(i, c ? ~0ull : 0ull);
        }
        RT = o;
        break;
      }
      case Op::fesd: {
        Quad o;
        for (int i = 0; i < 2; i++) o.set_d(i, dp_out(static_cast<double>(fp::to_d(RA.w(2 * i)))));
        // single precision source words use the SPU float format; exponent 255 values are finite there but infinity/NaN in IEEE double
        RT = o;
        break;
      }
      case Op::frds: {
        Quad o = Quad::zero();
        for (int i = 0; i < 2; i++) {
          // double -> single: round to nearest even; the SPU single format has no infinities/denormals: overflow clamps to the largest
          // magnitude (exponent 255 is ordinary there, but a value that does not fit float is clamped like the arithmetic does) and denormals are +0
          const double dv = dp_in(RA.d(i));
          const u32 sign = (RA.d(i) >> 63) ? 0x80000000u : 0u;
          u32 out;
          if (std::isnan(dv) || std::isinf(dv)) out = sign | 0x7FFFFFFFu;
          else {
            const float f = static_cast<float>(dv);
            u32 bits;
            std::memcpy(&bits, &f, 4);
            out = std::isinf(f) ? (sign | 0x7FFFFFFFu) : (((bits >> 23) & 0xFF) == 0 ? 0u : bits);
          }
          o.set_w(2 * i, out);
        }
        RT = o;
        break;
      }
      case Op::dftsv: {
        char buf[96];
        std::snprintf(buf, sizeof buf, "dftsv (double test special value, imm7=0x%02x) at 0x%05x is not implemented", UI7, PC);
        pc = PC;
        fault(buf);
        return StopReason::Fault;
      }
      case Op::COUNT: break;
  }
  return StopReason::None;
#undef RT
#undef RA
#undef RB
#undef RC
#undef IMM
#undef UI16
#undef UI7
#undef UI8
#undef W4
#undef H8
#undef B16
#undef WI
#undef HI
#undef BI
#undef MASKW
#undef MASKH
#undef MASKB
}

}  // namespace ps3rt::spu
