// lv2 view of the SPUs: thread groups, threads (one host thread each), events, stop-and-signal system calls.
#include <algorithm>
#include <chrono>
#include <cstdio>

#include "ps3rt/profile.hpp"
#include "ps3rt/spu.hpp"
#include "ps3rt/timed_wait.hpp"

namespace ps3rt::spu {

struct SpuSystem::Group {
  u32 id = 0;
  u32 num = 0;
  s32 prio = 0;
  s32 type = 0;
  std::string name;
  GroupState state = GroupState::NotInitialized;
  u32 join_state = 0;
  s32 exit_status = 0;
  std::vector<std::unique_ptr<SpuThread>> threads;
  u32 initialized = 0;
  u32 running = 0;
  bool terminating = false;
  u32 run_q = 0, exc_q = 0, sys_q = 0;
  bool run_c = false, exc_c = false, sys_c = false;
  bool paused = false;
};

namespace {
constexpr u32 kEvTypes[3] = {SYS_SPU_THREAD_GROUP_EVENT_RUN, SYS_SPU_THREAD_GROUP_EVENT_EXCEPTION, SYS_SPU_THREAD_GROUP_EVENT_SYSTEM_MODULE};
}

// ---- SpuThread ----

SpuThread::SpuThread(SpuSystem& sys, u32 id, u32 group_id, u32 index) : sys_(sys), id_(id), group_id_(group_id), index_(index), spu_(this) {
  spu_.id = id;
}

SpuThread::~SpuThread() {
  spu_.request_stop();
  if (th_.joinable()) th_.join();
}

u8* SpuThread::map_ea(u64 ea, u32 size) { return sys_.resolve(ea, size); }

bool SpuThread::sndsig(u64 ea, u32 value) {
  if (ea < kSpuThreadBase || ea >= static_cast<u64>(kSpuThreadBase) + kMaxSpus * kSpuThreadStride) return false;
  const u32 slot = static_cast<u32>((ea - kSpuThreadBase) / kSpuThreadStride);
  const u32 off = static_cast<u32>((ea - kSpuThreadBase) % kSpuThreadStride);
  std::lock_guard<std::mutex> lk(sys_.m_);
  SpuThread* t = sys_.slot_thread_[slot];
  if (!t) return false;
  if (off == kSpuSnr1Offset) t->spu_.write_snr(0, value);
  else if (off == kSpuSnr2Offset) t->spu_.write_snr(1, value);
  else return false;
  return true;
}

bool SpuThread::on_out_intr_mbox(Spu&, u32 value) {
  const u32 code = value >> 24;
  const SystemHost& H = sys_.host_;
  if (code < 128) {
    // sys_spu_thread_send_event (code < 64, result in the inbound mailbox) / sys_spu_thread_throw_event (64..127, no result)
    const bool send = code < 64;
    const u32 spup = code & 63;
    u32 data = 0;
    if (!spu_.pop_out_mbox(data)) {
      char b[128];
      std::snprintf(b, sizeof b, "sys_spu_thread_%s_event(value=0x%x, spup=%u): the outbound mailbox is empty", send ? "send" : "throw", value, spup);
      sys_.fatal(b);
      return true;
    }
    if (send && spu_.in_mbox_count()) {
      spu_.push_in_mbox(static_cast<u32>(LV2_EBUSY), true);  // lv2 reports EBUSY in the (already non-empty) mailbox
      return true;
    }
    u32 queue = 0;
    bool connected = false;
    {
      std::lock_guard<std::mutex> lk(sys_.m_);
      connected = spup_used_[spup];
      queue = spup_queue_[spup];
    }
    s32 res = LV2_ENOTCONN;
    if (connected && H.send_event) {
      for (;;) {
        res = H.send_event(queue, SYS_SPU_THREAD_EVENT_USER_KEY, id_, (static_cast<u64>(spup) << 32) | (value & 0xFFFFFF), data);
        if (res != LV2_EAGAIN || spu_.stop_requested()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));  // queue full: lv2 blocks the SPU thread until there is room
      }
    }
    if (send) spu_.push_in_mbox(static_cast<u32>(res));
    return true;
  }
  if (code == 128 || code == 192) {
    const u32 bit = value & 0xFFFFFF;
    u32 flag = 0;
    if (!spu_.pop_out_mbox(flag)) {
      sys_.fatal("sys_event_flag_set_bit: the outbound mailbox is empty");
      return true;
    }
    if (bit >= 64 || !H.event_flag_set_bit) {
      sys_.fatal("sys_event_flag_set_bit from an SPU thread: bit " + std::to_string(bit) + (H.event_flag_set_bit ? " out of range" : " (no event flag service)"));
      return true;
    }
    const s32 res = H.event_flag_set_bit(flag, bit, code == 192);
    if (code == 128) spu_.push_in_mbox(static_cast<u32>(res));
    return true;
  }
  char b[96];
  std::snprintf(b, sizeof b, "SPU_WrOutIntrMbox: unknown request 0x%08x from SPU thread 0x%x", value, id_);
  sys_.fatal(b);
  return true;
}

