// SPU instruction interpreter. Registers are 128-bit little-endian integers holding the architectural big-endian value, see include/ps3rt/spu.hpp:
// the lane-wise instructions run on the host lanes of the register (w_/h_/b_) and vectorise, the ones that name positions go through the
// architectural accessors. Instructions are decoded once per local store word (spu_decode.hpp).
#include <chrono>
#include <cstdio>

#include "ps3rt/spu.hpp"
#include "spu_isa.hpp"
#include "ps3rt/timed_wait.hpp"
#include "spu_decode.hpp"
#include "spu_exec.hpp"
#include "spu_recomp.hpp"

namespace ps3rt::spu {

DecodeCache::DecodeCache() : e(kLsSize / 4, decode_insn(0)) {}

StopReason Spu::run(u64 max_insns) {
  if (!dc_) dc_ = std::make_unique<DecodeCache>();
  DecodedInsn* const dc = dc_->e.data();
  u8* const LS = ls_.data();
  Quad* const r = this->r;
  const bool watch = lsw_hi_ != 0;
  u32 PC = pc & 0x3FFFC;
  u64 n = 0;
  const u64 limit = max_insns ? max_insns : ~0ull;
  u64 check_at = 0;  // instruction count of the next look at the stop/pause requests and the instruction budget
  StopReason result = StopReason::None;
  const bool translated = !watch && !max_insns && translated_enabled();  // blocks run whole: an instruction budget needs the interpreter

  for (;;) {
    if (PS3RT_SPU_UNLIKELY(n >= check_at)) {
      if (n >= limit) break;
      if (stop_req_.load(std::memory_order_relaxed)) { result = StopReason::Terminated; break; }
      if (pause_req_.load(std::memory_order_relaxed)) {
        std::unique_lock<std::mutex> lk(m_);
        while (pause_req_.load() && !stop_req_.load()) timed_wait(cv_, lk, std::chrono::milliseconds(1));
        if (stop_req_.load()) { result = StopReason::Terminated; break; }
      }
      check_at = n + 256 < limit ? n + 256 : limit;
    }
    if (translated) {
      if (const Block* b = find_block(PC, LS)) {
        pc = PC;
        const StopReason s = b->fn(*this, LS);
        n += b->len;
        if (s != StopReason::None) {
          icount_ += n;
          return s;
        }
        PC = pc & 0x3FFFC;
        continue;
      }
    }
    if (PS3RT_SPU_UNLIKELY(watch)) ring_[ring_i_++ & 255] = PC;
    DecodedInsn& d = dc[PC >> 2];
    {
      u32 word;
      std::memcpy(&word, LS + PC, 4);
      if (PS3RT_SPU_UNLIKELY(d.raw != word)) d = decode_insn(be32(word));
    }
    u32 next = (PC + 4) & 0x3FFFC;
    n++;
    const StopReason s = exec<Op::COUNT>(d, PC, next, LS, watch);
    if (PS3RT_SPU_UNLIKELY(s != StopReason::None)) {
      icount_ += n;
      return s;
    }
    PC = next;
  }
  icount_ += n;
  pc = PC;
  return result;
}

}  // namespace ps3rt::spu
