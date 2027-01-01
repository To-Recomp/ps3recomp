// SPURS on the SPU interpreter: a host implementation of the SPURS kernel and of the taskset policy module (what runs on the SPUs), plus the
// guest-memory operations of the PPU side library that tasks and the kernel share (taskset, tasks, signals). Library ps3rt_spu.
// The guest-visible layouts (CellSpurs first lines, CellSpursTaskset, LS contexts at 0x100 / 0x2700) follow the public reverse engineering of
// libspurs; the ABI was checked against the SPU task images of the target game (see docs/SPU.md).
#pragma once
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "ps3rt/spu.hpp"

namespace ps3rt::spu {

enum : u32 {
  CELL_SPURS_CORE_ERROR_AGAIN = 0x80410701, CELL_SPURS_CORE_ERROR_INVAL = 0x80410702, CELL_SPURS_CORE_ERROR_NOMEM = 0x80410704,
  CELL_SPURS_CORE_ERROR_SRCH = 0x80410705, CELL_SPURS_CORE_ERROR_PERM = 0x80410709, CELL_SPURS_CORE_ERROR_BUSY = 0x8041070A, CELL_SPURS_CORE_ERROR_STAT = 0x8041070F,
  CELL_SPURS_CORE_ERROR_ALIGN = 0x80410710, CELL_SPURS_CORE_ERROR_NULL_POINTER = 0x80410711,
  CELL_SPURS_POLICY_MODULE_ERROR_AGAIN = 0x80410801, CELL_SPURS_POLICY_MODULE_ERROR_INVAL = 0x80410802, CELL_SPURS_POLICY_MODULE_ERROR_SRCH = 0x80410805,
  CELL_SPURS_POLICY_MODULE_ERROR_BUSY = 0x8041080A, CELL_SPURS_POLICY_MODULE_ERROR_STAT = 0x8041080F, CELL_SPURS_POLICY_MODULE_ERROR_ALIGN = 0x80410810,
  CELL_SPURS_POLICY_MODULE_ERROR_NULL_POINTER = 0x80410811,
  CELL_SPURS_TASK_ERROR_AGAIN = 0x80410901, CELL_SPURS_TASK_ERROR_INVAL = 0x80410902, CELL_SPURS_TASK_ERROR_NOSYS = 0x80410903,
  CELL_SPURS_TASK_ERROR_SRCH = 0x80410905, CELL_SPURS_TASK_ERROR_NOEXEC = 0x80410907, CELL_SPURS_TASK_ERROR_PERM = 0x80410909,
  CELL_SPURS_TASK_ERROR_BUSY = 0x8041090A, CELL_SPURS_TASK_ERROR_FAULT = 0x8041090D, CELL_SPURS_TASK_ERROR_ALIGN = 0x80410910,
  CELL_SPURS_TASK_ERROR_STAT = 0x8041090F, CELL_SPURS_TASK_ERROR_NULL_POINTER = 0x80410911, CELL_SPURS_TASK_ERROR_FATAL = 0x80410914,
};

enum : u32 {
  kSpursMaxTask = 128, kTaskTop = 0x3000, kTaskBottom = 0x40000, kTasksetSize = 0x1900, kTaskset2Size = 0x2900,
  kTaskset2ExitCodes = 0x1980,  // CellSpursTaskset2::task_exit_code[128], 16 bytes each, the exit code in the first word
  kTasksetPmEntry = 0xA00, kTasksetPmSyscall = 0xA70, kSpursKernelSelectWorkload = 0x290, kSpursKernelExit = 0x808,
  kSpursMaxWorkload = 16, kSpursSize = 4096, kSpursSize2 = 8192, kSpursMaxSpu = 8,
};

// Offsets in CellSpursTaskset (all words big-endian)
namespace tsoff {
enum : u32 {
  running = 0x00, ready = 0x10, pending_ready = 0x20, enabled = 0x30, signalled = 0x40, waiting = 0x50, spurs = 0x60, args = 0x68,
  enable_clear_ls = 0x70, wkl_flag_wait_task = 0x72, last_scheduled_task = 0x73, wid = 0x74, x78 = 0x78, task_info = 0x80, task_info_size = 0x30,
  size = 0x1890,
  // TaskInfo: +0x00 args[16], +0x10 elf (u64), +0x18 context storage | alloc blocks (u64), +0x20 ls pattern[16]
};
}  // namespace tsoff

// Offsets in CellSpurs used here
namespace spoff {
enum : u32 {
  wklReadyCount1 = 0x00, wklCurrentContention = 0x20, wklMaxContention = 0x50, wklSignal1 = 0x70, flags1 = 0x74, nSpus = 0x76,
  wklState1 = 0x80, wklStatus1 = 0x90, wklEvent1 = 0xA0, wklEnabled = 0xB0, wklMskB = 0xB4,
};
}  // namespace spoff
enum : u8 { SPURS_WKL_STATE_NON_EXISTENT = 0, SPURS_WKL_STATE_PREPARING = 1, SPURS_WKL_STATE_RUNNABLE = 2, SPURS_WKL_STATE_SHUTTING_DOWN = 3, SPURS_WKL_STATE_REMOVABLE = 4 };
enum : u8 { SF1_32_WORKLOADS = 0x40, SF1_EXIT_IF_NO_WORK = 0x80 };

struct SpursHost {
  u8* mem = nullptr;                                 // guest memory (guest ea -> mem + ea)
  u64 mem_size = 0x100000000ull;
  std::function<bool(u32 ea, u32 size)> is_mapped;   // optional
  std::function<s32(u32 queue, u64 source, u64 d1, u64 d2, u64 d3)> send_event;  // SPU thread events (spu_printf, event flags)
  std::function<void(const std::string&)> log;       // optional
  std::function<void(const std::string&)> fatal;     // default: print and abort
};

// Guest memory helpers shared by the PPU side and the kernel. Words are big-endian in guest memory; the bit of task t in a 128 bit set is
// word t / 32, mask 0x80000000 >> (t % 32). All taskset updates by host code serialise on one mutex and use atomic word accesses (SPU task
// library code updates the same words with getllar/putllc).
struct TasksetOps {
  explicit TasksetOps(const SpursHost& h) : host(h) {}
  const SpursHost& host;
  // cellSpursCreateTaskset* body: initialises the taskset memory (does not register the workload).
  s32 init_taskset(u32 spurs_ea, u32 taskset_ea, u64 args, u32 size, s32 enable_clear_ls);
  // _spurs::create_task: allocates a task id (enabled bit) and fills its TaskInfo.
  s32 create_task(u32 taskset_ea, u32* task_id, u32 elf, u32 context, u32 size, const u32* ls_pattern /*4 words or null*/, const u32* argument /*4 words or null*/,
                  u32 sdk_version = 0x330000);
  // _spurs::task_start: pending_ready bit.
  s32 task_start(u32 taskset_ea, u32 task_id);
  // _cellSpursSendSignal: true in *wake when the signal can make a waiting task runnable.
  s32 send_signal(u32 taskset_ea, u32 task_id, bool* wake);
  u32 rd32(u32 ea) const;
  void wr32(u32 ea, u32 v) const;
};

// A job queue (cellSpursJq): a FIFO of job descriptors executed one after the other by the SPUs that run its workload. A descriptor is the
// CellSpursJobHeader (48 bytes) followed by the job's user data; the job binary is DMAed from header.eaBinary and run on the interpreter.
struct SpursJob {
  std::vector<u8> copy;  // descriptor bytes (CopyPush), or empty when the descriptor stays in guest memory
  u32 ea = 0, size = 0;  // guest descriptor (Push)
  u32 port = 0;
};

class SpursJobQueue {
 public:
  void push(SpursJob j);
  bool pending();
  bool pop(SpursJob& j);   // false when empty
  void done(const SpursJob& j);
  // Blocks until every job pushed through `port` (0 = all ports) has completed.
  void wait_idle(u32 port, const std::function<bool()>& cancelled = {});
  bool idle();
  std::mutex m;
  std::condition_variable cv;
  std::deque<SpursJob> q;
  std::map<u32, u32> outstanding;  // per port: pushed and not yet completed
  u32 total = 0;
  u32 jobs_done = 0;
};

struct SpursWorkload {
  std::shared_ptr<SpursJobQueue> jq;  // set for job queue workloads (taskset = 0)
  u32 taskset = 0;
  u8 priority[8] = {};
  u32 min_contention = 1, max_contention = 8;
  std::string name;
  std::atomic<u32> contention{0};
  bool shutdown_requested = false;
  bool in_use = false;
};

class SpursKernel {
 public:
  SpursKernel(SpursHost host, u32 spurs_ea, u32 n_spus, bool second_version, u32 sdk_version);
  ~SpursKernel();
  SpursKernel(const SpursKernel&) = delete;
  SpursKernel& operator=(const SpursKernel&) = delete;