bool SpuThread::on_stop(Spu& s, u32 code) {
  const SystemHost& H = sys_.host_;
  switch (code) {
    case 0x001: std::this_thread::sleep_for(std::chrono::milliseconds(1)); return true;
    case 0x002: return false;  // return from the program
    case SYS_SPU_THREAD_STOP_YIELD: return true;
    case SYS_SPU_THREAD_STOP_GROUP_EXIT: {
      u32 v = 0;
      if (!s.pop_out_mbox(v)) { sys_.fatal("sys_spu_thread_group_exit(): the outbound mailbox is empty"); return false; }
      std::lock_guard<std::mutex> lk(sys_.m_);
      SpuSystem::Group* g = sys_.find_group_locked(group_id_);
      if (g && !g->join_state) {
        g->join_state = SYS_SPU_THREAD_GROUP_JOIN_GROUP_EXIT;
        g->exit_status = static_cast<s32>(v);
        g->terminating = true;
        for (auto& t : g->threads)
          if (t && t.get() != this) t->spu_.request_stop();
      }
      return false;
    }
    case SYS_SPU_THREAD_STOP_THREAD_EXIT: {
      u32 v = 0;
      if (!s.pop_out_mbox(v)) { sys_.fatal("sys_spu_thread_exit(): the outbound mailbox is empty"); return false; }
      std::lock_guard<std::mutex> lk(sys_.m_);
      exit_status_ = static_cast<s32>(v);
      exited_normally_ = true;
      return false;
    }
    case SYS_SPU_THREAD_STOP_RECEIVE_EVENT: case SYS_SPU_THREAD_STOP_TRY_RECEIVE_EVENT: {
      const bool blocking = code == SYS_SPU_THREAD_STOP_RECEIVE_EVENT;
      u32 spuq = 0;
      if (!s.pop_out_mbox(spuq)) { sys_.fatal("sys_spu_thread_receive_event(): the outbound mailbox is empty"); return false; }
      if (s.in_mbox_count()) { s.push_in_mbox(static_cast<u32>(LV2_EBUSY), true); return true; }
      u32 queue = 0;
      bool bound = false;
      {
        std::lock_guard<std::mutex> lk(sys_.m_);
        for (const Bound& b : spuq_)
          if (b.used && b.num == spuq) { bound = true; queue = b.queue; }
      }
      if (!bound || !H.receive_event) { s.push_in_mbox(static_cast<u32>(LV2_EINVAL)); return true; }
      u64 ev[4] = {0, 0, 0, 0};
      s32 err = 0;
      for (;;) {
        if (H.receive_event(queue, ev, blocking ? 2000 : 0, err)) {
          s.push_in_mbox(static_cast<u32>(LV2_OK));
          // the mailbox holds four entries: status and data1..data3 (low words)
          // (status was pushed first; data in order)
          s.push_in_mbox(static_cast<u32>(ev[1]));
          s.push_in_mbox(static_cast<u32>(ev[2]));
          s.push_in_mbox(static_cast<u32>(ev[3]));
          return true;
        }
        if (err) { s.push_in_mbox(static_cast<u32>(err)); return true; }
        if (!blocking) { s.push_in_mbox(static_cast<u32>(LV2_EBUSY)); return true; }
        if (s.stop_requested()) return false;
      }
    }
    default: break;
  }
  char b[160];
  std::snprintf(b, sizeof b, "SPU thread 0x%x (%s) executed stop 0x%04x at 0x%05x: not an lv2 SPU call that is implemented", id_, init_.name.c_str(), code, s.pc - 4);
  sys_.fatal(b);
  return false;
}

