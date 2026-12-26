// SPU instruction interpreter. Registers are 16 byte arrays in architectural (big-endian) order, see include/ps3rt/spu.hpp.
#include <chrono>
#include <cmath>
#include <cstdio>

#include "ps3rt/spu.hpp"
#include "ps3rt/timed_wait.hpp"
#include "spu_float.hpp"
#include "spu_isa.hpp"

namespace ps3rt::spu {

namespace {

inline s32 sext(u32 v, int bits) { return static_cast<s32>(v << (32 - bits)) >> (32 - bits); }
inline u32 splat16(u32 v) { return (v & 0xFFFFu) | (v << 16); }
inline u32 splat8(u32 v) { v &= 0xFF; return v | (v << 8) | (v << 16) | (v << 24); }

// 128 bit shifts/rotates by bits (0..7) and bytes
inline void shl_bits(Quad& q, unsigned n) {
  if (!n) return;
  const u64 hi = q.d(0), lo = q.d(1);
  q.set_d(0, (hi << n) | (lo >> (64 - n)));
  q.set_d(1, lo << n);
}
inline void rot_bits(Quad& q, unsigned n) {
  if (!n) return;
  const u64 hi = q.d(0), lo = q.d(1);
  q.set_d(0, (hi << n) | (lo >> (64 - n)));
  q.set_d(1, (lo << n) | (hi >> (64 - n)));
}
inline void shr_bits(Quad& q, unsigned n) {
  if (!n) return;
  const u64 hi = q.d(0), lo = q.d(1);
  q.set_d(0, hi >> n);
  q.set_d(1, (lo >> n) | (hi << (64 - n)));
}
inline Quad shl_bytes(const Quad& a, unsigned n) {  // n 0..31
  Quad o = Quad::zero();
  for (unsigned i = 0; i < 16; i++) o.b[i] = (i + n < 16) ? a.b[i + n] : 0;
  return o;
}
inline Quad rot_bytes(const Quad& a, unsigned n) {
  Quad o;
  for (unsigned i = 0; i < 16; i++) o.b[i] = a.b[(i + n) & 15];
  return o;
}
inline Quad shr_bytes(const Quad& a, unsigned n) {  // logical, n 0..31
  Quad o = Quad::zero();
  for (unsigned i = 0; i < 16; i++) o.b[i] = (i >= n) ? a.b[i - n] : 0;
  return o;
}

inline u32 clz32(u32 v) {
  if (!v) return 32;
  u32 n = 0;
  while (!(v & 0x80000000u)) { v <<= 1; n++; }
  return n;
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

}  // namespace

StopReason Spu::run(u64 max_insns) {
  const Op* const tab = decode_table();
  u8* const LS = ls_.data();
  u32 PC = pc & 0x3FFFC;
  u64 n = 0;
  StopReason result = StopReason::None;

#define RT r[rt]
#define RA r[ra]
#define RB r[rb]
// lane loops: a, b = lanes of ra/rb, t = lane of rt (before the write)
#define W4(expr) { Quad o_; for (int i = 0; i < 4; i++) { const u32 a = RA.w(i); const u32 b = RB.w(i); const u32 t = RT.w(i); (void)a; (void)b; (void)t; o_.set_w(i, static_cast<u32>(expr)); } RT = o_; }
#define H8(expr) { Quad o_; for (int i = 0; i < 8; i++) { const u32 a = RA.h(i); const u32 b = RB.h(i); const u32 t = RT.h(i); (void)a; (void)b; (void)t; o_.set_h(i, static_cast<u16>(expr)); } RT = o_; }
#define B16(expr) { Quad o_; for (int i = 0; i < 16; i++) { const u32 a = RA.b[i]; const u32 b = RB.b[i]; (void)a; (void)b; o_.b[i] = static_cast<u8>(expr); } RT = o_; }
#define WI(expr) { Quad o_; for (int i = 0; i < 4; i++) { const u32 a = RA.w(i); (void)a; o_.set_w(i, static_cast<u32>(expr)); } RT = o_; }
#define HI(expr) { Quad o_; for (int i = 0; i < 8; i++) { const u32 a = RA.h(i); (void)a; o_.set_h(i, static_cast<u16>(expr)); } RT = o_; }
#define BI(expr) { Quad o_; for (int i = 0; i < 16; i++) { const u32 a = RA.b[i]; (void)a; o_.b[i] = static_cast<u8>(expr); } RT = o_; }
#define MASKW(c) ((c) ? 0xFFFFFFFFu : 0u)
#define MASKH(c) ((c) ? 0xFFFFu : 0u)
#define MASKB(c) ((c) ? 0xFFu : 0u)

  for (;;) {
    if (max_insns && n >= max_insns) break;
    if ((n & 0xFF) == 0) {
      if (stop_req_.load(std::memory_order_relaxed)) { result = StopReason::Terminated; break; }
      if (pause_req_.load(std::memory_order_relaxed)) {
        std::unique_lock<std::mutex> lk(m_);
        while (pause_req_.load() && !stop_req_.load()) timed_wait(cv_, lk, std::chrono::milliseconds(1));
        if (stop_req_.load()) { result = StopReason::Terminated; break; }
      }
    }
    if (lsw_hi_) ring_[ring_i_++ & 255] = PC;
    const u32 w = [&] { u32 v; std::memcpy(&v, LS + PC, 4); return be32(v); }();
    const Op op = tab[w >> 21];
    const unsigned rt = w & 127, ra = (w >> 7) & 127, rb = (w >> 14) & 127, rc = w & 127, rt4 = (w >> 21) & 127;
    const u32 npc = (PC + 4) & 0x3FFFC;
    u32 next = npc;
    n++;
    const s32 si10 = sext((w >> 14) & 0x3FF, 10);
    const s32 si16 = sext((w >> 7) & 0xFFFF, 16);
    const u32 i16 = (w >> 7) & 0xFFFF;
    const u32 i7 = (w >> 14) & 0x7F;
    const s32 si7 = sext(i7, 7);
    const u32 i8 = (w >> 14) & 0xFF;
    switch (op) {
      case Op::invalid: {
        char buf[96];
        std::snprintf(buf, sizeof buf, "illegal SPU instruction 0x%08x at 0x%05x", w, PC);
        pc = PC;
        fault(buf);
        return StopReason::Fault;
      }
      // ---- control ----
      case Op::stop: case Op::stopd: {
        pc = npc;
        icount_ += n;
        if (op == Op::stopd) { stop_code_ = w & 0x3FFF; return StopReason::Stop; }
        stop_code_ = w & 0x3FFF;
        if (env_ && env_->on_stop(*this, stop_code_)) { PC = pc & 0x3FFFC; n = 0; continue; }
        return StopReason::Stop;
      }
      case Op::lnop: case Op::nop: case Op::hbr: case Op::hbra: case Op::hbrr: case Op::dsync: break;
      case Op::sync: std::atomic_thread_fence(std::memory_order_seq_cst); break;
      case Op::mfspr: case Op::mtspr: {
        char buf[96];
        std::snprintf(buf, sizeof buf, "%s of SPR %u at 0x%05x is not supported", op == Op::mfspr ? "mfspr" : "mtspr", ra, PC);
        pc = PC;
        fault(buf);
        return StopReason::Fault;
      }
      case Op::rdch: {
        pc = PC;
        u32 v;
        if (!rdch(ra, v)) { icount_ += n; return stop_req_.load() ? StopReason::Terminated : StopReason::Fault; }
        RT = Quad::from_words(v, 0, 0, 0);
        break;
      }
      case Op::rchcnt: RT = Quad::from_words(rchcnt(ra), 0, 0, 0); break;
      case Op::wrch: {
        pc = PC;
        if (!wrch(ra, RT.w(0))) { icount_ += n; return stop_req_.load() ? StopReason::Terminated : StopReason::Fault; }
        break;
      }
      // ---- loads / stores ----
      case Op::lqd: { const u32 la = (RA.w(0) + static_cast<u32>(si10 * 16)) & 0x3FFF0; if (lsw_hi_) lswatch(false, la, PC); RT = ls_rq(la); break; }
      case Op::lqx: { const u32 la = (RA.w(0) + RB.w(0)) & 0x3FFF0; if (lsw_hi_) lswatch(false, la, PC); RT = ls_rq(la); break; }
      case Op::lqa: { const u32 la = static_cast<u32>(si16 * 4) & 0x3FFF0; if (lsw_hi_) lswatch(false, la, PC); RT = ls_rq(la); break; }
      case Op::lqr: { const u32 la = (PC + static_cast<u32>(si16 * 4)) & 0x3FFF0; if (lsw_hi_) lswatch(false, la, PC); RT = ls_rq(la); break; }
      case Op::stqd: { const u32 la = (RA.w(0) + static_cast<u32>(si10 * 16)) & 0x3FFF0; if (lsw_hi_) lswatch(true, la, PC); ls_wq(la, RT); break; }
      case Op::stqx: { const u32 la = (RA.w(0) + RB.w(0)) & 0x3FFF0; if (lsw_hi_) lswatch(true, la, PC); ls_wq(la, RT); break; }
      case Op::stqa: { const u32 la = static_cast<u32>(si16 * 4) & 0x3FFF0; if (lsw_hi_) lswatch(true, la, PC); ls_wq(la, RT); break; }
      case Op::stqr: { const u32 la = (PC + static_cast<u32>(si16 * 4)) & 0x3FFF0; if (lsw_hi_) lswatch(true, la, PC); ls_wq(la, RT); break; }
      // ---- constants ----
      case Op::il: RT = Quad::splat_w(static_cast<u32>(si16)); break;
      case Op::ilh: { Quad o; for (int i = 0; i < 8; i++) o.set_h(i, static_cast<u16>(i16)); RT = o; break; }
      case Op::ilhu: RT = Quad::splat_w(i16 << 16); break;
      case Op::ila: RT = Quad::splat_w((w >> 7) & 0x3FFFF); break;
      case Op::iohl: WI(RT.w(i) | i16) break;
      case Op::fsmbi: { Quad o; for (int i = 0; i < 16; i++) o.b[i] = ((i16 >> (15 - i)) & 1) ? 0xFF : 0; RT = o; break; }
      // ---- word add/sub ----
      case Op::a: W4(a + b) break;
      case Op::ah: H8(a + b) break;
      case Op::ai: WI(a + static_cast<u32>(si10)) break;
      case Op::ahi: HI(a + static_cast<u32>(si10)) break;
      case Op::sf: W4(b - a) break;
      case Op::sfh: H8(b - a) break;
      case Op::sfi: WI(static_cast<u32>(si10) - a) break;
      case Op::sfhi: HI(static_cast<u32>(si10) - a) break;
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
      case Op::mpyi: WI(static_cast<u32>(static_cast<s32>(static_cast<s16>(a)) * si10)) break;
      case Op::mpyui: WI((a & 0xFFFF) * (static_cast<u32>(si10) & 0xFFFF)) break;
      case Op::mpya: {
        Quad o;
        for (int i = 0; i < 4; i++)
          o.set_w(i, static_cast<u32>(static_cast<s32>(static_cast<s16>(RA.w(i))) * static_cast<s32>(static_cast<s16>(RB.w(i)))) + r[rc].w(i));
        r[rt4] = o;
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
      case Op::andi: WI(a & static_cast<u32>(si10)) break;
      case Op::ori: WI(a | static_cast<u32>(si10)) break;
      case Op::xori: WI(a ^ static_cast<u32>(si10)) break;
      case Op::andhi: HI(a & static_cast<u32>(si10)) break;
      case Op::orhi: HI(a | static_cast<u32>(si10)) break;
      case Op::xorhi: HI(a ^ static_cast<u32>(si10)) break;
      case Op::andbi: BI(a & i8) break;
      case Op::orbi: BI(a | i8) break;
      case Op::xorbi: BI(a ^ i8) break;
      case Op::selb: {
        Quad o;
        for (int i = 0; i < 16; i++) o.b[i] = static_cast<u8>((r[rb].b[i] & r[rc].b[i]) | (r[ra].b[i] & ~r[rc].b[i]));
        r[rt4] = o;
        break;
      }
      case Op::shufb: {
        Quad o;
        const Quad A = r[ra], B = r[rb], C = r[rc];
        for (int i = 0; i < 16; i++) {
          const u8 c = C.b[i];
          if ((c & 0xC0) == 0x80) o.b[i] = 0x00;
          else if ((c & 0xE0) == 0xC0) o.b[i] = 0xFF;
          else if ((c & 0xE0) == 0xE0) o.b[i] = 0x80;
          else { const unsigned k = c & 0x1F; o.b[i] = k < 16 ? A.b[k] : B.b[k - 16]; }
        }
        r[rt4] = o;
        break;
      }
      // ---- byte ops ----
      case Op::avgb: B16((a + b + 1) >> 1) break;
      case Op::absdb: B16(a > b ? a - b : b - a) break;
      case Op::sumb: {
        Quad o;
        for (int i = 0; i < 4; i++) {
          u32 sa = 0, sb = 0;
          for (int k = 0; k < 4; k++) { sa += RA.b[4 * i + k]; sb += RB.b[4 * i + k]; }
          o.set_w(i, (sb << 16) | sa);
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
      case Op::gbb: { u32 v = 0; for (int i = 0; i < 16; i++) v |= (RA.b[i] & 1u) << (15 - i); RT = Quad::from_words(v, 0, 0, 0); break; }
      case Op::fsm: { const u32 m = RA.w(0); Quad o; for (int i = 0; i < 4; i++) o.set_w(i, MASKW((m >> (3 - i)) & 1)); RT = o; break; }
      case Op::fsmh: { const u32 m = RA.w(0); Quad o; for (int i = 0; i < 8; i++) o.set_h(i, static_cast<u16>(MASKH((m >> (7 - i)) & 1))); RT = o; break; }
      case Op::fsmb: { const u32 m = RA.w(0); Quad o; for (int i = 0; i < 16; i++) o.b[i] = static_cast<u8>(MASKB((m >> (15 - i)) & 1)); RT = o; break; }
      // ---- compare ----
      case Op::ceq: W4(MASKW(a == b)) break;
      case Op::ceqh: H8(MASKH(a == b)) break;
      case Op::ceqb: B16(MASKB(a == b)) break;
      case Op::ceqi: WI(MASKW(a == static_cast<u32>(si10))) break;
      case Op::ceqhi: HI(MASKH(a == (static_cast<u32>(si10) & 0xFFFF))) break;
      case Op::ceqbi: BI(MASKB(a == (i8))) break;
      case Op::cgt: W4(MASKW(static_cast<s32>(a) > static_cast<s32>(b))) break;
      case Op::cgth: H8(MASKH(static_cast<s16>(a) > static_cast<s16>(b))) break;
      case Op::cgtb: B16(MASKB(static_cast<s8>(a) > static_cast<s8>(b))) break;
      case Op::cgti: WI(MASKW(static_cast<s32>(a) > si10)) break;
      case Op::cgthi: HI(MASKH(static_cast<s16>(a) > static_cast<s16>(si10))) break;
      case Op::cgtbi: BI(MASKB(static_cast<s8>(a) > static_cast<s8>(i8))) break;
      case Op::clgt: W4(MASKW(a > b)) break;
      case Op::clgth: H8(MASKH(a > b)) break;
      case Op::clgtb: B16(MASKB(a > b)) break;
      case Op::clgti: WI(MASKW(a > static_cast<u32>(si10))) break;
      case Op::clgthi: HI(MASKH(a > (static_cast<u32>(si10) & 0xFFFF))) break;
      case Op::clgtbi: BI(MASKB(a > i8)) break;
      case Op::heq: if (RA.w(0) == RB.w(0)) { pc = npc; result = StopReason::Halt; stop_code_ = 0; goto done; } break;
      case Op::heqi: if (static_cast<s32>(RA.w(0)) == si10) { pc = npc; result = StopReason::Halt; stop_code_ = 0; goto done; } break;
      case Op::hgt: if (static_cast<s32>(RA.w(0)) > static_cast<s32>(RB.w(0))) { pc = npc; result = StopReason::Halt; stop_code_ = 0; goto done; } break;
      case Op::hgti: if (static_cast<s32>(RA.w(0)) > si10) { pc = npc; result = StopReason::Halt; stop_code_ = 0; goto done; } break;
      case Op::hlgt: if (RA.w(0) > RB.w(0)) { pc = npc; result = StopReason::Halt; stop_code_ = 0; goto done; } break;
      case Op::hlgti: if (RA.w(0) > static_cast<u32>(si10)) { pc = npc; result = StopReason::Halt; stop_code_ = 0; goto done; } break;
      // ---- shifts and rotates (word / halfword) ----
      case Op::shl: W4((b & 0x3F) > 31 ? 0u : a << (b & 0x3F)) break;
      case Op::rot: W4((a << (b & 31)) | (b & 31 ? a >> (32 - (b & 31)) : 0)) break;
      case Op::rotm: W4(((0u - b) & 0x3F) > 31 ? 0u : a >> ((0u - b) & 0x3F)) break;
      case Op::rotma: W4(((0u - b) & 0x3F) > 31 ? static_cast<u32>(static_cast<s32>(a) >> 31) : static_cast<u32>(static_cast<s32>(a) >> ((0u - b) & 0x3F))) break;
      case Op::shli: WI((i7 & 0x3F) > 31 ? 0u : a << (i7 & 0x3F)) break;
      case Op::roti: WI((a << (i7 & 31)) | (i7 & 31 ? a >> (32 - (i7 & 31)) : 0)) break;
      case Op::rotmi: WI(((0u - static_cast<u32>(si7)) & 0x3F) > 31 ? 0u : a >> ((0u - static_cast<u32>(si7)) & 0x3F)) break;
      case Op::rotmai: WI(((0u - static_cast<u32>(si7)) & 0x3F) > 31 ? static_cast<u32>(static_cast<s32>(a) >> 31) : static_cast<u32>(static_cast<s32>(a) >> ((0u - static_cast<u32>(si7)) & 0x3F))) break;
      case Op::shlh: H8((b & 0x1F) > 15 ? 0u : (a << (b & 0x1F)) & 0xFFFF) break;
      case Op::roth: H8((a << (b & 15)) | (a >> ((16 - (b & 15)) & 15))) break;
      case Op::rothm: H8(((0u - b) & 0x1F) > 15 ? 0u : a >> ((0u - b) & 0x1F)) break;
      case Op::rotmah: H8(((0u - b) & 0x1F) > 15 ? static_cast<u32>(static_cast<s16>(a) >> 15) : static_cast<u32>(static_cast<s16>(a) >> ((0u - b) & 0x1F))) break;
      case Op::shlhi: HI((i7 & 0x1F) > 15 ? 0u : (a << (i7 & 0x1F)) & 0xFFFF) break;
      case Op::rothi: HI(((a << (i7 & 15)) | (a >> ((16 - (i7 & 15)) & 15))) & 0xFFFF) break;
      case Op::rothmi: HI(((0u - static_cast<u32>(si7)) & 0x1F) > 15 ? 0u : a >> ((0u - static_cast<u32>(si7)) & 0x1F)) break;
      case Op::rotmahi: HI(((0u - static_cast<u32>(si7)) & 0x1F) > 15 ? static_cast<u32>(static_cast<s16>(a) >> 15) : static_cast<u32>(static_cast<s16>(a) >> ((0u - static_cast<u32>(si7)) & 0x1F))) break;
      // ---- quadword shifts and rotates ----
      case Op::shlqbi: { Quad o = RA; shl_bits(o, RB.w(0) & 7); RT = o; break; }
      case Op::shlqbii: { Quad o = RA; shl_bits(o, i7 & 7); RT = o; break; }
      case Op::rotqbi: { Quad o = RA; rot_bits(o, RB.w(0) & 7); RT = o; break; }
      case Op::rotqbii: { Quad o = RA; rot_bits(o, i7 & 7); RT = o; break; }
      case Op::rotqmbi: { Quad o = RA; shr_bits(o, (0u - RB.w(0)) & 7); RT = o; break; }
      case Op::rotqmbii: { Quad o = RA; shr_bits(o, (0u - static_cast<u32>(si7)) & 7); RT = o; break; }
      case Op::shlqby: { const u32 s = RB.w(0) & 0x1F; RT = shl_bytes(RA, s); break; }
      case Op::shlqbyi: RT = shl_bytes(RA, i7 & 0x1F); break;
      case Op::shlqbybi: RT = shl_bytes(RA, (RB.w(0) >> 3) & 0x1F); break;
      case Op::rotqby: RT = rot_bytes(RA, RB.w(0) & 0xF); break;
      case Op::rotqbyi: RT = rot_bytes(RA, i7 & 0xF); break;
      case Op::rotqbybi: RT = rot_bytes(RA, (RB.w(0) >> 3) & 0xF); break;
      case Op::rotqmby: RT = shr_bytes(RA, (0u - RB.w(0)) & 0x1F); break;
      case Op::rotqmbyi: RT = shr_bytes(RA, (0u - static_cast<u32>(si7)) & 0x1F); break;
      case Op::rotqmbybi: RT = shr_bytes(RA, (0u - (RB.w(0) >> 3)) & 0x1F); break;
      // ---- insertion controls ----
      case Op::cbd: case Op::cbx: case Op::chd: case Op::chx: case Op::cwd: case Op::cwx: case Op::cdd: case Op::cdx: {
        const bool x = op == Op::cbx || op == Op::chx || op == Op::cwx || op == Op::cdx;
        const u32 addr = RA.w(0) + (x ? RB.w(0) : static_cast<u32>(si7));
        Quad o;
        for (int i = 0; i < 16; i++) o.b[i] = static_cast<u8>(0x10 + i);
        switch (op) {
          case Op::cbd: case Op::cbx: o.b[addr & 0xF] = 0x03; break;
          case Op::chd: case Op::chx: { const u32 t = addr & 0xE; o.b[t] = 0x02; o.b[t + 1] = 0x03; break; }
          case Op::cwd: case Op::cwx: { const u32 t = addr & 0xC; for (int k = 0; k < 4; k++) o.b[t + k] = static_cast<u8>(k); break; }
          default: { const u32 t = addr & 0x8; for (int k = 0; k < 8; k++) o.b[t + k] = static_cast<u8>(k); break; }
        }
        RT = o;
        break;
      }
      // ---- branches ----
      case Op::br: next = (PC + static_cast<u32>(si16 * 4)) & 0x3FFFC; break;
      case Op::bra: next = static_cast<u32>(si16 * 4) & 0x3FFFC; break;
      case Op::brsl: RT = Quad::from_words(npc, 0, 0, 0); next = (PC + static_cast<u32>(si16 * 4)) & 0x3FFFC; break;
      case Op::brasl: RT = Quad::from_words(npc, 0, 0, 0); next = static_cast<u32>(si16 * 4) & 0x3FFFC; break;
      case Op::brz: if (RT.w(0) == 0) next = (PC + static_cast<u32>(si16 * 4)) & 0x3FFFC; break;
      case Op::brnz: if (RT.w(0) != 0) next = (PC + static_cast<u32>(si16 * 4)) & 0x3FFFC; break;
      case Op::brhz: if ((RT.w(0) & 0xFFFF) == 0) next = (PC + static_cast<u32>(si16 * 4)) & 0x3FFFC; break;
      case Op::brhnz: if ((RT.w(0) & 0xFFFF) != 0) next = (PC + static_cast<u32>(si16 * 4)) & 0x3FFFC; break;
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
      case Op::fa: W4(fp::fa(a, b)) break;
      case Op::fs: W4(fp::fs(a, b)) break;
      case Op::fm: W4(fp::fm(a, b)) break;
      case Op::fma: { Quad o; for (int i = 0; i < 4; i++) o.set_w(i, fp::fma_(RA.w(i), RB.w(i), r[rc].w(i))); r[rt4] = o; break; }
      case Op::fms: { Quad o; for (int i = 0; i < 4; i++) o.set_w(i, fp::fms_(RA.w(i), RB.w(i), r[rc].w(i))); r[rt4] = o; break; }
      case Op::fnms: { Quad o; for (int i = 0; i < 4; i++) o.set_w(i, fp::fnms_(RA.w(i), RB.w(i), r[rc].w(i))); r[rt4] = o; break; }
      case Op::fceq: W4(MASKW(fp::feq(a, b))) break;
      case Op::fcmeq: W4(MASKW(fp::fmeq(a, b))) break;
      case Op::fcgt: W4(MASKW(fp::fgt(a, b))) break;
      case Op::fcmgt: W4(MASKW(fp::fmgt(a, b))) break;
      case Op::frest: WI(fp::frest(a)) break;
      case Op::frsqest: WI(fp::frsqest(a)) break;
      case Op::fi: W4(fp::fi(a, b)) break;
      case Op::cflts: WI(fp::cflts(a, i8)) break;
      case Op::cfltu: WI(fp::cfltu(a, i8)) break;
      case Op::csflt: WI(fp::csflt(a, i8)) break;
      case Op::cuflt: WI(fp::cuflt(a, i8)) break;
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
          double v = op == Op::dfa ? x + y : op == Op::dfs ? x - y : x * y;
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
          switch (op) {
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
          if (op == Op::dfcmeq || op == Op::dfcmgt) { x = std::fabs(x); y = std::fabs(y); }
          const bool c = (op == Op::dfceq || op == Op::dfcmeq) ? x == y : x > y;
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
          const double d = dp_in(RA.d(i));
          const u32 sign = (RA.d(i) >> 63) ? 0x80000000u : 0u;
          u32 out;
          if (std::isnan(d) || std::isinf(d)) out = sign | 0x7FFFFFFFu;
          else {
            const float f = static_cast<float>(d);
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
        std::snprintf(buf, sizeof buf, "dftsv (double test special value, imm7=0x%02x) at 0x%05x is not implemented", i7, PC);
        pc = PC;
        fault(buf);
        return StopReason::Fault;
      }
      case Op::COUNT: break;
    }
    PC = next;
  }
done:
  icount_ += n;
  if (result == StopReason::Halt) return result;
  pc = PC;
  return result;
#undef RT
#undef RA
#undef RB
}

}  // namespace ps3rt::spu