  u32 spurs_ea() const { return spurs_ea_; }
  u32 spu_count() const { return n_spus_; }
  const SpursHost& host() const { return host_; }
  TasksetOps& ops() { return ops_; }

  // Registers a taskset as a workload (CellSpurs bookkeeping included). Returns the workload id in *wid.
  s32 add_jobqueue_workload(std::shared_ptr<SpursJobQueue> jq, const u8 priority[8], u32 min_contention, u32 max_contention, const std::string& name, u32* wid);
  s32 add_taskset_workload(u32 taskset_ea, const u8 priority[8], u32 min_contention, u32 max_contention, const std::string& name, u32* wid);
  // Requests shutdown (state SHUTTING_DOWN); the workload is removed once all its tasks have exited.
  s32 shutdown_workload(u32 wid);
  // Blocks until the workload has shut down. STAT when no shutdown was requested.
  s32 wait_workload_shutdown(u32 wid, const std::function<bool()>& cancelled = {});
  // cellSpursJoinTask2 / TryJoinTask2: waits (block) or checks for the exit of task `id` of a taskset and returns its exit code (stored by the
  // task's exit at +0x1980 + 16 * id of a CellSpursTaskset2). SRCH when the task does not exist; AGAIN when it has not exited and block is false;
  // STAT when `cancelled` ends the wait.
  s32 wait_task_exit(u32 taskset_ea, u32 id, bool block, u32* exit_code, const std::function<bool()>& cancelled = {});
  // Number of tasks of the taskset that exist (created and not exited).
  u32 task_count(u32 taskset_ea);
  bool has_workloads();
  // New work is available (a task was started or signalled).
  void wake();
  // SPU thread events: port -> event queue of the PPU kernel
  s32 attach_event_queue(u32 queue, u8* port, bool dynamic);
  s32 detach_event_queue(u8 port);
  // Stops the SPU threads (cellSpursFinalize). Fails with BUSY while workloads exist.
  s32 finalize();
  // Priorities: sets the priority table of a workload.
  s32 set_priorities(u32 wid, const u8 priority[8]);
  u32 workload_taskset(u32 wid);