void SpuThread::body() {
  set_thread_name("spu");
  const StopReason r = spu_.run();
  if (r == StopReason::Fault) sys_.fatal("SPU thread 0x" + [&] { char b[16]; std::snprintf(b, sizeof b, "%x", id_); return std::string(b); }() + " (" + init_.name + "): " + spu_.fault_message());
  if (r == StopReason::Halt) sys_.fatal("SPU thread " + init_.name + " executed a halt instruction at 0x" + [&] { char b[16]; std::snprintf(b, sizeof b, "%05x", spu_.pc - 4); return std::string(b); }());
  sys_.thread_stopped(*this);
}

// ---- SpuSystem ----

SpuSystem::SpuSystem(SystemHost host) : host_(std::move(host)), free_slots_(kMaxSpus) {}

SpuSystem::~SpuSystem() { shutdown(); }

void SpuSystem::fatal(const std::string& msg) {
  if (host_.fatal) {
    host_.fatal(msg);
    return;
  }
  std::fprintf(stderr, "[spu] fatal: %s\n", msg.c_str());
  std::abort();
}

u8* SpuSystem::resolve(u64 ea, u32 size) {
  if (ea >= kSpuThreadBase && ea < static_cast<u64>(kSpuThreadBase) + kMaxSpus * kSpuThreadStride) {
    const u32 slot = static_cast<u32>((ea - kSpuThreadBase) / kSpuThreadStride);
    const u32 off = static_cast<u32>((ea - kSpuThreadBase) % kSpuThreadStride);
    std::lock_guard<std::mutex> lk(m_);
    SpuThread* t = slot_thread_[slot];
    if (!t || static_cast<u64>(off) + size > kLsSize) return nullptr;
    return t->spu_.ls() + off;
  }
  if (!host_.mem || ea + size > host_.mem_size || ea + size < ea) return nullptr;
  if (host_.is_mapped && !host_.is_mapped(static_cast<u32>(ea), size)) return nullptr;
  return host_.mem + ea;
}

SpuSystem::Group* SpuSystem::find_group_locked(u32 id) {
  auto it = groups_.find(id);
  return it == groups_.end() ? nullptr : it->second.get();
}

SpuThread* SpuSystem::find_thread(u32 thread_id) {
  std::lock_guard<std::mutex> lk(m_);
  for (auto& kv : groups_)
    for (auto& t : kv.second->threads)
      if (t && t->id() == thread_id) return t.get();
  return nullptr;
}

GroupState SpuSystem::group_state(u32 id) {
  std::lock_guard<std::mutex> lk(m_);
  Group* g = find_group_locked(id);
  return g ? g->state : GroupState::Destroyed;
}

