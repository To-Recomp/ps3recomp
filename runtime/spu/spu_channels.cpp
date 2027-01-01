// SPU channels, mailboxes, signal notification, decrementer, events and the MFC (DMA commands complete synchronously, in order).
#include <chrono>
#include <cstdio>
#include <cstdlib>

#include "ps3rt/profile.hpp"
#include "ps3rt/spu.hpp"
#include "ps3rt/timed_wait.hpp"
#include "spu_decode.hpp"

namespace ps3rt::spu {

std::mutex& reservation_mutex() {
  static std::mutex m;
  return m;
}

namespace {

u64 timebase_now() {
  const u64 ns = static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
  return (ns / 1000000000ull) * kTimebaseHz + ((ns % 1000000000ull) * kTimebaseHz) / 1000000000ull;
}

// Word granular atomic access to raw guest memory (4 byte aligned). The PPU side uses compare-and-swap on the same words.
inline u32 load_word(const u8* p) { return reinterpret_cast<const std::atomic<u32>*>(p)->load(std::memory_order_relaxed); }
inline void store_word(u8* p, u32 v) { reinterpret_cast<std::atomic<u32>*>(p)->store(v, std::memory_order_relaxed); }
inline bool cas_word(u8* p, u32 expected, u32 desired) {
  return reinterpret_cast<std::atomic<u32>*>(p)->compare_exchange_strong(expected, desired, std::memory_order_seq_cst);
}

void copy_to_host(u8* dst, const u8* src_ls, u32 size) {  // PUT: local store -> main storage
  if (size == 4 && (reinterpret_cast<std::uintptr_t>(dst) & 3) == 0) {
    u32 v;
    std::memcpy(&v, src_ls, 4);
    store_word(dst, v);
  } else if (size == 8 && (reinterpret_cast<std::uintptr_t>(dst) & 7) == 0) {
    u64 v;
    std::memcpy(&v, src_ls, 8);
    reinterpret_cast<std::atomic<u64>*>(dst)->store(v, std::memory_order_relaxed);
  } else {
    std::memcpy(dst, src_ls, size);
  }
}
void copy_from_host(u8* dst_ls, const u8* src, u32 size) {  // GET
  if (size == 4 && (reinterpret_cast<std::uintptr_t>(src) & 3) == 0) {
    const u32 v = load_word(src);
    std::memcpy(dst_ls, &v, 4);
  } else if (size == 8 && (reinterpret_cast<std::uintptr_t>(src) & 7) == 0) {
    const u64 v = reinterpret_cast<const std::atomic<u64>*>(src)->load(std::memory_order_relaxed);
    std::memcpy(dst_ls, &v, 8);
  } else {
    std::memcpy(dst_ls, src, size);
  }
}

}  // namespace

Spu::Spu(SpuEnv* env) : env_(env), ls_(kLsSize) { reset(); }
Spu::~Spu() = default;  // DecodeCache is complete here

void Spu::reset() {
  for (auto& q : r) q = Quad::zero();
  std::fill(ls_.begin(), ls_.end(), 0);
  pc = 0;
  stop_req_.store(false);
  stop_code_ = 0;
  fault_msg_.clear();
  icount_ = 0;
  std::lock_guard<std::mutex> lk(m_);
  in_cnt_ = 0;
  out_valid_ = false;
  out_intr_valid_ = false;
  snr_valid_[0] = snr_valid_[1] = false;
  ev_mask_ = 0;
  ev_latched_ = 0;
  srr0_ = 0;
  dec_start_ = 0;
  dec_tb0_ = timebase_now();
  dec_armed_ = false;
  dec_expired_seen_ = false;
  mfc_lsa_ = mfc_eah_ = mfc_eal_ = mfc_size_ = mfc_tag_ = 0;
  tag_mask_ = 0;
  tag_stat_valid_ = false;
  tag_update_ = 0;
  for (auto& l : lists_) l = ListState();
  stall_tags_ = 0;
  stall_status_valid_ = false;
  res_valid_ = false;
  atomic_stat_valid_ = false;
  for (auto& f : fpscr) f = 0;
}

void Spu::request_stop() {
  stop_req_.store(true);
  std::lock_guard<std::mutex> lk(m_);
  cv_.notify_all();
}

void Spu::notify() {
  std::lock_guard<std::mutex> lk(m_);
  cv_.notify_all();
}

void Spu::fault(const std::string& msg) {
  fault_msg_ = msg;
  std::fprintf(stderr, "[spu %u] fault: %s\n", id, msg.c_str());
}

// ---- PPU side ----

void Spu::set_paused(bool p) {
  pause_req_.store(p);
  if (!p) {
    std::lock_guard<std::mutex> lk(m_);
    cv_.notify_all();
  }
}

bool Spu::push_in_mbox(u32 v, bool overwrite) {
  std::lock_guard<std::mutex> lk(m_);
  if (in_cnt_ >= 4) {
    if (!overwrite) return false;
    in_mbox_[3] = v;
    cv_.notify_all();
    return true;
  }
  in_mbox_[in_cnt_++] = v;
  cv_.notify_all();
  return true;
}

bool Spu::pop_out_mbox(u32& v) {
  std::lock_guard<std::mutex> lk(m_);
  if (!out_valid_) return false;
  v = out_mbox_;
  out_valid_ = false;
  cv_.notify_all();
  return true;
}

bool Spu::pop_out_intr_mbox(u32& v) {
  std::lock_guard<std::mutex> lk(m_);
  if (!out_intr_valid_) return false;
  v = out_intr_;
  out_intr_valid_ = false;
  cv_.notify_all();
  return true;
}

bool Spu::wait_out_mbox(u32& v, u64 timeout_us) {
  std::unique_lock<std::mutex> lk(m_);
  auto pred = [&] { return out_valid_; };
  if (timeout_us) {
    if (!timed_wait(cv_, lk, std::chrono::microseconds(timeout_us), pred)) return false;
  } else {
    cv_.wait(lk, pred);
  }
  v = out_mbox_;
  out_valid_ = false;
  cv_.notify_all();
  return true;
}

u32 Spu::in_mbox_count() {
  std::lock_guard<std::mutex> lk(m_);
  return in_cnt_;
}
u32 Spu::out_mbox_count() {
  std::lock_guard<std::mutex> lk(m_);
  return out_valid_ ? 1u : 0u;
}

void Spu::set_snr_mode(u32 bits) {
  std::lock_guard<std::mutex> lk(m_);
  snr_or_ = bits & 3;
}

void Spu::write_snr(int n, u32 v) {
  std::lock_guard<std::mutex> lk(m_);
  const int i = n & 1;
  if (((snr_or_ >> i) & 1) && snr_valid_[i]) snr_[i] |= v;
  else snr_[i] = v;
  snr_valid_[i] = true;
  cv_.notify_all();
}

void Spu::raise_events(u32 bits) {
  std::lock_guard<std::mutex> lk(m_);
  ev_latched_ |= bits;
  cv_.notify_all();
}

bool Spu::reservation_intact() {
  std::lock_guard<std::mutex> lk(m_);
  if (!res_valid_) return false;
  for (int i = 0; i < 32; i++) {
    u32 snap;
    std::memcpy(&snap, res_data_ + 4 * i, 4);
    if (load_word(res_ptr_ + 4 * i) != snap) return false;
  }
  return true;
}

// ---- events ----

u32 Spu::event_status_locked() {
  u32 s = ev_latched_;
  if (in_cnt_ > 0) s |= SPU_IN_MBOX_AVAILABLE_EVENT;
  if (!out_valid_) s |= SPU_OUT_MBOX_AVAILABLE_EVENT;
  if (!out_intr_valid_) s |= SPU_OUT_INTR_MBOX_AVAILABLE_EVENT;
  if (snr_valid_[0]) s |= SPU_SIGNAL_NOTIFY_1_AVAILABLE_EVENT;
  if (snr_valid_[1]) s |= SPU_SIGNAL_NOTIFY_2_AVAILABLE_EVENT;
  s |= MFC_COMMAND_QUEUE_AVAILABLE_EVENT;
  if (dec_armed_ && !dec_expired_seen_ && (timebase_now() - dec_tb0_) > dec_start_) {
    dec_expired_seen_ = true;  // the counter passed zero
    ev_latched_ |= SPU_DECREMENTER_EVENT;
    s |= SPU_DECREMENTER_EVENT;
  }
  if (res_valid_ && res_ptr_) {
    for (int i = 0; i < 32; i++) {
      u32 snap;
      std::memcpy(&snap, res_data_ + 4 * i, 4);
      if (load_word(res_ptr_ + 4 * i) != snap) { s |= MFC_LLR_LOST_EVENT; break; }
    }
  }
  return s;
}

bool Spu::wait_locked(std::unique_lock<std::mutex>& lk, const std::function<bool()>& pred) {
  // Some conditions (reservation lost, decrementer) have no wake-up source: poll with a short timeout.
  while (!pred()) {
    if (stop_req_.load()) return false;
    timed_wait(cv_, lk, std::chrono::microseconds(500));
  }
  return !stop_req_.load();
}

// ---- channels ----

bool Spu::rdch(u32 ch, u32& v) {
  if (ch == SPU_RdInMbox || ch == SPU_RdSigNotify1 || ch == SPU_RdSigNotify2) idle_polls_ = 0;  // news arrived
  std::unique_lock<std::mutex> lk(m_);
  switch (ch) {
    case SPU_RdEventStat: {
      if (!wait_locked(lk, [&] { return (event_status_locked() & ev_mask_) != 0; })) return false;
      v = event_status_locked() & ev_mask_;
      return true;
    }
    case SPU_RdSigNotify1: case SPU_RdSigNotify2: {
      const int i = ch == SPU_RdSigNotify1 ? 0 : 1;
      if (!wait_locked(lk, [&] { return snr_valid_[i]; })) return false;
      v = snr_[i];
      snr_[i] = 0;
      snr_valid_[i] = false;
      cv_.notify_all();
      return true;
    }
    case SPU_RdDec: v = dec_start_ - static_cast<u32>(timebase_now() - dec_tb0_); return true;
    case SPU_RdEventMask: v = ev_mask_; return true;
    case MFC_RdTagMask: v = tag_mask_; return true;
    case SPU_RdMachStat: v = 0; return true;
    case SPU_RdSRR0: v = srr0_; return true;
    case MFC_RdTagStat: {
      const u32 mask = tag_mask_;
      auto complete = [&] { return ~stall_tags_; };
      if (tag_update_ == 1) {
        if (mask && !wait_locked(lk, [&] { return (complete() & mask) != 0; })) return false;
      } else if (tag_update_ == 2) {
        if (!wait_locked(lk, [&] { return (complete() & mask) == mask; })) return false;
      }
      v = complete() & mask;
      tag_update_ = 0;
      tag_stat_valid_ = false;
      ev_latched_ &= ~MFC_TAG_STATUS_UPDATE_EVENT;
      return true;
    }
    case MFC_RdListStallStat: {
      if (!wait_locked(lk, [&] { return stall_status_valid_; })) return false;
      v = stall_status_;
      stall_status_valid_ = false;
      return true;
    }
    case MFC_RdAtomicStat: {
      if (!atomic_stat_valid_) { /* the program reads without having issued an atomic command: returns the last status */ }
      v = atomic_stat_;
      atomic_stat_valid_ = false;
      return true;
    }
    case SPU_RdInMbox: {
      if (!wait_locked(lk, [&] { return in_cnt_ > 0; })) return false;
      v = in_mbox_[0];
      for (u32 i = 1; i < in_cnt_; i++) in_mbox_[i - 1] = in_mbox_[i];
      in_cnt_--;
      cv_.notify_all();
      return true;
    }
    default: {
      lk.unlock();
      char buf[80];
      std::snprintf(buf, sizeof buf, "rdch of channel %u is not readable/implemented", ch);
      fault(buf);
      return false;
    }
  }
}

u32 Spu::rchcnt(u32 ch) {
  const u32 n = rchcnt_locked(ch);
  if (n) {
    idle_polls_ = 0;
    return n;
  }
  // A program that polls a channel count in a loop (waiting for the PPU, a signal, a mailbox) would run a host core at full speed: after a while of nothing
  // give the core back, a little at first. A real SPU polling costs nothing, the PPU thread it waits for needs the host cores.
  idle_poll();
  return 0;
}

void Spu::idle_poll() {
  profile_count(0);
  ++idle_polls_;
  if (idle_polls_ > 20000) {
    profile_count(1);
    precise_sleep(std::chrono::microseconds(90));  // Windows: a sleep of any length lasts 2 ms
  } else if (idle_polls_ > 500) {
    std::this_thread::yield();
  }
}

u32 Spu::rchcnt_locked(u32 ch) {
  std::lock_guard<std::mutex> lk(m_);
  switch (ch) {
    case SPU_RdEventStat: return (event_status_locked() & ev_mask_) ? 1 : 0;
    case SPU_RdSigNotify1: return snr_valid_[0];
    case SPU_RdSigNotify2: return snr_valid_[1];
    case SPU_WrDec: case SPU_RdDec: case SPU_WrEventMask: case SPU_WrEventAck: case SPU_RdEventMask: case MFC_RdTagMask: case MFC_WrTagMask:
    case MFC_WrTagUpdate: case SPU_RdMachStat: case SPU_WrSRR0: case SPU_RdSRR0: case MFC_LSA: case MFC_EAH: case MFC_EAL: case MFC_Size:
    case MFC_TagID: case MFC_WrMSSyncReq:
      return 1;
    case MFC_Cmd: return 16;
    case MFC_RdTagStat: return tag_update_ == 0 ? 0 : 1;
    case MFC_RdListStallStat: return stall_status_valid_;
    case MFC_WrListStallAck: return 1;
    case MFC_RdAtomicStat: return atomic_stat_valid_;
    case SPU_WrOutMbox: return out_valid_ ? 0 : 1;
    case SPU_WrOutIntrMbox: return out_intr_valid_ ? 0 : 1;
    case SPU_RdInMbox: return in_cnt_;
    default: return 0;
  }
}

bool Spu::wrch(u32 ch, u32 v) {
  switch (ch) {
    case MFC_LSA: mfc_lsa_ = v; return true;
    case MFC_EAH: mfc_eah_ = v; return true;
    case MFC_EAL: mfc_eal_ = v; return true;
    case MFC_Size: mfc_size_ = v & 0xFFFF; return true;
    case MFC_TagID: mfc_tag_ = v & 0x1F; return true;
    case MFC_Cmd: return mfc_command(v);
    case MFC_WrMSSyncReq: return true;
    default: break;
  }
  std::unique_lock<std::mutex> lk(m_);
  switch (ch) {
    case SPU_WrEventMask: ev_mask_ = v; return true;
    case SPU_WrEventAck: ev_latched_ &= ~v; if (v & MFC_LLR_LOST_EVENT) res_valid_ = false; return true;
    case SPU_WrDec: dec_start_ = v; dec_tb0_ = timebase_now(); dec_expired_seen_ = false; dec_armed_ = true; return true;
    case SPU_WrSRR0: srr0_ = v; return true;
    case MFC_WrTagMask: tag_mask_ = v; return true;
    case MFC_WrTagUpdate:
      if (v > 2) { lk.unlock(); char buf[64]; std::snprintf(buf, sizeof buf, "MFC_WrTagUpdate value %u", v); fault(buf); return false; }
      tag_update_ = v;
      tag_stat_valid_ = true;
      ev_latched_ |= MFC_TAG_STATUS_UPDATE_EVENT;
      return true;
    case MFC_WrListStallAck: {
      const u32 tag = v & 0x1F;
      if (!(stall_tags_ & (1u << tag))) return true;
      stall_tags_ &= ~(1u << tag);
      ListState ls = lists_[tag];
      lk.unlock();
      if (ls.active) return mfc_list(ls.cmd, ls.list_ls, ls.list_size, ls.lsa, ls.eah, tag, ls.offset);
      return true;
    }
    case SPU_WrOutMbox: {
      if (!wait_locked(lk, [&] { return !out_valid_; })) return false;
      out_mbox_ = v;
      out_valid_ = true;
      cv_.notify_all();
      return true;
    }
    case SPU_WrOutIntrMbox: {
      lk.unlock();
      if (env_ && env_->on_out_intr_mbox(*this, v)) return true;
      lk.lock();
      if (!wait_locked(lk, [&] { return !out_intr_valid_; })) return false;
      out_intr_ = v;
      out_intr_valid_ = true;
      cv_.notify_all();
      return true;
    }
    default: {
      lk.unlock();
      char buf[80];
      std::snprintf(buf, sizeof buf, "wrch of channel %u (value 0x%x) is not writable/implemented", ch, v);
      fault(buf);
      return false;
    }
  }
}

// ---- MFC ----

bool Spu::dma_copy(bool put, u32 lsa, u64 ea, u32 size) {
  if (static_cast<u64>(lsa) + size > kLsSize) {
    char buf[96];
    std::snprintf(buf, sizeof buf, "DMA of %u bytes at local store 0x%x runs past the end of the local store", size, lsa);
    fault(buf);
    return false;
  }
  u8* host = env_ ? env_->map_ea(ea, size) : nullptr;
  if (!host) {
    char buf[112];
    std::snprintf(buf, sizeof buf, "%s of %u bytes: effective address 0x%llx is not accessible", put ? "PUT" : "GET", size,
                  static_cast<unsigned long long>(ea));
    fault(buf);
    return false;
  }
  if (put) {
    // PS3RT_SPU_EAWATCH="lo-hi" (hex guest effective addresses): one line per DMA put that overlaps the range (which job writes a texture, a buffer)
    static const std::pair<u64, u64> watch = [] {
      unsigned long long lo = 0, hi = 0;
      if (const char* w = std::getenv("PS3RT_SPU_EAWATCH")) std::sscanf(w, "%llx-%llx", &lo, &hi);
      return std::make_pair(static_cast<u64>(lo), static_cast<u64>(hi));
    }();
    if (ea < watch.second && ea + size > watch.first)
      std::fprintf(stderr, "[spu %x pc %05x] put ls 0x%05x -> ea 0x%llx size 0x%x\n", id, pc, lsa, static_cast<unsigned long long>(ea), size);
    copy_to_host(host, ls_.data() + lsa, size);
    idle_polls_ = 0;
  } else {
    // a small read that finds the same bytes in the same place as the last one: a flag or counter being polled by DMA
    const bool repeat = size <= 128 && ea == last_get_ea_ && lsa == last_get_lsa_ && size == last_get_size_ && std::memcmp(ls_.data() + lsa, host, size) == 0;
    copy_from_host(ls_.data() + lsa, host, size);
    last_get_ea_ = ea, last_get_lsa_ = lsa, last_get_size_ = size;
    if (repeat) idle_poll();
    else idle_polls_ = 0;
  }
  return true;
}

namespace {
bool dma_size_ok(u32 size, u32 lsa, u64 ea) {
  if (size == 1 || size == 2 || size == 4 || size == 8) return (lsa & 0xF) == (ea & 0xF) && (ea & (size - 1)) == 0;
  return size != 0 && size <= 0x4000 && (size & 15) == 0 && (lsa & 15) == 0 && (ea & 15) == 0;
}
}  // namespace

void Spu::dump_pc_ring() const {
  std::fprintf(stderr, "[spu %x] last pcs:", id);
  for (u32 i = 0; i < 256; i++) std::fprintf(stderr, " %05x", ring_[(ring_i_ - 256 + i) & 255]);
  std::fprintf(stderr, "\n");
}

void Spu::lswatch(bool write, u32 addr, u32 pc) {
  if (addr >= lsw_lo_ && addr < lsw_hi_) std::fprintf(stderr, "[spu %x pc %05x] ls %s 0x%05x\n", id, pc, write ? "store" : "load ", addr);
}

bool Spu::mfc_command(u32 cmdword) {
  const u32 opcode = cmdword & 0xFF;
  static const bool trace = std::getenv("PS3RT_SPU_TRACE") != nullptr;  // one line per MFC command (debugging aid)
  if (trace)
    std::fprintf(stderr, "[spu %x pc %05x] mfc cmd 0x%02x lsa 0x%05x ea 0x%llx size 0x%x tag %u\n", id, pc, opcode, mfc_lsa_, static_cast<unsigned long long>((static_cast<u64>(mfc_eah_) << 32) | mfc_eal_), mfc_size_, mfc_tag_);
  switch (opcode) {
    case MFC_GETLLAR: case MFC_PUTLLC: case MFC_PUTLLUC: case MFC_PUTQLLUC: return mfc_atomic(opcode);
    case MFC_BARRIER: case MFC_EIEIO: case MFC_SYNC: std::atomic_thread_fence(std::memory_order_seq_cst); return true;
    default: break;
  }
  const u32 group = opcode & 0xE0;
  if (group == 0x20 || group == 0x40 || group == MFC_SNDSIG) return mfc_transfer(opcode);
  char buf[64];
  std::snprintf(buf, sizeof buf, "MFC command 0x%02x is not implemented", opcode);
  fault(buf);
  return false;
}

bool Spu::mfc_transfer(u32 opcode) {
  const u32 group = opcode & 0xE0;
  const u64 ea = (static_cast<u64>(mfc_eah_) << 32) | mfc_eal_;
  const u32 lsa = mfc_lsa_ & kLsMask;
  if (group == MFC_SNDSIG) {
    if (mfc_size_ != 4 || !(env_ && env_->sndsig(ea, ls_r32(lsa)))) {
      char buf[96];
      std::snprintf(buf, sizeof buf, "SNDSIG to 0x%llx (size %u) does not address a signal notification register", static_cast<unsigned long long>(ea), mfc_size_);
      fault(buf);
      return false;
    }
    return true;
  }
  const bool put = group == 0x20;
  if (opcode & 0x04) return mfc_list(opcode, mfc_eal_ & kLsMask, mfc_size_, lsa, mfc_eah_, mfc_tag_, 0);
  if (!dma_size_ok(mfc_size_, lsa, ea)) {
    char buf[112];
    std::snprintf(buf, sizeof buf, "DMA alignment error: cmd 0x%02x lsa 0x%x ea 0x%llx size 0x%x", opcode, lsa, static_cast<unsigned long long>(ea), mfc_size_);
    fault(buf);
    return false;
  }
  return dma_copy(put, lsa, ea, mfc_size_);
}

bool Spu::mfc_list(u32 opcode, u32 list_ls, u32 list_size, u32 lsa, u32 eah, u32 tag, u32 offset) {
  const bool put = (opcode & 0xE0) == 0x20;
  if ((list_ls & 7) != 0 || (list_size & 7) != 0 || list_size > 0x4000) {
    char buf[96];
    std::snprintf(buf, sizeof buf, "DMA list alignment error: list at 0x%x size 0x%x", list_ls, list_size);
    fault(buf);
    return false;
  }
  while (offset < list_size) {
    const u32 e = ls_r32(list_ls + offset);
    const u32 ea_lo = ls_r32(list_ls + offset + 4);
    const bool stall = (e & 0x80000000u) != 0;
    const u32 sz = e & 0xFFFF;
    offset += 8;
    if (sz) {
      const u64 ea = (static_cast<u64>(eah) << 32) | ea_lo;
      u32 l = lsa & kLsMask;
      if (sz < 16) l = (l & ~0xFu) | (ea_lo & 0xF);  // small elements: the quadword offset comes from the effective address
      if (!dma_size_ok(sz, l, ea)) {
        char buf[112];
        std::snprintf(buf, sizeof buf, "DMA list element alignment error: lsa 0x%x ea 0x%llx size 0x%x", l, static_cast<unsigned long long>(ea), sz);
        fault(buf);
        return false;
      }
      if (!dma_copy(put, l, ea, sz)) return false;
      lsa += (sz + 15) & ~15u;
    }
    if (stall && offset < list_size) {
      std::lock_guard<std::mutex> lk(m_);
      ListState& ls = lists_[tag];
      ls.active = true;
      ls.cmd = opcode;
      ls.list_ls = list_ls;
      ls.list_size = list_size;
      ls.offset = offset;
      ls.lsa = lsa;
      ls.eah = eah;
      stall_tags_ |= 1u << tag;
      stall_status_ = 1u << tag;
      stall_status_valid_ = true;
      ev_latched_ |= MFC_LIST_STALL_NOTIFY_EVENT;
      cv_.notify_all();
      return true;
    }
    if (stall) {  // stall on the last element: the list is complete, only the notification is raised
      std::lock_guard<std::mutex> lk(m_);
      stall_status_ = 1u << tag;
      stall_status_valid_ = true;
      ev_latched_ |= MFC_LIST_STALL_NOTIFY_EVENT;
      cv_.notify_all();
    }
  }
  std::lock_guard<std::mutex> lk(m_);
  lists_[tag].active = false;
  return true;
}

bool Spu::mfc_atomic(u32 opcode) {
  const u64 ea = (static_cast<u64>(mfc_eah_) << 32) | mfc_eal_;
  const u32 lsa = mfc_lsa_ & kLsMask;
  if (mfc_size_ != 128 || (lsa & 127) || (ea & 127)) {
    char buf[112];
    std::snprintf(buf, sizeof buf, "atomic MFC command 0x%02x needs size 128 and 128 byte alignment (lsa 0x%x ea 0x%llx size %u)", opcode, lsa,
                  static_cast<unsigned long long>(ea), mfc_size_);
    fault(buf);
    return false;
  }
  u8* host = env_ ? env_->map_ea(ea, 128) : nullptr;
  if (!host) {
    char buf[96];
    std::snprintf(buf, sizeof buf, "atomic command 0x%02x: effective address 0x%llx is not accessible", opcode, static_cast<unsigned long long>(ea));
    fault(buf);
    return false;
  }
  u8* l = ls_.data() + lsa;
  switch (opcode) {
    case MFC_GETLLAR: {
      bool repeat;
      {
        std::lock_guard<std::mutex> g(reservation_mutex());
        u8 snap[128];
        for (int i = 0; i < 32; i++) {
          const u32 v = load_word(host + 4 * i);
          std::memcpy(snap + 4 * i, &v, 4);
        }
        std::memcpy(l, snap, 128);
        std::lock_guard<std::mutex> lk(m_);
        repeat = res_ea_ == ea && std::memcmp(res_data_, snap, 128) == 0;  // the same line with the same content again: a lock or flag being polled
        std::memcpy(res_data_, snap, 128);
        res_valid_ = true;
        res_ea_ = ea;
        res_ptr_ = host;
        atomic_stat_ = MFC_GETLLAR_SUCCESS;
        atomic_stat_valid_ = true;
      }
      if (repeat) idle_poll();
      else idle_polls_ = 0;
      return true;
    }
    case MFC_PUTLLC: {
      bool ok = false;
      bool have;
      u8 snap[128];
      {
        std::lock_guard<std::mutex> lk(m_);
        have = res_valid_ && res_ea_ == ea;
        std::memcpy(snap, res_data_, 128);
        res_valid_ = false;
      }
      if (have) {
        std::lock_guard<std::mutex> g(reservation_mutex());
        ok = true;
        for (int i = 0; i < 32 && ok; i++) {
          u32 s;
          std::memcpy(&s, snap + 4 * i, 4);
          if (load_word(host + 4 * i) != s) ok = false;
        }
        for (int i = 0; i < 32 && ok; i++) {
          u32 s, n;
          std::memcpy(&s, snap + 4 * i, 4);
          std::memcpy(&n, l + 4 * i, 4);
          if (n != s && !cas_word(host + 4 * i, s, n)) ok = false;
        }
      }
      if (std::getenv("PS3RT_SPU_TRACE")) {
        char line[1024];
        int n = std::snprintf(line, sizeof line, "[spu %x pc %05x] putllc %s (reservation %s) ea 0x%x", id, pc, ok ? "ok" : "FAILED", have ? "held" : "lost", (unsigned)ea);
        for (int i = 0; i < 32; i++) {
          u32 s, nw;
          std::memcpy(&s, snap + 4 * i, 4);
          std::memcpy(&nw, l + 4 * i, 4);
          if (nw != s && n < static_cast<int>(sizeof line) - 40) n += std::snprintf(line + n, sizeof line - n, " [+0x%x] %08x -> %08x", 4 * i, (unsigned)be32(s), (unsigned)be32(nw));
        }
        std::fprintf(stderr, "%s\n", line);   // one write: several SPU threads trace at once
      }
      std::lock_guard<std::mutex> lk(m_);
      atomic_stat_ = ok ? MFC_PUTLLC_SUCCESS : MFC_PUTLLC_FAILURE;
      atomic_stat_valid_ = true;
      if (!ok) ev_latched_ |= MFC_LLR_LOST_EVENT;
      return true;
    }
    case MFC_PUTLLUC: case MFC_PUTQLLUC: {
      {
        std::lock_guard<std::mutex> g(reservation_mutex());
        for (int i = 0; i < 32; i++) {
          u32 n;
          std::memcpy(&n, l + 4 * i, 4);
          store_word(host + 4 * i, n);
        }
        std::atomic_thread_fence(std::memory_order_seq_cst);
      }
      if (opcode == MFC_PUTLLUC) {
        std::lock_guard<std::mutex> lk(m_);
        atomic_stat_ = MFC_PUTLLUC_SUCCESS;
        atomic_stat_valid_ = true;
      }
      return true;
    }
  }
  return false;
}

}  // namespace ps3rt::spu
