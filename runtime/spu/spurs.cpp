// SPURS kernel and taskset policy module, host implementation (see include/ps3rt/spurs.hpp and docs/SPU.md).
#include "ps3rt/spurs.hpp"
#include "ps3rt/profile.hpp"
#include "ps3rt/timed_wait.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <thread>
#include <vector>

namespace ps3rt::spu {

namespace {

const bool g_trace = std::getenv("PS3RT_SPU_TRACE") != nullptr;  // PM level trace (debugging aid)
// SPURS workload priorities: 1 is the highest, 15 the lowest, 0 forbids the SPU (the kernel works with 16 - priority)
inline int eff_priority(int p) { return p == 0 ? 0 : 16 - p; }
std::atomic<u64> g_job_insns{0}, g_job_ns{0}, g_jobs{0};  // job run statistics (PS3RT_SPU_STATS)
std::mutex g_ts_mutex;  // serialises every host side read-modify-write of taskset / SPURS words

struct TsGuard {  // host side read-modify-write of taskset / SPURS words: SPU code updates the same words with atomics (signals, event flags), so exclude those too
  std::lock_guard<std::mutex> a{g_ts_mutex}, b{reservation_mutex()};
};

inline std::atomic<u32>* word_at(u8* base, u32 ea) { return reinterpret_cast<std::atomic<u32>*>(base + ea); }

struct Bits {  // a 128 bit task set as four host order words (task t: word t / 32, mask 0x80000000 >> (t % 32))
  u32 w[4] = {0, 0, 0, 0};
  bool any() const { return (w[0] | w[1] | w[2] | w[3]) != 0; }
  bool test(u32 t) const { return (w[t >> 5] & (0x80000000u >> (t & 31))) != 0; }
  void set(u32 t) { w[t >> 5] |= 0x80000000u >> (t & 31); }
  void clr(u32 t) { w[t >> 5] &= ~(0x80000000u >> (t & 31)); }
};
Bits operator&(const Bits& a, const Bits& b) { Bits r; for (int i = 0; i < 4; i++) r.w[i] = a.w[i] & b.w[i]; return r; }
Bits operator|(const Bits& a, const Bits& b) { Bits r; for (int i = 0; i < 4; i++) r.w[i] = a.w[i] | b.w[i]; return r; }
Bits andn(const Bits& a, const Bits& b) { Bits r; for (int i = 0; i < 4; i++) r.w[i] = a.w[i] & ~b.w[i]; return r; }

}  // namespace

// ---- guest memory words ----

u32 TasksetOps::rd32(u32 ea) const { return be32(word_at(host.mem, ea)->load(std::memory_order_relaxed)); }
void TasksetOps::wr32(u32 ea, u32 v) const { word_at(host.mem, ea)->store(be32(v), std::memory_order_relaxed); }

namespace {
Bits read_bits(const TasksetOps& o, u32 ea) {
  Bits b;
  for (int i = 0; i < 4; i++) b.w[i] = o.rd32(ea + 4 * i);
  return b;
}
void write_bits(const TasksetOps& o, u32 ea, const Bits& b) {
  for (int i = 0; i < 4; i++) o.wr32(ea + 4 * i, b.w[i]);
}
bool mapped(const SpursHost& h, u32 ea, u32 size) {
  if (static_cast<u64>(ea) + size > h.mem_size) return false;
  return !h.is_mapped || h.is_mapped(ea, size);
}
}  // namespace

// ---- PPU side taskset operations ----

s32 TasksetOps::init_taskset(u32 spurs_ea, u32 taskset_ea, u64 args, u32 size, s32 enable_clear_ls) {
  if (!spurs_ea || !taskset_ea) return CELL_SPURS_TASK_ERROR_NULL_POINTER;
  if ((spurs_ea & 127) || (taskset_ea & 127)) return CELL_SPURS_TASK_ERROR_ALIGN;
  if (size < tsoff::size + 8 || !mapped(host, taskset_ea, size)) return CELL_SPURS_TASK_ERROR_INVAL;
  TsGuard lk;   // also excludes the SPU side getllar/putllc updates of the same words
  std::memset(host.mem + taskset_ea, 0, size);
  wr32(taskset_ea + tsoff::spurs + 4, spurs_ea);
  wr32(taskset_ea + tsoff::args, static_cast<u32>(args >> 32));
  wr32(taskset_ea + tsoff::args + 4, static_cast<u32>(args));
  host.mem[taskset_ea + tsoff::enable_clear_ls] = enable_clear_ls > 0 ? 1 : 0;
  wr32(taskset_ea + tsoff::size, size);
  host.mem[taskset_ea + tsoff::wkl_flag_wait_task] = 0x80;
  return 0;
}

s32 TasksetOps::create_task(u32 taskset_ea, u32* task_id, u32 elf, u32 context, u32 size, const u32* ls_pattern, const u32* argument, u32 sdk_version) {
  if (!taskset_ea || !elf) return CELL_SPURS_TASK_ERROR_NULL_POINTER;
  if (elf & 15) return CELL_SPURS_TASK_ERROR_ALIGN;
  if (sdk_version < 0x27FFFF ? (context & 15) : (context & 127)) return CELL_SPURS_TASK_ERROR_ALIGN;
  u32 alloc_blocks = 0;
  if (context) {
    if (size < 0x400) return CELL_SPURS_TASK_ERROR_INVAL;
    alloc_blocks = size > 0x3D400 ? 0x7A : ((size - 0x400) >> 11);
    if (ls_pattern) {
      u32 blocks = 0;
      for (int i = 0; i < 4; i++) for (u32 v = ls_pattern[i]; v; v &= v - 1) blocks++;
      if (blocks > alloc_blocks) return CELL_SPURS_TASK_ERROR_INVAL;
      if (ls_pattern[0] & 0xFC000000u) return CELL_SPURS_TASK_ERROR_INVAL;  // the SPURS management area cannot be saved
    }
  }
  TsGuard lk;   // also excludes the SPU side getllar/putllc updates of the same words
  Bits en = read_bits(*this, taskset_ea + tsoff::enabled);
  u32 id = kSpursMaxTask;
  for (u32 t = 0; t < kSpursMaxTask; t++)
    if (!en.test(t)) { id = t; break; }
  if (id >= kSpursMaxTask) return CELL_SPURS_TASK_ERROR_AGAIN;
  en.set(id);
  write_bits(*this, taskset_ea + tsoff::enabled, en);
  const u32 ti = taskset_ea + tsoff::task_info + id * tsoff::task_info_size;
  for (int i = 0; i < 4; i++) wr32(ti + 4 * i, argument ? argument[i] : 0);
  wr32(ti + 0x10, 0);
  wr32(ti + 0x14, elf);
  wr32(ti + 0x18, 0);
  wr32(ti + 0x1C, context | alloc_blocks);
  for (int i = 0; i < 4; i++) wr32(ti + 0x20 + 4 * i, ls_pattern ? ls_pattern[i] : 0);
  *task_id = id;
  return 0;
}

s32 TasksetOps::task_start(u32 taskset_ea, u32 task_id) {
  if (task_id >= kSpursMaxTask) return CELL_SPURS_TASK_ERROR_INVAL;
  TsGuard lk;   // also excludes the SPU side getllar/putllc updates of the same words
  const u32 a = taskset_ea + tsoff::pending_ready + 4 * (task_id >> 5);
  wr32(a, rd32(a) | (0x80000000u >> (task_id & 31)));
  return 0;
}

s32 TasksetOps::send_signal(u32 taskset_ea, u32 task_id, bool* wake) {
  *wake = false;
  if (!taskset_ea) return CELL_SPURS_TASK_ERROR_NULL_POINTER;
  if (taskset_ea & 127) return CELL_SPURS_TASK_ERROR_ALIGN;
  if (task_id >= kSpursMaxTask || rd32(taskset_ea + tsoff::wid) >= 32) return CELL_SPURS_TASK_ERROR_INVAL;
  TsGuard lk;   // also excludes the SPU side getllar/putllc updates of the same words
  const u32 k = task_id >> 5;
  const u32 mask = 0x80000000u >> (task_id & 31);
  const u32 signalled = rd32(taskset_ea + tsoff::signalled + 4 * k), running = rd32(taskset_ea + tsoff::running + 4 * k),
            ready = rd32(taskset_ea + tsoff::ready + 4 * k), waiting = rd32(taskset_ea + tsoff::waiting + 4 * k),
            enabled = rd32(taskset_ea + tsoff::enabled + 4 * k), pready = rd32(taskset_ea + tsoff::pending_ready + 4 * k);
  if ((running & waiting) || (ready & pready) || ((signalled | waiting | pready | running | ready) & ~enabled) || !(enabled & mask))
    return CELL_SPURS_TASK_ERROR_SRCH;
  *wake = (~signalled & waiting & mask) != 0;
  wr32(taskset_ea + tsoff::signalled + 4 * k, signalled | mask);
  return 0;
}

// ---- LS contexts of the SPURS kernel (0x100) and the taskset policy module (0x2700) ----

namespace {
enum : u32 {
  // SpursKernelContext at 0x100
  kKctx = 0x100, kK_spurs = 0x1C0, kK_spuNum = 0x1C8, kK_dmaTag = 0x1CC, kK_wklCurrentAddr = 0x1D0, kK_wklCurrentUniqueId = 0x1D8, kK_wklCurrentId = 0x1DC,
  kK_exitToKernel = 0x1E0, kK_selectWorkload = 0x1E4, kK_moduleId = 0x1E8,
  // SpursTasksetContext at 0x2700
  kTctx = 0x2700, kT_taskInfo = 0x2780, kT_taskset = 0x27B8, kT_kernelMgmt = 0x27C0, kT_syscall = 0x27C4, kT_spuNum = 0x27CC, kT_dmaTag = 0x27D0,
  kT_taskId = 0x27D4, kT_moduleId = 0x2840, kT_savedLr = 0x2C80, kT_savedSp = 0x2C90, kT_savedR80 = 0x2CA0, kT_savedFpscr = 0x2FA0,
  kT_savedTagMask = 0x2FB0, kT_savedEventMask = 0x2FB4, kT_tasksetMgmt = 0x2FB8, kT_guidAddr = 0x2FBC, kT_x2FC0 = 0x2FC0, kT_x2FC8 = 0x2FC8,
  kT_exitCode = 0x2FD0, kT_x2FD4 = 0x2FD4,
};
enum : s32 { SYSCALL_EXIT = 0, SYSCALL_YIELD = 1, SYSCALL_WAIT_SIGNAL = 2, SYSCALL_POLL = 3, SYSCALL_RECV_WKL_FLAG = 4 };
enum Request { REQ_POLL_SIGNAL, REQ_DESTROY_TASK, REQ_YIELD_TASK, REQ_WAIT_SIGNAL, REQ_POLL, REQ_WAIT_WKL_FLAG, REQ_SELECT_TASK, REQ_RECV_WKL_FLAG };
}  // namespace

struct SpursKernel::Env : SpuEnv {
  SpursKernel* k = nullptr;
  u32 spu_num = 0;
  // state of the current taskset policy module run
  u32 taskset = 0;
  u32 wid = 0;
  u32 task_id = 0xFFFFFFFF;
  bool pm_exit = false;
  std::string task_desc;
  u8* map_ea(u64 ea, u32 size) override {
    if (ea + size > k->host_.mem_size || ea + size < ea) return nullptr;
    if (k->host_.is_mapped && !k->host_.is_mapped(static_cast<u32>(ea), size)) return nullptr;
    return k->host_.mem + ea;
  }
  bool on_stop(Spu& s, u32 code) override;
  bool on_out_intr_mbox(Spu& s, u32 value) override;