s32 SpuSystem::group_create(u32 num, s32 prio, s32 type, const std::string& name, u32* id) {
  if (num < 1 || num > kMaxSpus || prio < 16 || prio > 255) return LV2_EINVAL;
  switch (type) {
    case SYS_SPU_THREAD_GROUP_TYPE_NORMAL: case SYS_SPU_THREAD_GROUP_TYPE_SYSTEM: case SYS_SPU_THREAD_GROUP_TYPE_MEMORY_FROM_CONTAINER:
    case SYS_SPU_THREAD_GROUP_TYPE_NON_CONTEXT: case SYS_SPU_THREAD_GROUP_TYPE_EXCLUSIVE_NON_CONTEXT: case SYS_SPU_THREAD_GROUP_TYPE_COOPERATE_WITH_SYSTEM:
      break;
    default: return LV2_EINVAL;
  }
  std::lock_guard<std::mutex> lk(m_);
  auto g = std::make_unique<Group>();
  g->id = next_group_;
  next_group_ += 0x100;
  g->num = num;
  g->prio = prio;
  g->type = type;
  g->name = name;
  g->threads.resize(num);
  *id = g->id;
  groups_[g->id] = std::move(g);
  return LV2_OK;
}

s32 SpuSystem::thread_initialize(u32 group_id, u32 spu_num, const SpuThreadInit& init, u32* thread_id) {
  std::lock_guard<std::mutex> lk(m_);
  Group* g = find_group_locked(group_id);
  if (!g) return LV2_ESRCH;
  if (g->state != GroupState::NotInitialized) return LV2_ESTAT;
  // lv2: spu_num is a label below 256 that the game picks (it need not be below the group size); threads are kept in initialisation order
  if (spu_num >= 256) return LV2_EINVAL;
  for (auto& o : g->threads)
    if (o && o->index() == spu_num) return LV2_EBUSY;
  if (init.image.entry & 3) return LV2_EINVAL;
  auto t = std::make_unique<SpuThread>(*this, next_thread_++, group_id, spu_num);
  t->init_ = init;
  *thread_id = t->id();
  g->threads[g->initialized] = std::move(t);
  if (++g->initialized == g->num) g->state = GroupState::Initialized;
  return LV2_OK;
}

s32 SpuSystem::thread_set_argument(u32 thread_id, const u64 args[4]) {
  SpuThread* t = find_thread(thread_id);
  if (!t) return LV2_ESRCH;
  std::lock_guard<std::mutex> lk(m_);
  for (int i = 0; i < 4; i++) t->init_.args[i] = args[i];
  return LV2_OK;
}

s32 SpuSystem::thread_get_exit_status(u32 thread_id, s32* status) {
  SpuThread* t = find_thread(thread_id);
  if (!t) return LV2_ESRCH;
  std::lock_guard<std::mutex> lk(m_);
  if (!t->finished_ || !t->exited_normally_) return LV2_ESTAT;
  *status = t->exit_status_;
  return LV2_OK;
}