 private:
  struct Env;
  friend struct Env;
  struct Pm;
  void spu_main(u32 spu_num);
  void stop_threads();
  SpursWorkload* pick(u32 spu_num, u32 avoid);
  bool other_workload_wants(u32 spu_num, u32 wid);
  bool has_work(u32 taskset_ea);
  bool has_work(const SpursWorkload& w);
  s32 add_workload(u32 taskset_ea, std::shared_ptr<SpursJobQueue> jq, const u8 priority[8], u32 min_c, u32 max_c, const std::string& name, u32* wid);
  void run_jobs(Spu& spu, Env& env, u32 spu_num, u32 wid);
  void run_taskset(Spu& spu, Env& env, u32 spu_num, u32 wid);
  void fatal(const std::string& m);
  u32 state_ea(u32 wid) const { return spurs_ea_ + spoff::wklState1 + wid; }

  SpursHost host_;
  TasksetOps ops_;
  u32 spurs_ea_, n_spus_;
  bool second_;
  u32 sdk_;
  std::mutex m_;
  std::condition_variable cv_;
  std::atomic<bool> stop_{false};
  std::vector<std::thread> threads_;
  SpursWorkload wk_[kSpursMaxWorkload];
  u32 port_queue_[64] = {};
  bool port_used_[64] = {};
  std::atomic<u64> wake_gen_{0};
  Spu* live_[kSpursMaxSpu] = {};  // the Spu of each kernel thread while it exists (guarded by m_), for stopping running tasks
};

// CellSpursQueue (128 byte line, big endian; layout in runtime/src/libs_spurs.cpp): the PPU side operations, non blocking, atomic with respect to the SPU
// side getllar/putllc protocol (they run under the reservation mutex). `buffer` is the host address of the entry ring (the line's u64 at +0x10).
// *waiter receives the id of the first waiting task of the opposite side (to be signalled in the queue's taskset) or 0xFFFFFFFF.
namespace spurs_queue {
s32 push(u8* line, u8* buffer, const u8* entry, u32* waiter);  // 0, CELL_SPURS_TASK_ERROR_AGAIN (full), _BUSY (a push is in progress), _PERM (direction)
s32 pop(u8* line, u8* buffer, u8* out, u32* waiter);           // 0, _AGAIN (empty), _BUSY (a pop is in progress), _PERM
u32 size(const u8* line);                                      // entries pushed and not yet popped (an entry being popped still counts)
s32 clear(u8* line);                                           // 0 or _BUSY
}  // namespace spurs_queue

// Layout helpers for tests and the library glue.
inline u32 task_context_save_size(const u32 ls_pattern[4]) {
  u32 blocks = 0;
  for (int i = 0; i < 4; i++) for (u32 v = ls_pattern[i]; v; v &= v - 1) blocks++;
  return 0x400 + blocks * 0x800;
}

}  // namespace ps3rt::spu