  // ---- taskset policy module ----
  s32 process_request(Spu& s, Request req, u32* sel_task, u32* sel_waiting);
  void save_context_regs(Spu& s);
  s32 save_task_context(Spu& s);
  s32 load_elf(Spu& s, u32 elf, bool skip_writable, u32* entry, u32* lowest);
  void dispatch(Spu& s);
  s32 syscall(Spu& s, u32 num, u32 arg);
  void mirror_taskset(Spu& s);
  bool poll_status();
  void init_ls(Spu& s);
  bool run_job(Spu& s, const SpursJob& j);
};

SpursKernel::SpursKernel(SpursHost host, u32 spurs_ea, u32 n_spus, bool second_version, u32 sdk_version)
    : host_(std::move(host)), ops_(host_), spurs_ea_(spurs_ea), n_spus_(n_spus), second_(second_version), sdk_(sdk_version) {
  for (u32 i = 0; i < n_spus_; i++) threads_.emplace_back([this, i] { spu_main(i); });
  if (std::getenv("PS3RT_SPU_SAMPLE")) {
    // PS3RT_SPU_SAMPLE=1: every 10 ms note the program counter of each SPURS SPU that is running something, print the most frequent ones every 2 s
    // (where do the SPU threads spend their time: a polling loop shows up as a handful of addresses)
    threads_.emplace_back([this] {
      set_thread_name("spusample");
      std::map<u32, unsigned> hist;
      unsigned rounds = 0;
      while (!stop_.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        {
          std::lock_guard<std::mutex> lk(m_);
          for (u32 i = 0; i < kSpursMaxSpu; i++)
            if (live_[i]) ++hist[live_[i]->pc];
        }
        if (++rounds % 200 == 0) {
          std::vector<std::pair<unsigned, u32>> v;
          for (auto& [pc, n] : hist) v.push_back({n, pc});
          std::sort(v.rbegin(), v.rend());
          std::fprintf(stderr, "[spu sample]");
          for (size_t i = 0; i < v.size() && i < 8; ++i) std::fprintf(stderr, " 0x%05x:%u", v[i].second, v[i].first);
          std::fprintf(stderr, "\n");
          hist.clear();
        }
      }
    });
  }
}

void SpursKernel::stop_threads() {
  stop_.store(true);
  {
    std::lock_guard<std::mutex> lk(m_);
    for (Spu* s : live_)
      if (s) s->request_stop();
  }
  cv_.notify_all();
}

namespace {
void print_job_stats() {
  std::fprintf(stderr, "[spurs] %llu jobs, %llu SPU instructions in %.2f s of SPU thread time: %.0f MIPS, %.0f instructions per job\n",
               static_cast<unsigned long long>(g_jobs.load()), static_cast<unsigned long long>(g_job_insns.load()), g_job_ns.load() / 1e9,
               g_job_insns.load() / (g_job_ns.load() / 1e3 + 1e-9), static_cast<double>(g_job_insns.load()) / g_jobs.load());
}
}  // namespace

SpursKernel::~SpursKernel() {
  stop_threads();
  for (auto& t : threads_)
    if (t.joinable()) t.join();
}

void SpursKernel::fatal(const std::string& m) {
  if (host_.fatal) {
    host_.fatal(m);
    return;
  }
  std::fprintf(stderr, "[spurs] fatal: %s\n", m.c_str());
  std::abort();
}

void SpursKernel::wake() {
  wake_gen_.fetch_add(1);
  std::lock_guard<std::mutex> lk(m_);
  cv_.notify_all();
}

bool SpursKernel::has_workloads() {
  std::lock_guard<std::mutex> lk(m_);
  for (auto& w : wk_)
    if (w.in_use) return true;
  return false;
}

s32 SpursKernel::attach_event_queue(u32 queue, u8* port, bool dynamic) {
  std::lock_guard<std::mutex> lk(m_);
  const u32 lo = dynamic ? 16 : 0, hi = dynamic ? 63 : 15;
  for (u32 p = lo; p <= hi; p++)
    if (!port_used_[p]) {
      port_used_[p] = true;
      port_queue_[p] = queue;
      *port = static_cast<u8>(p);
      return 0;
    }
  return CELL_SPURS_CORE_ERROR_AGAIN;
}

s32 SpursKernel::detach_event_queue(u8 port) {
  std::lock_guard<std::mutex> lk(m_);
  if (port > 63 || !port_used_[port]) return CELL_SPURS_CORE_ERROR_SRCH;
  port_used_[port] = false;
  return 0;
}

s32 SpursKernel::finalize() {
  {
    std::lock_guard<std::mutex> lk(m_);
    for (auto& w : wk_)
      if (w.in_use) return CELL_SPURS_CORE_ERROR_BUSY;
  }
  stop_threads();
  for (auto& t : threads_)
    if (t.joinable()) t.join();
  threads_.clear();
  return 0;
}

u32 SpursKernel::workload_taskset(u32 wid) {
  std::lock_guard<std::mutex> lk(m_);
  return wid < kSpursMaxWorkload && wk_[wid].in_use ? wk_[wid].taskset : 0;
}

s32 SpursKernel::set_priorities(u32 wid, const u8 priority[8]) {
  std::lock_guard<std::mutex> lk(m_);
  if (wid >= kSpursMaxWorkload || !wk_[wid].in_use) return CELL_SPURS_CORE_ERROR_SRCH;
  for (int i = 0; i < 8; i++) {
    if (priority[i] > 15) return CELL_SPURS_CORE_ERROR_INVAL;
    wk_[wid].priority[i] = priority[i];
  }
  return 0;
}

s32 SpursKernel::add_taskset_workload(u32 taskset_ea, const u8 priority[8], u32 min_c, u32 max_c, const std::string& name, u32* wid) {
  return add_workload(taskset_ea, nullptr, priority, min_c, max_c, name, wid);
}

s32 SpursKernel::add_jobqueue_workload(std::shared_ptr<SpursJobQueue> jq, const u8 priority[8], u32 min_c, u32 max_c, const std::string& name, u32* wid) {
  return add_workload(0, std::move(jq), priority, min_c, max_c, name, wid);
}

s32 SpursKernel::add_workload(u32 taskset_ea, std::shared_ptr<SpursJobQueue> jq, const u8 priority[8], u32 min_c, u32 max_c, const std::string& name, u32* wid) {
  if (min_c == 0) return CELL_SPURS_POLICY_MODULE_ERROR_INVAL;
  for (int i = 0; i < 8; i++)
    if (priority[i] > 15) return CELL_SPURS_POLICY_MODULE_ERROR_INVAL;
  std::lock_guard<std::mutex> lk(m_);
  u32 w = 0;
  const u32 enabled = ops_.rd32(spurs_ea_ + spoff::wklEnabled);
  while (w < kSpursMaxWorkload && ((enabled & (0x80000000u >> w)) || wk_[w].in_use)) w++;
  if (w >= kSpursMaxWorkload) return CELL_SPURS_POLICY_MODULE_ERROR_AGAIN;
  SpursWorkload& k = wk_[w];
  k.taskset = taskset_ea;
  k.jq = std::move(jq);
  for (int i = 0; i < 8; i++) k.priority[i] = priority[i];
  k.min_contention = std::min<u32>(min_c, 8);
  k.max_contention = std::min<u32>(max_c, 8);
  k.name = name;
  k.contention = 0;
  k.shutdown_requested = false;
  k.in_use = true;
  // CellSpurs bookkeeping read by the SPU side libraries (poll code)
  u8* m = host_.mem;
  m[spurs_ea_ + spoff::wklState1 + w] = SPURS_WKL_STATE_RUNNABLE;
  m[spurs_ea_ + spoff::wklStatus1 + w] = 0;
  m[spurs_ea_ + spoff::wklEvent1 + w] = 0;
  m[spurs_ea_ + 0x40 + w] = static_cast<u8>(k.min_contention);
  m[spurs_ea_ + spoff::wklMaxContention + w] = static_cast<u8>(k.max_contention);
  m[spurs_ea_ + spoff::wklReadyCount1 + w] = 0;
  ops_.wr32(spurs_ea_ + spoff::wklEnabled, enabled | (0x80000000u >> w));
  ops_.wr32(spurs_ea_ + spoff::wklMskB, ops_.rd32(spurs_ea_ + spoff::wklMskB) | (0x80000000u >> w));
  if (taskset_ea) ops_.wr32(taskset_ea + tsoff::wid, w);
  if (g_trace) std::fprintf(stderr, "[spurs] workload %u = taskset 0x%x '%s' prio %u %u %u %u %u %u %u %u contention %u..%u\n", w, taskset_ea, name.c_str(), priority[0], priority[1], priority[2], priority[3], priority[4], priority[5], priority[6], priority[7], k.min_contention, k.max_contention);
  *wid = w;
  return 0;
}

s32 SpursKernel::shutdown_workload(u32 wid) {
  std::lock_guard<std::mutex> lk(m_);
  if (wid >= kSpursMaxWorkload || !wk_[wid].in_use) return CELL_SPURS_POLICY_MODULE_ERROR_SRCH;
  if (wk_[wid].shutdown_requested) return CELL_SPURS_POLICY_MODULE_ERROR_STAT;
  wk_[wid].shutdown_requested = true;
  host_.mem[state_ea(wid)] = SPURS_WKL_STATE_SHUTTING_DOWN;
  cv_.notify_all();
  return 0;
}

s32 SpursKernel::wait_workload_shutdown(u32 wid, const std::function<bool()>& cancelled) {
  if (wid >= kSpursMaxWorkload) return CELL_SPURS_POLICY_MODULE_ERROR_INVAL;
  std::unique_lock<std::mutex> lk(m_);
  if (!wk_[wid].in_use) return CELL_SPURS_POLICY_MODULE_ERROR_SRCH;
  if (!wk_[wid].shutdown_requested) return CELL_SPURS_POLICY_MODULE_ERROR_STAT;
  for (;;) {
    bool empty;
    if (wk_[wid].jq) empty = wk_[wid].jq->idle();
    else empty = !read_bits(ops_, wk_[wid].taskset + tsoff::enabled).any();
    if (empty && wk_[wid].contention.load() == 0) break;
    if (cancelled && cancelled()) return CELL_SPURS_POLICY_MODULE_ERROR_STAT;
    timed_wait(cv_, lk, std::chrono::milliseconds(2));
  }
  wk_[wid].in_use = false;
  host_.mem[state_ea(wid)] = SPURS_WKL_STATE_NON_EXISTENT;
  ops_.wr32(spurs_ea_ + spoff::wklEnabled, ops_.rd32(spurs_ea_ + spoff::wklEnabled) & ~(0x80000000u >> wid));
  ops_.wr32(spurs_ea_ + spoff::wklMskB, ops_.rd32(spurs_ea_ + spoff::wklMskB) & ~(0x80000000u >> wid));
  return 0;
}

s32 SpursKernel::wait_task_exit(u32 ts, u32 id, bool block, u32* exit_code, const std::function<bool()>& cancelled) {
  if (id >= kSpursMaxTask) return CELL_SPURS_TASK_ERROR_SRCH;
  std::unique_lock<std::mutex> lk(m_);
  for (;;) {
    const bool exists = read_bits(ops_, ts + tsoff::enabled).test(id);
    if (!exists) {
      if (exit_code) *exit_code = ops_.rd32(ts + kTaskset2ExitCodes + 16 * id);
      return 0;
    }
    if (!block) return CELL_SPURS_TASK_ERROR_AGAIN;
    if (cancelled && cancelled()) return CELL_SPURS_TASK_ERROR_STAT;
    timed_wait(cv_, lk, std::chrono::milliseconds(2));
  }
}

u32 SpursKernel::task_count(u32 ts) {
  std::lock_guard<std::mutex> lk(m_);
  u32 n = 0;
  const Bits b = read_bits(ops_, ts + tsoff::enabled);
  for (u32 t = 0; t < kSpursMaxTask; t++) n += b.test(t) ? 1 : 0;
  return n;
}

// ---- scheduling ----

bool SpursKernel::has_work(const SpursWorkload& w) { return w.jq ? w.jq->pending() : has_work(w.taskset); }

bool SpursKernel::has_work(u32 ts) {
  std::lock_guard<std::mutex> lk(g_ts_mutex);
  const Bits running = read_bits(ops_, ts + tsoff::running), ready = read_bits(ops_, ts + tsoff::ready),
             pready = read_bits(ops_, ts + tsoff::pending_ready), signalled = read_bits(ops_, ts + tsoff::signalled),
             enabled = read_bits(ops_, ts + tsoff::enabled);
  Bits c = andn((ready | pready | signalled) & enabled, running);
  const u8 flag_task = host_.mem[ts + tsoff::wkl_flag_wait_task];
  if (flag_task < kSpursMaxTask) c.clr(flag_task);
  return c.any();
}

bool SpursKernel::other_workload_wants(u32 spu_num, u32 wid) {
  std::lock_guard<std::mutex> lk(m_);
  const SpursWorkload& cur = wk_[wid];
  const int cur_prio = eff_priority(cur.priority[spu_num & 7]);
  for (u32 w = 0; w < kSpursMaxWorkload; w++) {
    if (w == wid) continue;
    const SpursWorkload& o = wk_[w];
    const int prio = eff_priority(o.priority[spu_num & 7]);
    if (!o.in_use || prio == 0 || o.contention.load() >= o.max_contention) continue;
    // a higher priority workload takes the SPU; an equal one shares it while the current workload uses more SPUs than its minimum
    if (!(prio > cur_prio || (prio == cur_prio && cur.contention.load() > cur.min_contention))) continue;
    if (has_work(o)) return true;
  }
  return false;
}

SpursWorkload* SpursKernel::pick(u32 spu_num, u32 avoid) {
  SpursWorkload* best = nullptr;
  int best_prio = 0;
  for (u32 w = 0; w < kSpursMaxWorkload; w++) {
    SpursWorkload& k = wk_[w];
    if (w == avoid || !k.in_use || k.priority[spu_num & 7] == 0) continue;
    if (k.contention.load() >= k.max_contention) continue;
    if (!has_work(k)) continue;
    const int pr = eff_priority(k.priority[spu_num & 7]);
    if (!best || pr > best_prio) { best = &k; best_prio = pr; }
  }
  return best;
}

void SpursKernel::spu_main(u32 spu_num) {
  char tname[16];
  std::snprintf(tname, sizeof tname, "spurs%u", spu_num);  // the profile report lists every SPURS SPU on its own line
  set_thread_name(tname);
  Env env;
  env.k = this;
  env.spu_num = spu_num;
  Spu spu(&env);
  spu.id = 0x5000 + spu_num;
  {
    std::lock_guard<std::mutex> lk(m_);
    live_[spu_num & 7] = &spu;
  }
  u32 avoid = 0xFFFFFFFFu;
  while (!stop_.load()) {
    SpursWorkload* w = nullptr;
    {
      std::unique_lock<std::mutex> lk(m_);
      w = pick(spu_num, avoid);
      if (!w && avoid != 0xFFFFFFFFu) w = pick(spu_num, 0xFFFFFFFFu);
      if (!w) {
        const u64 gen = wake_gen_.load();
        timed_wait(cv_, lk, std::chrono::milliseconds(1), [&] { return stop_.load() || wake_gen_.load() != gen; });
        avoid = 0xFFFFFFFFu;
        continue;
      }
      w->contention.fetch_add(1);
    }
    const u32 wid = static_cast<u32>(w - wk_);
    if (w->jq) run_jobs(spu, env, spu_num, wid);
    else run_taskset(spu, env, spu_num, wid);
    avoid = wid;  // leaving a workload: give another one the chance first
    w->contention.fetch_sub(1);
    std::lock_guard<std::mutex> lk(m_);
    cv_.notify_all();
  }
  std::lock_guard<std::mutex> lk(m_);
  live_[spu_num & 7] = nullptr;
}

// ---- taskset policy module ----

void SpursKernel::Env::init_ls(Spu& s) {
  s.reset();
  u8* ls = s.ls();
  // kernel context
  s.ls_w32(kK_spurs + 4, k->spurs_ea_);
  s.ls_w32(kK_spuNum, spu_num);
  s.ls_w32(kK_dmaTag, 31);
  s.ls_w32(kK_wklCurrentUniqueId, 0x20);
  s.ls_w32(kK_wklCurrentId, wid);
  s.ls_w32(kK_exitToKernel, kSpursKernelExit);
  s.ls_w32(kK_selectWorkload, kSpursKernelSelectWorkload);
  ls[kK_moduleId] = 'T';
  ls[kK_moduleId + 1] = 'K';
  // policy module context
  s.ls_w32(kT_taskset + 4, taskset);
  s.ls_w32(kT_kernelMgmt, kKctx);
  s.ls_w32(kT_syscall, kTasksetPmSyscall);
  s.ls_w32(kT_spuNum, spu_num);
  s.ls_w32(kT_dmaTag, 31);
  s.ls_w32(kT_taskId, 0xFFFFFFFF);
  std::memcpy(ls + kT_moduleId, "SPURSTASK MODULE", 16);
  // HLE entry points: a `stop` instruction at each address the SPURS kernel / policy module provides
  s.ls_w32(kTasksetPmSyscall, 0x2A70);        // task syscalls (bisl through the address kept at 0x27C4)
  s.ls_w32(kSpursKernelSelectWorkload, 0x2290);  // cellSpursModulePollStatus (select workload)
  s.ls_w32(kSpursKernelExit, 0x2808);         // exit to the kernel
  mirror_taskset(s);
}

void SpursKernel::Env::mirror_taskset(Spu& s) {
  if (!taskset) return;
  // the first 128 bytes of the taskset live at LS 0x2700 (tempAreaTaskset): a snapshot for the SPU side
  std::memcpy(s.ls() + kTctx, k->host_.mem + taskset, 0x80);
}

bool SpursKernel::Env::poll_status() { return k->other_workload_wants(spu_num, wid); }

s32 SpursKernel::Env::process_request(Spu& s, Request req, u32* sel_task, u32* sel_waiting) {
  TasksetOps& o = k->ops_;
  const u32 ts = taskset;
  TsGuard lk;   // also excludes the SPU side getllar/putllc updates of the same words
  Bits waiting = read_bits(o, ts + tsoff::waiting), running = read_bits(o, ts + tsoff::running), ready = read_bits(o, ts + tsoff::ready),
       pready = read_bits(o, ts + tsoff::pending_ready), enabled = read_bits(o, ts + tsoff::enabled), signalled = read_bits(o, ts + tsoff::signalled);
  // tasks started by the PPU become ready
  ready = ready | pready;
  pready = Bits();
  if ((waiting & running).any() || andn(ready | running | signalled | waiting, enabled).any()) {
    k->fatal("SPURS taskset 0x" + [&] { char b[16]; std::snprintf(b, sizeof b, "%x", ts); return std::string(b); }() + ": invalid state (a task bit is set that is not enabled, or both running and waiting)");
    return 0;
  }
  u8& flag_task = k->host_.mem[ts + tsoff::wkl_flag_wait_task];
  const u8 last = k->host_.mem[ts + tsoff::last_scheduled_task];
  const u32 me = task_id;
  s32 rc = 0;
  auto me_valid = [&] { return me < kSpursMaxTask; };
  switch (req) {
    case REQ_POLL_SIGNAL:
      if (me_valid() && signalled.test(me)) { rc = 1; signalled.clr(me); }
      break;
    case REQ_DESTROY_TASK:
      if (me_valid()) { running.clr(me); enabled.clr(me); signalled.clr(me); ready.clr(me); waiting.clr(me); }
      break;
    case REQ_YIELD_TASK:
      if (me_valid()) { running.clr(me); waiting.set(me); }
      break;
    case REQ_WAIT_SIGNAL:   // rc 1: the task now waits; rc 0: a signal arrived meanwhile (SPU code sets them too), it is consumed and the task keeps running
      if (me_valid() && !signalled.test(me)) { running.clr(me); ready.clr(me); waiting.set(me); rc = 1; }
      else if (me_valid()) signalled.clr(me);
      break;
    case REQ_POLL: {
      Bits c = andn((ready | signalled) & enabled, running);
      if (flag_task < kSpursMaxTask) c.clr(flag_task);
      rc = c.any() ? 1 : 0;
      break;
    }
    case REQ_WAIT_WKL_FLAG:
      if (flag_task == 0x81) { flag_task = 0x80; rc = 0; }
      else if (flag_task == 0x80) {
        flag_task = static_cast<u8>(me);
        if (me_valid()) { running.clr(me); ready.clr(me); waiting.set(me); }
        rc = 1;
      } else rc = CELL_SPURS_TASK_ERROR_BUSY;
      break;
    case REQ_RECV_WKL_FLAG:
      if (flag_task < kSpursMaxTask) { const u8 t = flag_task; flag_task = 0x80; rc = 1; ready.set(t); waiting.clr(t); }
      else { flag_task = 0x81; rc = 0; }
      break;
    case REQ_SELECT_TASK: {
      Bits c = andn((ready | signalled) & enabled, running);
      if (flag_task < kSpursMaxTask) c.clr(flag_task);
      u32 pick = kSpursMaxTask;
      for (u32 t = static_cast<u32>(last) + 1; t < kSpursMaxTask && pick == kSpursMaxTask; t++)
        if (c.test(t)) pick = t;
      for (u32 t = 0; t <= last && t < kSpursMaxTask && pick == kSpursMaxTask; t++)
        if (c.test(t)) pick = t;
      *sel_task = pick;
      *sel_waiting = 0;
      if (pick != kSpursMaxTask) {
        *sel_waiting = waiting.test(pick) ? 1 : 0;
        k->host_.mem[ts + tsoff::last_scheduled_task] = static_cast<u8>(pick);
        running.set(pick);
        ready.set(pick);
        waiting.clr(pick);
        signalled.clr(pick);  // a pending signal is consumed by the wake-up
      }
      break;
    }
  }
  write_bits(o, ts + tsoff::waiting, waiting);
  write_bits(o, ts + tsoff::running, running);
  write_bits(o, ts + tsoff::ready, ready);
  write_bits(o, ts + tsoff::pending_ready, pready);
  write_bits(o, ts + tsoff::enabled, enabled);
  write_bits(o, ts + tsoff::signalled, signalled);
  mirror_taskset(s);
  return rc;
}

s32 SpursKernel::Env::load_elf(Spu& s, u32 elf, bool skip_writable, u32* entry, u32* lowest) {
  const SpursHost& h = k->host_;
  if (!elf || (elf & 15)) return CELL_SPURS_TASK_ERROR_INVAL;
  if (!mapped(h, elf, 0x34)) return CELL_SPURS_TASK_ERROR_FAULT;
  const u8* e = h.mem + elf;
  auto r32 = [&](const u8* p) { return (static_cast<u32>(p[0]) << 24) | (static_cast<u32>(p[1]) << 16) | (static_cast<u32>(p[2]) << 8) | p[3]; };
  auto r16 = [&](const u8* p) { return static_cast<u32>((p[0] << 8) | p[1]); };
  if (std::memcmp(e, "\x7f" "ELF", 4) != 0 || e[4] != 1 || e[5] != 2 || r16(e + 18) != 0x17) return CELL_SPURS_TASK_ERROR_NOEXEC;
  const u32 phoff = r32(e + 28), phentsize = r16(e + 42), phnum = r16(e + 44);
  if (phentsize < 32 || !mapped(h, elf + phoff, phnum * phentsize)) return CELL_SPURS_TASK_ERROR_FAULT;
  u32 low = kTaskBottom;
  for (u32 i = 0; i < phnum; i++) {
    const u8* ph = e + phoff + i * phentsize;
    if (r32(ph + 12) >= kTaskBottom) break;
    if (r32(ph) != 1) continue;
    if (skip_writable && (r32(ph + 24) & 2)) continue;
    const u32 vaddr = r32(ph + 8), memsz = r32(ph + 20);
    if (vaddr < kTaskTop || static_cast<u64>(vaddr) + memsz > kTaskBottom) return CELL_SPURS_TASK_ERROR_FAULT;
    low = std::min(low, vaddr);
  }
  for (u32 i = 0; i < phnum; i++) {
    const u8* ph = e + phoff + i * phentsize;
    if (r32(ph + 12) >= kTaskBottom) break;
    if (r32(ph) != 1) continue;
    if (skip_writable && (r32(ph + 24) & 2)) continue;
    const u32 off = r32(ph + 4), vaddr = r32(ph + 8), filesz = r32(ph + 16);
    if (!mapped(h, elf + off, filesz)) return CELL_SPURS_TASK_ERROR_FAULT;
    std::memcpy(s.ls() + vaddr, h.mem + elf + off, filesz);
  }
  *entry = r32(e + 24);
  if (lowest) *lowest = low;
  return 0;
}

static bool pattern_block(const u8* ls_pattern_be, u32 block) {  // block 0..127, bit numbering of the task sets
  const u32 w = (static_cast<u32>(ls_pattern_be[(block >> 5) * 4]) << 24) | (static_cast<u32>(ls_pattern_be[(block >> 5) * 4 + 1]) << 16) |
                (static_cast<u32>(ls_pattern_be[(block >> 5) * 4 + 2]) << 8) | ls_pattern_be[(block >> 5) * 4 + 3];
  return (w & (0x80000000u >> (block & 31))) != 0;
}

void SpursKernel::Env::save_context_regs(Spu& s) {
  s.ls_wq(kT_savedLr, s.r[0]);
  s.ls_wq(kT_savedSp, s.r[1]);
  for (int i = 0; i < 48; i++) s.ls_wq(kT_savedR80 + 16 * i, s.r[80 + i]);
}

s32 SpursKernel::Env::save_task_context(Spu& s) {
  const u8* ti = s.ls() + kT_taskInfo;  // TaskInfo copy: +0x18 context storage | blocks, +0x20 ls pattern
  const u32 store_and_blocks = (static_cast<u32>(ti[0x1C]) << 24) | (static_cast<u32>(ti[0x1D]) << 16) | (static_cast<u32>(ti[0x1E]) << 8) | ti[0x1F];
  if (store_and_blocks == 0) return CELL_SPURS_TASK_ERROR_STAT;
  const u32 alloc_blocks = store_and_blocks & 0x7F;
  const u8* pat = ti + 0x20;
  u32 blocks = 0;
  for (u32 i = 0; i < 128; i++) blocks += pattern_block(pat, i);
  if (blocks > alloc_blocks) return CELL_SPURS_TASK_ERROR_STAT;
  // the stack area must be covered by the LS pattern
  for (u32 i = s.ls_r32(kT_savedSp) >> 11; i < 128; i++)
    if (!pattern_block(pat, i)) return CELL_SPURS_TASK_ERROR_STAT;
  u32 tagmask = 0, evmask = 0;
  s.rdch(MFC_RdTagMask, tagmask);
  s.rdch(SPU_RdEventMask, evmask);
  s.ls_w32(kT_savedTagMask, tagmask);
  s.ls_w32(kT_savedEventMask, evmask);
  s.ls_wq(kT_savedFpscr, Quad::from_words(s.fpscr[0], s.fpscr[1], s.fpscr[2], s.fpscr[3]));
  const u32 storage = store_and_blocks & ~0x7Fu;
  if (!mapped(k->host_, storage, 0x400 + alloc_blocks * 0x800)) return CELL_SPURS_TASK_ERROR_STAT;
  std::memcpy(k->host_.mem + storage, s.ls() + kT_savedLr, 0x380);
  u32 slot = 0;  // the blocks of the pattern are stored one after the other (the size function is 0x400 + 0x800 * blocks)
  for (u32 i = 6; i < 128; i++)
    if (pattern_block(pat, i)) std::memcpy(k->host_.mem + storage + 0x400 + (slot++ << 11), s.ls() + (i << 11), 0x800);
  return 0;
}

void SpursKernel::Env::dispatch(Spu& s) {
  u32 task = kSpursMaxTask, waiting = 0;
  process_request(s, REQ_SELECT_TASK, &task, &waiting);
  if (task >= kSpursMaxTask) {  // nothing to run here: leave the policy module
    pm_exit = true;
    task_id = 0xFFFFFFFF;
    return;
  }
  task_id = task;
  if (g_trace) std::fprintf(stderr, "[spurs spu %u ts %05x] dispatch task %u (%s)\n", spu_num, taskset, task, waiting ? "resume" : "start");
  s.ls_w32(kT_taskId, task);
  const u32 ti_ea = taskset + tsoff::task_info + task * tsoff::task_info_size;
  std::memcpy(s.ls() + kT_taskInfo, k->host_.mem + ti_ea, tsoff::task_info_size);
  const u32 elf_raw = k->ops_.rd32(ti_ea + 0x14);
  const u32 elf = elf_raw & ~7u;
  const u32 elf_flags = elf_raw & 7;
  if (elf_flags) k->fatal("SPURS task with ELF address flags " + std::to_string(elf_flags) + " (task exit code container / escape): not implemented");
  char b[48];
  std::snprintf(b, sizeof b, "task %u elf 0x%x", task, elf);
  task_desc = b;
  const bool clear_ls = k->host_.mem[taskset + tsoff::enable_clear_ls] != 0;
  if (!waiting) {
    std::memset(s.ls() + kTaskTop, 0, kTaskBottom - kTaskTop);
    u32 entry = 0, lowest = 0;
    const s32 rc = load_elf(s, elf, false, &entry, &lowest);
    if (rc) { char m[96]; std::snprintf(m, sizeof m, "SPURS task %u: loading the ELF at 0x%x failed (0x%08x)", task, elf, static_cast<u32>(rc)); k->fatal(m); pm_exit = true; return; }
    s.ls_w32(kT_tasksetMgmt, kTctx);
    s.ls_w32(kT_guidAddr, lowest);
    s.ls_w32(kT_exitCode, 0);
    s.ls_w32(kT_x2FD4, 0);
    s.ls_w32(kT_x2FC0, 0);
    s.ls_w32(kT_x2FC0 + 4, 0);
    // registers as spursTasksetStartTask: r3 = task argument (16 bytes), r4 = {spurs ea, taskset args}
    for (auto& q : s.r) q = Quad::zero();
    s.r[3] = Quad::from_bytes(s.ls() + kT_taskInfo);
    Quad a4 = Quad::zero();
    a4.set_d(0, k->spurs_ea_);
    a4.set_d(1, (static_cast<u64>(k->ops_.rd32(taskset + tsoff::args)) << 32) | k->ops_.rd32(taskset + tsoff::args + 4));
    s.r[4] = a4;
    s.pc = entry;
    if (const char* w = std::getenv("PS3RT_SPU_TASKWATCH")) {  // debugging: "ts-hex:lo-hex-hi-hex": trace LS accesses of the tasks of that taskset
      unsigned tsx = 0, lo = 0, hi = 0;
      if (std::sscanf(w, "%x:%x-%x", &tsx, &lo, &hi) == 3 && tsx == taskset) s.set_ls_watch(lo, hi);
    }
  } else {
    if (clear_ls) std::memset(s.ls() + kTaskTop, 0, kTaskBottom - kTaskTop);
    const u8* ti = s.ls() + kT_taskInfo;
    // all blocks saved: nothing to reload from the ELF
    bool full = true;
    for (u32 i = 6; i < 128 && full; i++) full = pattern_block(ti + 0x20, i);
    u32 entry = 0;
    if (!full) {
      const s32 rc = load_elf(s, elf, true, &entry, nullptr);
      if (rc) { k->fatal("SPURS task resume: loading the ELF failed"); pm_exit = true; return; }
    }
    const u32 store_and_blocks = (static_cast<u32>(ti[0x1C]) << 24) | (static_cast<u32>(ti[0x1D]) << 16) | (static_cast<u32>(ti[0x1E]) << 8) | ti[0x1F];
    const u32 storage = store_and_blocks & ~0x7Fu;
    std::memcpy(s.ls() + kT_savedLr, k->host_.mem + storage, 0x380);
    u32 slot = 0;
    for (u32 i = 6; i < 128; i++)
      if (pattern_block(ti + 0x20, i)) std::memcpy(s.ls() + (i << 11), k->host_.mem + storage + 0x400 + (slot++ << 11), 0x800);
    const Quad fp = s.ls_rq(kT_savedFpscr);
    for (int i = 0; i < 4; i++) s.fpscr[i] = fp.w(i);
    s.wrch(MFC_WrTagMask, s.ls_r32(kT_savedTagMask));
    s.wrch(SPU_WrEventMask, s.ls_r32(kT_savedEventMask));
    // restore the callee saved registers and return from the syscall that blocked
    s.r[0] = s.ls_rq(kT_savedLr);
    s.r[1] = s.ls_rq(kT_savedSp);
    for (int i = 0; i < 48; i++) s.r[80 + i] = s.ls_rq(kT_savedR80 + 16 * i);
    s.r[3] = Quad::zero();
    s.pc = s.r[0].w(0);
  }
}

s32 SpursKernel::Env::syscall(Spu& s, u32 num, u32 arg) {
  if (g_trace) std::fprintf(stderr, "[spurs spu %u ts %05x task %u] syscall %u (r4 0x%x)\n", spu_num, taskset, task_id, num & 0xF, s.r[4].w(0));
  // the PM saves the callee saved context first (as the real policy module does), then handles the call
  save_context_regs(s);
  s32 rc = 0;
  bool switched = false;
  switch (num & 0x0F) {
    case SYSCALL_EXIT: {
      if (std::getenv("PS3RT_SPU_TASKWATCH")) {
        s.dump_pc_ring();
        for (u32 a : {0x1e0u, 0x2fb0u, 0x2fc0u}) std::fprintf(stderr, "  ls %05x: %08x %08x %08x %08x\n", a, s.ls_r32(a), s.ls_r32(a + 4), s.ls_r32(a + 8), s.ls_r32(a + 12));
        for (u32 a = s.ls_r32(0x2fb8) + 144; a < s.ls_r32(0x2fb8) + 176; a += 16) std::fprintf(stderr, "  ctx %05x: %08x %08x %08x %08x\n", a, s.ls_r32(a), s.ls_r32(a + 4), s.ls_r32(a + 8), s.ls_r32(a + 12));
        for (u32 a = 0x2ec80; a < 0x2ed00; a += 16) std::fprintf(stderr, "  ls %05x: %08x %08x %08x %08x\n", a, s.ls_r32(a), s.ls_r32(a + 4), s.ls_r32(a + 8), s.ls_r32(a + 12));
      }
      if (s.ls_r32(kT_x2FD4) == 4 || s.ls_r32(kT_x2FC0) != 0 || s.ls_r32(kT_x2FC0 + 4) != 0)
        k->fatal("SPURS task exit with an exit code container is not implemented");
      // the exit code the task left in its LS goes to the taskset (CellSpursTaskset2 keeps one per task) for cellSpursJoinTask2
      if (task_id < kSpursMaxTask && k->ops_.rd32(taskset + tsoff::size) >= kTaskset2Size)
        k->ops_.wr32(taskset + kTaskset2ExitCodes + 16 * task_id, s.ls_r32(kT_exitCode));
      process_request(s, REQ_DESTROY_TASK, nullptr, nullptr);
      switched = true;
      break;
    }
    case SYSCALL_YIELD: {
      u32 dummy;
      const bool kernel_wants = poll_status();
      if (kernel_wants || process_request(s, REQ_POLL, &dummy, &dummy)) {
        rc = save_task_context(s);
        if (rc == 0) {
          process_request(s, REQ_YIELD_TASK, nullptr, nullptr);
          switched = true;
          if (kernel_wants) { pm_exit = true; return rc; }  // another workload gets this SPU
        }
      }
      break;
    }
    case SYSCALL_WAIT_SIGNAL: {
      u32 dummy;
      if (process_request(s, REQ_POLL_SIGNAL, &dummy, &dummy) == 0) {
        rc = save_task_context(s);
        if (rc == 0) {
          // the decision to wait is taken atomically with the signal check: a signal that arrives meanwhile keeps the task running
          if (process_request(s, REQ_WAIT_SIGNAL, &dummy, &dummy) == 1) switched = true;
        }
      }
      break;
    }

    case SYSCALL_POLL: {
      u32 dummy;
      rc = poll_status() ? 2 : 0;
      rc |= process_request(s, REQ_POLL, &dummy, &dummy) ? 1 : 0;
      break;
    }
    case SYSCALL_RECV_WKL_FLAG: {
      u32 dummy;
      if (poll_status() || process_request(s, REQ_WAIT_WKL_FLAG, &dummy, &dummy) != 1) {
        rc = save_task_context(s);
        if (rc == 0) switched = true;
      }
      break;
    }
    default: rc = CELL_SPURS_TASK_ERROR_NOSYS; break;
  }
  (void)arg;
  if (!switched && ((num & 0x0F) == SYSCALL_YIELD || (num & 0x0F) == SYSCALL_POLL))
    precise_sleep(std::chrono::microseconds(30));  // a task polling in a loop must not burn a host core (on Windows a sleep lasts 2 ms)
  if (g_trace) std::fprintf(stderr, "[spurs spu %u] syscall %u rc 0x%x switched %d\n", spu_num, num & 0xF, static_cast<u32>(rc), switched);
  if (switched) {
    // clear the GUID of the task and pick the next one
    std::memset(s.ls() + s.ls_r32(kT_guidAddr), 0, 16);
    dispatch(s);
    return rc;
  }
  s.r[3] = Quad::from_words(static_cast<u32>(rc), 0, 0, 0);
  s.pc = s.r[0].w(0);
  return rc;
}

bool SpursKernel::Env::on_stop(Spu& s, u32 code) {
  const u32 at = s.pc - 4;
  if (at == kTasksetPmSyscall && code == 0x2A70) {
    const u32 num = s.r[3].w(0), arg = s.r[4].w(0);
    syscall(s, num, arg);
    return !pm_exit;
  }
  if (at == kSpursKernelSelectWorkload && code == 0x2290) {
    // cellSpursModulePollStatus: the current workload keeps the SPU (status 0)
    Quad q = Quad::zero();
    q.set_d(0, static_cast<u64>(wid) << 32);
    s.r[3] = q;
    s.pc = s.r[0].w(0);
    return true;
  }
  if (at == kSpursKernelExit && code == 0x2808) {
    pm_exit = true;
    return false;
  }
  if (std::getenv("PS3RT_SPU_LSWATCH")) s.dump_pc_ring();
  char b[160];
  std::snprintf(b, sizeof b, "SPURS SPU %u, %s: unexpected stop 0x%04x at 0x%05x", spu_num, task_desc.c_str(), code, at);
  k->fatal(b);
  pm_exit = true;
  return false;
}

bool SpursKernel::Env::on_out_intr_mbox(Spu& s, u32 value) {
  const u32 code = value >> 24;
  if (code >= 128) {
    char b[96];
    std::snprintf(b, sizeof b, "SPURS task wrote 0x%08x to SPU_WrOutIntrMbox (only send/throw event are implemented)", value);
    k->fatal(b);
    return true;
  }
  const bool send = code < 64;
  const u32 spup = code & 63;
  u32 data = 0;
  if (!s.pop_out_mbox(data)) { k->fatal("sys_spu_thread_send_event from a SPURS task: the outbound mailbox is empty"); return true; }
  u32 queue = 0;
  bool used;
  {
    std::lock_guard<std::mutex> lk(k->m_);
    used = k->port_used_[spup];
    queue = k->port_queue_[spup];
  }
  s32 res = LV2_ENOTCONN;
  if (used && k->host_.send_event) {
    for (;;) {
      res = k->host_.send_event(queue, SYS_SPU_THREAD_EVENT_USER_KEY, 0x5000 + spu_num, (static_cast<u64>(spup) << 32) | (value & 0xFFFFFF), data);
      if (res != LV2_EAGAIN || k->stop_.load()) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }
  if (std::getenv("PS3RT_SPU_TRACE")) std::fprintf(stderr, "[spurs spu %u] %s event port %u (queue 0x%x, %s) data 0x%x -> %d\n", spu_num, send ? "send" : "throw", spup, queue, used ? "attached" : "port NOT attached", data, static_cast<int>(res));
  if (send) s.push_in_mbox(static_cast<u32>(res), true);
  return true;
}

void SpursKernel::run_taskset(Spu& spu, Env& env, u32 spu_num, u32 wid) {
  env.taskset = wk_[wid].taskset;
  env.wid = wid;
  env.pm_exit = false;
  env.task_id = 0xFFFFFFFF;
  env.init_ls(spu);
  env.dispatch(spu);
  if (env.pm_exit) return;
  for (;;) {
    const auto t0 = std::chrono::steady_clock::now();
    const StopReason r = spu.run();
    if (profile_enabled()) profile_call("spu task slice", env.taskset, std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count(), env.task_id, spu_num);
    if (r == StopReason::Stop && env.pm_exit) return;
    if (r == StopReason::Terminated) return;
    char b[200];
    std::snprintf(b, sizeof b, "SPURS SPU %u, workload %u, %s: SPU stopped (%s) at 0x%05x%s%s", spu_num, wid, env.task_desc.c_str(),
                  r == StopReason::Fault ? "fault" : r == StopReason::Halt ? "halt" : "stop", spu.pc, r == StopReason::Fault ? ": " : "",
                  r == StopReason::Fault ? spu.fault_message().c_str() : "");
    fatal(b);
    return;
  }
}


// ---- job queues ----

void SpursJobQueue::push(SpursJob j) {
  std::lock_guard<std::mutex> lk(m);
  outstanding[j.port]++;
  total++;
  q.push_back(std::move(j));
}
bool SpursJobQueue::pending() {
  std::lock_guard<std::mutex> lk(m);
  return !q.empty();
}
bool SpursJobQueue::pop(SpursJob& j) {
  std::lock_guard<std::mutex> lk(m);
  if (q.empty()) return false;
  j = std::move(q.front());
  q.pop_front();
  return true;
}
void SpursJobQueue::done(const SpursJob& j) {
  std::lock_guard<std::mutex> lk(m);
  outstanding[j.port]--;
  total--;
  jobs_done++;
  cv.notify_all();
}
bool SpursJobQueue::idle() {
  std::lock_guard<std::mutex> lk(m);
  return total == 0;
}
void SpursJobQueue::wait_idle(u32 port, const std::function<bool()>& cancelled) {
  std::unique_lock<std::mutex> lk(m);
  for (;;) {
    const u32 n = port ? outstanding[port] : total;
    if (n == 0) return;
    if (cancelled && cancelled()) return;
    timed_wait(cv, lk, std::chrono::milliseconds(2));
  }
}

namespace {
// LS layout of a job run: the SPURS kernel area below 0x3000, the job binary at 0x3000, the job context and a copy of the descriptor after it.
enum : u32 { kJobBin = 0x3000, kJobCtxSize = 0x400 };
u32 be32_at(const u8* p) { return (static_cast<u32>(p[0]) << 24) | (static_cast<u32>(p[1]) << 16) | (static_cast<u32>(p[2]) << 8) | p[3]; }
u16 be16_at(const u8* p) { return static_cast<u16>((p[0] << 8) | p[1]); }
}  // namespace

bool SpursKernel::Env::run_job(Spu& s, const SpursJob& j) {
  const SpursHost& h = k->host_;
  std::vector<u8> tmp;
  const u8* d;
  u32 dsize;
  if (!j.copy.empty()) {
    d = j.copy.data();
    dsize = static_cast<u32>(j.copy.size());
  } else {
    if (!mapped(h, j.ea, j.size)) { k->fatal("SPURS job descriptor at an unmapped address"); return false; }
    tmp.assign(h.mem + j.ea, h.mem + j.ea + j.size);
    d = tmp.data();
    dsize = j.size;
  }
  if (dsize < 0x30) { k->fatal("SPURS job descriptor smaller than the 48 byte header"); return false; }
  const u32 ea_bin = be32_at(d + 4) & ~7u;
  const u32 size_bin = static_cast<u32>(be16_at(d + 8)) * 16;
  if (!size_bin || kJobBin + size_bin > 0x30000 || !mapped(h, ea_bin, size_bin)) {
    char b[160];
    std::snprintf(b, sizeof b, "SPURS job: binary at 0x%08x size 0x%x cannot be loaded (descriptor eaBinary word 0x%08x%08x)", ea_bin, size_bin, be32_at(d), be32_at(d + 4));
    k->fatal(b);
    return false;
  }
  task_id = 0xFFFFFFFF;
  init_ls(s);
  std::memcpy(s.ls() + kJobBin, h.mem + ea_bin, size_bin);
  const u32 memsz = std::max(size_bin, be32_at(h.mem + ea_bin + 0x3C));
  const u32 ctx = (kJobBin + memsz + 127) & ~127u;
  const u32 desc = ctx + kJobCtxSize;
  const u32 scratch = (desc + dsize + 0x7FF) & ~0x7FFu;
  const u32 scratch_size = dsize >= 0x1C ? be32_at(d + 0x18) : 0;
  if (scratch + scratch_size > 0x3C000) {
    char b[160];
    std::snprintf(b, sizeof b, "SPURS job: binary 0x%x + context + scratch 0x%x do not fit in the local store (scratch at 0x%x)", size_bin, scratch_size, scratch);
    k->fatal(b);
    return false;
  }
  std::memcpy(s.ls() + desc, d, dsize);
  // job context (CellSpursJobContext2 as far as the job runtime of the game uses it; see docs/SPU.md)
  s.ls_w32(ctx + 0x24, 8);  // DMA tag of the job
  s.ls_w32(ctx + 0x14, desc);  // LS address of the job descriptor (flags in the top 4 bits)
  s.ls_w32(ctx + 0x1C, scratch);  // LS address of the scratch buffer (its size is header word 0x18)
  for (auto& q : s.r) q = Quad::zero();
  s.r[0] = Quad::from_words(kSpursKernelExit, 0, 0, 0);
  s.r[1] = Quad::from_words(0x3FFF0, 0, 0, 0);
  s.r[3] = Quad::from_words(ctx, 0, 0, 0);
  s.r[4] = Quad::from_words(desc, 0, 0, 0);
  s.pc = kJobBin + 0x10;
  pm_exit = false;
  char nb[64];
  std::snprintf(nb, sizeof nb, "job bin 0x%x", ea_bin);
  task_desc = nb;
  if (g_trace) std::fprintf(stderr, "[spurs spu %u] run job: binary 0x%08x size 0x%x ctx 0x%x desc 0x%x (%u bytes)\n", spu_num, ea_bin, size_bin, ctx, desc, dsize);
  const char* w = std::getenv("PS3RT_SPU_LSWATCH");  // "lo-hi" (hex): trace quadword loads/stores of the job in that LS range
  if (w) {
    unsigned lo = 0, hi = 0;
    if (std::sscanf(w, "%x-%x", &lo, &hi) == 2) s.set_ls_watch(lo + 0 * ctx, hi);
  }
  const u64 i0 = s.instructions();
  const auto t0 = std::chrono::steady_clock::now();
  const StopReason r = s.run();
  const long long job_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
  g_job_ns += static_cast<u64>(job_ns);
  if (profile_enabled()) profile_call("spu job", ea_bin, job_ns, spu_num, s.instructions() - i0);
  g_job_insns += s.instructions() - i0;
  if (++g_jobs % 4000 == 0 && std::getenv("PS3RT_SPU_STATS")) print_job_stats();
  if (r == StopReason::Terminated) return false;
  if (r == StopReason::Stop && pm_exit) {
    if (g_trace) std::fprintf(stderr, "[spurs spu %u] job done, r3 = 0x%x\n", spu_num, s.r[3].w(0));
    return true;
  }
  if (std::getenv("PS3RT_SPU_LSWATCH")) s.dump_pc_ring();
  char b[200];
  std::snprintf(b, sizeof b, "SPURS SPU %u, %s: job stopped (%s) at 0x%05x%s%s", spu_num, task_desc.c_str(),
                r == StopReason::Fault ? "fault" : r == StopReason::Halt ? "halt" : "stop", s.pc, r == StopReason::Fault ? ": " : "",
                r == StopReason::Fault ? s.fault_message().c_str() : "");
  k->fatal(b);
  return false;
}

void SpursKernel::run_jobs(Spu& spu, Env& env, u32 spu_num, u32 wid) {
  auto jq = wk_[wid].jq;
  env.wid = wid;
  env.taskset = 0;
  env.pm_exit = false;
  SpursJob j;
  while (!stop_.load() && jq->pop(j)) {
    const bool ok = env.run_job(spu, j);
    jq->done(j);
    if (!ok) return;
    if (other_workload_wants(spu_num, wid)) return;  // between two jobs a higher priority workload may take the SPU
  }
}

namespace spurs_queue {
namespace {
u32 rd(const u8* p) { u32 v; std::memcpy(&v, p, 4); return be32(v); }
void wr(u8* p, u32 v) { v = be32(v); std::memcpy(p, &v, 4); }
u32 counter(u32 w) { return static_cast<s32>(w) < 0 ? ~w : w; }   // stored inverted while an operation on it is in progress
// Both counters run through [0, 2 * depth) and wrap to 0 (the SPU side does the same: n + 1 == 2 * depth stores 0); the entry slot is counter mod depth
// and the queue holds (push - pop) mod 2 * depth entries.
u32 held(u32 push_n, u32 pop_n, u32 depth) { return (push_n + 2 * depth - pop_n) % (2 * depth); }
u32 first_waiter(const u8* list) { return list[0] ? list[1] : 0xFFFFFFFFu; }
}  // namespace

s32 push(u8* line, u8* buffer, const u8* entry, u32* waiter) {
  *waiter = 0xFFFFFFFFu;
  const u32 dir = rd(line + 0x1C);
  if (dir != 2 && dir != 3) return CELL_SPURS_TASK_ERROR_PERM;   // PPU2SPU / ANY2ANY
  std::lock_guard<std::mutex> g(reservation_mutex());
  const u32 w0 = rd(line), w1 = rd(line + 4), size = rd(line + 8), depth = rd(line + 12);
  if (static_cast<s32>(w1) < 0) return CELL_SPURS_TASK_ERROR_BUSY;
  const u32 before = held(w1, counter(w0), depth);
  if (before >= depth) return CELL_SPURS_TASK_ERROR_AGAIN;   // an entry being popped still occupies its slot
  std::memcpy(buffer + static_cast<u64>(w1 % depth) * size, entry, size);
  std::atomic_thread_fence(std::memory_order_release);
  wr(line + 4, (w1 + 1) % (2 * depth));
  // A popper only waits while the queue is empty, and a woken popper pops without looking: wake exactly one when the queue goes from empty to non-empty.
  // With entries already present a wake is in flight, and the SPU side pop end passes it on to the next waiter while entries remain.
  *waiter = before == 0 ? first_waiter(line + 0x20) : 0xFFFFFFFFu;
  return 0;
}

s32 pop(u8* line, u8* buffer, u8* out, u32* waiter) {
  *waiter = 0xFFFFFFFFu;
  const u32 dir = rd(line + 0x1C);
  if (dir != 1 && dir != 3) return CELL_SPURS_TASK_ERROR_PERM;   // SPU2PPU / ANY2ANY
  std::lock_guard<std::mutex> g(reservation_mutex());
  const u32 w0 = rd(line), w1 = rd(line + 4), size = rd(line + 8), depth = rd(line + 12);
  if (static_cast<s32>(w0) < 0) return CELL_SPURS_TASK_ERROR_BUSY;
  const u32 before = held(counter(w1), w0, depth);
  if (before == 0) return CELL_SPURS_TASK_ERROR_AGAIN;   // an entry being pushed is not available yet
  std::atomic_thread_fence(std::memory_order_acquire);
  std::memcpy(out, buffer + static_cast<u64>(w0 % depth) * size, size);
  wr(line, (w0 + 1) % (2 * depth));
  *waiter = before >= depth ? first_waiter(line + 0x30) : 0xFFFFFFFFu;   // a waiting pusher only exists while the queue is full
  return 0;
}

u32 size(const u8* line) {
  std::lock_guard<std::mutex> g(reservation_mutex());
  return held(counter(rd(line + 4)), counter(rd(line)), rd(line + 12));
}

s32 clear(u8* line) {
  std::lock_guard<std::mutex> g(reservation_mutex());
  const u32 w0 = rd(line), w1 = rd(line + 4);
  if (static_cast<s32>(w0) < 0 || static_cast<s32>(w1) < 0) return CELL_SPURS_TASK_ERROR_BUSY;
  wr(line, w1);
  return 0;
}
}  // namespace spurs_queue

}  // namespace ps3rt::spu