// Loads the image and starts the host threads of a group whose SPUs are free. m_ is held.
void SpuSystem::schedule_locked() {
  std::vector<Group*> ready;
  for (auto& kv : groups_)
    if (kv.second->state == GroupState::Ready) ready.push_back(kv.second.get());
  std::stable_sort(ready.begin(), ready.end(), [](Group* a, Group* b) { return a->prio < b->prio; });  // smaller value = higher priority
  for (Group* g : ready) {
    if (free_slots_ < g->num) continue;
    g->state = GroupState::Running;
    g->running = g->num;
    for (auto& t : g->threads) {
      if (!t) continue;
      if (t->th_.joinable()) t->th_.join();  // a previous run of this thread
      u32 slot = 0;
      while (slot_used_[slot]) slot++;
      slot_used_[slot] = true;
      slot_thread_[slot] = t.get();
      t->slot_ = slot;
      free_slots_--;
      Spu& s = t->spu_;
      s.reset();
      s.clear_stop_request();
      t->finished_ = false;
      t->exited_normally_ = false;
      t->exit_status_ = 0;
      for (const Segment& seg : t->init_.image.segs) {
        if (seg.type == SYS_SPU_SEGMENT_TYPE_COPY) {
          const u8* src = resolve(seg.addr, seg.size);
          if (!src || static_cast<u64>(seg.ls) + seg.size > kLsSize) { fatal("SPU image segment is not readable or does not fit the local store"); continue; }
          std::memcpy(s.ls() + seg.ls, src, seg.size);
        } else if (seg.type == SYS_SPU_SEGMENT_TYPE_FILL) {
          if (static_cast<u64>(seg.ls) + seg.size > kLsSize) { fatal("SPU image fill segment does not fit the local store"); continue; }
          // fill value: the 32 bit value repeated (0 for .bss)
          for (u32 i = 0; i < seg.size; i++) s.ls()[seg.ls + i] = static_cast<u8>(seg.addr >> (8 * (3 - (i & 3))));
        }
      }
      s.set_snr_mode(static_cast<u32>(t->cfg_ & 3));
      s.pc = t->init_.image.entry;
      s.r[1] = Quad::from_words(0x3FFF0, 0, 0, 0);
      for (int i = 0; i < 4; i++) { Quad q = Quad::zero(); q.set_d(0, t->init_.args[i]); s.r[3 + i] = q; }
    }
    if (g->run_c && host_.send_event) host_.send_event(g->run_q, SYS_SPU_THREAD_GROUP_EVENT_RUN_KEY, g->id, 0, 0);
    for (auto& t : g->threads)
      if (t) {
        SpuThread* tp = t.get();
        t->th_ = std::thread([tp] { tp->body(); });
      }
  }
}

s32 SpuSystem::group_start(u32 id) {
  std::lock_guard<std::mutex> lk(m_);
  Group* g = find_group_locked(id);
  if (!g) return LV2_ESRCH;
  if (g->state != GroupState::Initialized) return LV2_ESTAT;
  g->join_state = 0;
  g->exit_status = 0;
  g->terminating = false;
  g->state = GroupState::Ready;
  schedule_locked();
  return LV2_OK;
}

void SpuSystem::thread_stopped(SpuThread& t) {
  std::lock_guard<std::mutex> lk(m_);
  Group* g = find_group_locked(t.group_id_);
  t.finished_ = true;
  if (t.slot_ != ~0u) {
    slot_used_[t.slot_] = false;
    slot_thread_[t.slot_] = nullptr;
    t.slot_ = ~0u;
    free_slots_++;
  }
  if (g && g->running && --g->running == 0) {
    if (!g->join_state) g->join_state = SYS_SPU_THREAD_GROUP_JOIN_ALL_THREADS_EXIT;
    g->state = GroupState::Initialized;
    g->terminating = false;
  }
  schedule_locked();
  cv_.notify_all();
}

s32 SpuSystem::group_join(u32 id, JoinResult* out, u64 timeout_us) {
  std::unique_lock<std::mutex> lk(m_);
  Group* g = find_group_locked(id);
  if (!g) return LV2_ESRCH;
  if (g->state == GroupState::NotInitialized) return LV2_ESTAT;
  auto done = [&] {
    Group* gg = find_group_locked(id);
    return !gg || (gg->state == GroupState::Initialized && gg->join_state != 0);
  };
  if (timeout_us) {
    if (!timed_wait(cv_, lk, std::chrono::microseconds(timeout_us), done)) return LV2_ETIMEDOUT;
  } else {
    cv_.wait(lk, done);
  }
  g = find_group_locked(id);
  if (!g) return LV2_ESRCH;
  out->cause = g->join_state;
  out->status = g->exit_status;
  g->join_state = 0;
  return LV2_OK;
}

s32 SpuSystem::group_terminate(u32 id, s32 value) {
  std::unique_lock<std::mutex> lk(m_);
  Group* g = find_group_locked(id);
  if (!g) return LV2_ESRCH;
  if (g->state == GroupState::Initialized && g->join_state == 0) return LV2_ESTAT;  // not running
  if (g->state == GroupState::NotInitialized) return LV2_ESTAT;
  if (g->state == GroupState::Ready) {  // never ran
    g->state = GroupState::Initialized;
    g->exit_status = value;
    g->join_state = SYS_SPU_THREAD_GROUP_JOIN_TERMINATED;
    cv_.notify_all();
    return LV2_OK;
  }
  if (g->state == GroupState::Running || g->state == GroupState::Suspended) {
    g->exit_status = value;
    g->join_state = SYS_SPU_THREAD_GROUP_JOIN_TERMINATED;
    g->terminating = true;
    for (auto& t : g->threads)
      if (t) { t->spu_.set_paused(false); t->spu_.request_stop(); }
    cv_.wait(lk, [&] { Group* gg = find_group_locked(id); return !gg || gg->running == 0; });
    return LV2_OK;
  }
  return LV2_ESTAT;
}

s32 SpuSystem::group_destroy(u32 id) {
  std::unique_ptr<Group> dead;
  {
    std::lock_guard<std::mutex> lk(m_);
    Group* g = find_group_locked(id);
    if (!g) return LV2_ESRCH;
    if (g->state == GroupState::Running || g->state == GroupState::Ready || g->state == GroupState::Suspended || g->state == GroupState::Waiting) return LV2_EBUSY;
    g->state = GroupState::Destroyed;
    dead = std::move(groups_[id]);
    groups_.erase(id);
    cv_.notify_all();
  }
  dead.reset();  // joins the host threads
  return LV2_OK;
}

s32 SpuSystem::group_suspend(u32 id) {
  std::lock_guard<std::mutex> lk(m_);
  Group* g = find_group_locked(id);
  if (!g) return LV2_ESRCH;
  if (g->state != GroupState::Running) return LV2_ESTAT;
  g->state = GroupState::Suspended;
  for (auto& t : g->threads)
    if (t) t->spu_.set_paused(true);
  return LV2_OK;
}

s32 SpuSystem::group_resume(u32 id) {
  std::lock_guard<std::mutex> lk(m_);
  Group* g = find_group_locked(id);
  if (!g) return LV2_ESRCH;
  if (g->state != GroupState::Suspended) return LV2_ESTAT;
  g->state = GroupState::Running;
  for (auto& t : g->threads)
    if (t) t->spu_.set_paused(false);
  return LV2_OK;
}

s32 SpuSystem::group_yield(u32 id) {
  std::lock_guard<std::mutex> lk(m_);
  Group* g = find_group_locked(id);
  if (!g) return LV2_ESRCH;
  if (g->state != GroupState::Running) return LV2_ESTAT;
  return LV2_OK;  // all groups that can run are running (no time slicing): nothing to give up
}

s32 SpuSystem::group_set_priority(u32 id, s32 prio) {
  if (prio < 16 || prio > 255) return LV2_EINVAL;
  std::lock_guard<std::mutex> lk(m_);
  Group* g = find_group_locked(id);
  if (!g) return LV2_ESRCH;
  g->prio = prio;
  return LV2_OK;
}

s32 SpuSystem::group_get_priority(u32 id, s32* prio) {
  std::lock_guard<std::mutex> lk(m_);
  Group* g = find_group_locked(id);
  if (!g) return LV2_ESRCH;
  *prio = g->prio;
  return LV2_OK;
}

s32 SpuSystem::group_connect_event(u32 id, u32 queue, u32 et) {
  if (et != kEvTypes[0] && et != kEvTypes[1] && et != kEvTypes[2]) return LV2_EINVAL;
  if (host_.queue_exists && host_.queue_exists(queue) != 0) return LV2_ESRCH;
  std::lock_guard<std::mutex> lk(m_);
  Group* g = find_group_locked(id);
  if (!g) return LV2_ESRCH;
  bool* c = et == kEvTypes[0] ? &g->run_c : et == kEvTypes[1] ? &g->exc_c : &g->sys_c;
  u32* q = et == kEvTypes[0] ? &g->run_q : et == kEvTypes[1] ? &g->exc_q : &g->sys_q;
  if (*c) return LV2_EISCONN;
  *c = true;
  *q = queue;
  return LV2_OK;
}

s32 SpuSystem::group_disconnect_event(u32 id, u32 et) {
  if (et != kEvTypes[0] && et != kEvTypes[1] && et != kEvTypes[2]) return LV2_EINVAL;
  std::lock_guard<std::mutex> lk(m_);
  Group* g = find_group_locked(id);
  if (!g) return LV2_ESRCH;
  bool* c = et == kEvTypes[0] ? &g->run_c : et == kEvTypes[1] ? &g->exc_c : &g->sys_c;
  if (!*c) return LV2_ENOTCONN;
  *c = false;
  return LV2_OK;
}

s32 SpuSystem::thread_connect_event(u32 thread_id, u32 queue, u32 et, u32 spup) {
  if (spup > 63) return LV2_EINVAL;
  if (et != SYS_SPU_THREAD_EVENT_USER) {
    // DMA exception events (type 2) need MFC exception delivery that this implementation does not have: fail loudly
    fatal("sys_spu_thread_connect_event: event type " + std::to_string(et) + " is not implemented (only SYS_SPU_THREAD_EVENT_USER)");
    return LV2_EINVAL;
  }
  if (host_.queue_exists && host_.queue_exists(queue) != 0) return LV2_ESRCH;
  SpuThread* t = find_thread(thread_id);
  if (!t) return LV2_ESRCH;
  std::lock_guard<std::mutex> lk(m_);
  if (t->spup_used_[spup]) return LV2_EISCONN;
  t->spup_used_[spup] = true;
  t->spup_queue_[spup] = queue;
  return LV2_OK;
}

s32 SpuSystem::thread_disconnect_event(u32 thread_id, u32 et, u32 spup) {
  if (spup > 63 || et != SYS_SPU_THREAD_EVENT_USER) return LV2_EINVAL;
  SpuThread* t = find_thread(thread_id);
  if (!t) return LV2_ESRCH;
  std::lock_guard<std::mutex> lk(m_);
  if (!t->spup_used_[spup]) return LV2_ENOTCONN;
  t->spup_used_[spup] = false;
  return LV2_OK;
}

s32 SpuSystem::group_connect_event_all_threads(u32 id, u32 queue, u64 req, u8* spup_out) {
  if (!req) return LV2_EINVAL;
  if (host_.queue_exists && host_.queue_exists(queue) != 0) return LV2_ESRCH;
  std::lock_guard<std::mutex> lk(m_);
  Group* g = find_group_locked(id);
  if (!g) return LV2_ESRCH;
  for (u32 spup = 0; spup < 64; spup++) {
    if (!((req >> spup) & 1)) continue;
    bool free = true;
    for (auto& t : g->threads)
      if (t && t->spup_used_[spup]) free = false;
    if (!free) continue;
    for (auto& t : g->threads)
      if (t) { t->spup_used_[spup] = true; t->spup_queue_[spup] = queue; }
    *spup_out = static_cast<u8>(spup);
    return LV2_OK;
  }
  return LV2_EISCONN;
}

s32 SpuSystem::group_disconnect_event_all_threads(u32 id, u32 spup) {
  if (spup > 63) return LV2_EINVAL;
  std::lock_guard<std::mutex> lk(m_);
  Group* g = find_group_locked(id);
  if (!g) return LV2_ESRCH;
  for (auto& t : g->threads)
    if (t) t->spup_used_[spup] = false;
  return LV2_OK;
}

s32 SpuSystem::thread_bind_queue(u32 thread_id, u32 queue, u32 spuq_num) {
  // lv2: the queue number is any 32-bit value the game picks (SDK titles use ASCII tags), a thread binds at most four queues
  if (host_.queue_exists && host_.queue_exists(queue) != 0) return LV2_ESRCH;
  SpuThread* t = find_thread(thread_id);
  if (!t) return LV2_ESRCH;
  std::lock_guard<std::mutex> lk(m_);
  SpuThread::Bound* free_slot = nullptr;
  for (auto& b : t->spuq_) {
    if (!b.used) { if (!free_slot) free_slot = &b; continue; }
    if (b.num == spuq_num || b.queue == queue) return LV2_EBUSY;
  }
  if (!free_slot) return LV2_EAGAIN;
  free_slot->used = true;
  free_slot->num = spuq_num;
  free_slot->queue = queue;
  return LV2_OK;
}

s32 SpuSystem::thread_unbind_queue(u32 thread_id, u32 spuq_num) {
  SpuThread* t = find_thread(thread_id);
  if (!t) return LV2_ESRCH;
  std::lock_guard<std::mutex> lk(m_);
  for (auto& b : t->spuq_)
    if (b.used && b.num == spuq_num) { b.used = false; return LV2_OK; }
  return LV2_ESRCH;
}

s32 SpuSystem::thread_write_ls(u32 thread_id, u32 lsa, u64 value, u32 size) {
  SpuThread* t = find_thread(thread_id);
  if (!t) return LV2_ESRCH;
  if ((size != 1 && size != 2 && size != 4 && size != 8) || lsa >= kLsSize || (lsa & (size - 1)) || lsa + size > kLsSize) return LV2_EINVAL;
  u8 b[8];
  for (u32 i = 0; i < size; i++) b[i] = static_cast<u8>(value >> (8 * (size - 1 - i)));
  std::memcpy(t->spu_.ls() + lsa, b, size);
  return LV2_OK;
}

s32 SpuSystem::thread_read_ls(u32 thread_id, u32 lsa, u64* value, u32 size) {
  SpuThread* t = find_thread(thread_id);
  if (!t) return LV2_ESRCH;
  if ((size != 1 && size != 2 && size != 4 && size != 8) || lsa >= kLsSize || (lsa & (size - 1)) || lsa + size > kLsSize) return LV2_EINVAL;
  u64 v = 0;
  for (u32 i = 0; i < size; i++) v = (v << 8) | t->spu_.ls()[lsa + i];
  *value = v;
  return LV2_OK;
}

s32 SpuSystem::thread_write_snr(u32 thread_id, u32 number, u32 value) {
  if (number > 1) return LV2_EINVAL;
  SpuThread* t = find_thread(thread_id);
  if (!t) return LV2_ESRCH;
  t->spu_.write_snr(static_cast<int>(number), value);
  return LV2_OK;
}

s32 SpuSystem::thread_write_spu_mb(u32 thread_id, u32 value) {
  SpuThread* t = find_thread(thread_id);
  if (!t) return LV2_ESRCH;
  t->spu_.push_in_mbox(value, true);
  return LV2_OK;
}

s32 SpuSystem::thread_set_spu_cfg(u32 thread_id, u64 value) {
  if (value > 3) return LV2_EINVAL;
  SpuThread* t = find_thread(thread_id);
  if (!t) return LV2_ESRCH;
  std::lock_guard<std::mutex> lk(m_);
  t->cfg_ = value;
  t->spu_.set_snr_mode(static_cast<u32>(value));
  return LV2_OK;
}

s32 SpuSystem::thread_get_spu_cfg(u32 thread_id, u64* value) {
  SpuThread* t = find_thread(thread_id);
  if (!t) return LV2_ESRCH;
  std::lock_guard<std::mutex> lk(m_);
  *value = t->cfg_;
  return LV2_OK;
}

void SpuSystem::shutdown() {
  std::vector<std::unique_ptr<Group>> all;
  {
    std::lock_guard<std::mutex> lk(m_);
    for (auto& kv : groups_) {
      for (auto& t : kv.second->threads)
        if (t) { t->spu_.set_paused(false); t->spu_.request_stop(); }
      all.push_back(std::move(kv.second));
    }
    groups_.clear();
  }
  all.clear();
}

}  // namespace ps3rt::spu
