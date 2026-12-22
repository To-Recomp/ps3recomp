// SPURS kernel / taskset policy module on the interpreter: tasks (start, exit, wait for signal with context save, yield), shutdown and join,
// taskset operations and their error codes, SPU thread events. The tasks are hand assembled SPU programs that talk to the policy module the way the
// SDK task library does (syscall address kept in the LS context at 0x27C4, saved callee registers r80..r127).
#include <atomic>
#include <chrono>
#include <thread>

#include "ps3rt/spurs.hpp"
#include "spu_asm.hpp"

using namespace st;
namespace s = sa;

namespace {

struct P {
  std::vector<u32> w;
  void e(u32 x) { w.push_back(x); }
  u32 here() const { return static_cast<u32>(w.size()) * 4; }
  void li(u32 reg, u32 v) { e(s::ilhu(reg, static_cast<s32>(v >> 16))); e(s::iohl(reg, static_cast<s32>(v & 0xFFFF))); }
  void ch(u32 channel, u32 v) { li(30, v); e(s::wrch(channel, 30)); }
  // DMA between LS `lsa` and the ea in register `ea_reg` (word 0)
  void dma(u32 lsa, u32 ea_reg, u32 size, u32 cmd) {
    ch(MFC_LSA, lsa); ch(MFC_EAH, 0); e(s::wrch(MFC_EAL, ea_reg)); ch(MFC_Size, size); ch(MFC_TagID, 0); ch(MFC_Cmd, cmd);
    ch(MFC_WrTagMask, 1); ch(MFC_WrTagUpdate, 2); e(s::rdch(31, MFC_RdTagStat));
  }
  // task syscall through the address the policy module keeps in its LS context (0x27C4): result in r3
  void syscall(u32 num) {
    e(s::lqa(7, 0x27C0));
    e(s::rotqbyi(7, 7, 4));
    e(s::il(3, static_cast<s32>(num)));
    e(s::bisl(0, 7));
  }
  void set_sp() { e(s::ila(1, 0x3FFF0)); }
};

constexpr u32 kSpurs = 0x10000, kTaskset = 0x20000, kCtxBase = 0x80000;
constexpr u32 kEntry = 0x3010;  // the first 16 bytes of a task image are its GUID

struct Env {
  std::vector<u8> ram = std::vector<u8>(1 << 22, 0);
  std::vector<std::string> fatals;
  std::mutex m;
  struct Ev { u32 q; u64 src, d1, d2, d3; };
  std::vector<Ev> events;
  SpursHost host;
  std::unique_ptr<SpursKernel> k;
  Env(u32 spus) {
    host.mem = ram.data();
    host.mem_size = ram.size();
    host.fatal = [this](const std::string& s) { std::lock_guard<std::mutex> lk(m); fatals.push_back(s); };
    host.send_event = [this](u32 q, u64 src, u64 d1, u64 d2, u64 d3) -> s32 { std::lock_guard<std::mutex> lk(m); events.push_back({q, src, d1, d2, d3}); return 0; };
    k.reset(new SpursKernel(host, kSpurs, spus, false, 0x330000));
  }
  ~Env() { k.reset(); }
  u32 get32(u32 ea) { u32 v; std::memcpy(&v, ram.data() + ea, 4); return be32(v); }
  void put32(u32 ea, u32 v) { v = be32(v); std::memcpy(ram.data() + ea, &v, 4); }
  // places a task image (16 byte guid + code, at LS 0x3000) in guest memory
  u32 image(const P& p, u32 at, std::vector<Seg> extra = {}) {
    std::vector<u32> words = {0x11112222, 0x33334444, 0x55556666, 0x77778888};
    words.insert(words.end(), p.w.begin(), p.w.end());
    std::vector<Seg> segs = {{1, 0x3000, static_cast<u32>(words.size() * 4), words_to_bytes(words)}};
    for (auto& x : extra) segs.push_back(x);
    const std::vector<u8> elf = make_elf(kEntry, segs);
    std::memcpy(ram.data() + at, elf.data(), elf.size());
    return at;
  }
  bool wait_for(const std::function<bool()>& pred, int ms = 5000) {
    for (int i = 0; i < ms; i++) {
      if (pred()) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return pred();
  }
  bool bit(u32 set_off, u32 t) { return (get32(kTaskset + set_off + 4 * (t >> 5)) & (0x80000000u >> (t & 31))) != 0; }
  u32 workload(u8 prio = 1) {
    CHECK_EQ(k->ops().init_taskset(kSpurs, kTaskset, 0xABCDEF, 6400, 0), 0);
    u8 pr[8];
    for (auto& x : pr) x = prio;
    u32 wid = 99;
    CHECK_EQ(k->add_taskset_workload(kTaskset, pr, 1, 8, "test", &wid), 0);
    return wid;
  }
};

// result = taskset args (low word) + 1 written to the ea given as task argument word 0, then exit
P exit_task() {
  P p;
  p.set_sp();
  p.e(s::rotqbyi(5, 4, 12));
  p.e(s::ai(5, 5, 1));
  p.e(s::stqa(5, 0x4000));
  p.dma(0x4000, 3, 16, MFC_PUT);
  p.syscall(0);
  return p;
}

void test_start_exit_join() {
  Env env(2);
  const u32 wid = env.workload();
  CHECK_EQ(wid, 0u);
  CHECK_EQ(env.get32(kTaskset + tsoff::wid), 0u);
  CHECK_EQ(env.ram[kSpurs + spoff::wklState1], SPURS_WKL_STATE_RUNNABLE);
  CHECK_EQ(env.get32(kSpurs + spoff::wklEnabled), 0x80000000u);
  const u32 elf = env.image(exit_task(), 0x40000);
  const u32 arg[4] = {0x60000, 0, 0, 0};
  u32 id = 99;
  CHECK_EQ(env.k->ops().create_task(kTaskset, &id, elf, 0, 0, nullptr, arg), 0);
  CHECK_EQ(id, 0u);
  CHECK(env.bit(tsoff::enabled, 0));
  CHECK(!env.bit(tsoff::pending_ready, 1));
  CHECK_EQ(env.k->ops().task_start(kTaskset, id), 0);
  env.k->wake();
  CHECK(env.wait_for([&] { return env.get32(0x60000) != 0; }));
  CHECK_EQ(env.get32(0x60000), 0xABCDF0u);       // args + 1: r4 = {spurs ea, taskset args} reached the task
  CHECK(env.wait_for([&] { return !env.bit(tsoff::enabled, 0); }));
  CHECK(!env.bit(tsoff::running, 0));
  CHECK_EQ(env.get32(env.ram.size() > 0 ? kTaskset + tsoff::enabled : 0), 0u);
  // join needs a shutdown request first
  CHECK_EQ(static_cast<u32>(env.k->wait_workload_shutdown(wid)), static_cast<u32>(CELL_SPURS_POLICY_MODULE_ERROR_STAT));
  CHECK_EQ(env.k->shutdown_workload(wid), 0);
  CHECK_EQ(env.ram[kSpurs + spoff::wklState1], SPURS_WKL_STATE_SHUTTING_DOWN);
  CHECK_EQ(static_cast<u32>(env.k->shutdown_workload(wid)), static_cast<u32>(CELL_SPURS_POLICY_MODULE_ERROR_STAT));
  CHECK_EQ(env.k->wait_workload_shutdown(wid), 0);
  CHECK_EQ(env.ram[kSpurs + spoff::wklState1], SPURS_WKL_STATE_NON_EXISTENT);
  CHECK_EQ(env.get32(kSpurs + spoff::wklEnabled), 0u);
  CHECK_EQ(env.k->finalize(), 0);
  CHECK(env.fatals.empty());
  for (auto& f : env.fatals) std::fprintf(stderr, "fatal: %s\n", f.c_str());
}

// The task blocks in WAIT_SIGNAL: its context (registers r80.. and the LS blocks of its pattern) goes to the context save area; after the PPU
// signals it, it continues with the same registers and memory and exits.
void test_wait_signal_context() {
  Env env(1);
  const u32 wid = env.workload();
  (void)wid;
  P p;
  p.set_sp();
  p.e(s::ori(80, 3, 0));          // r80 = argument (ea of the result), callee saved across the syscall
  p.e(s::rotqbyi(80, 80, 0));
  p.li(10, 0x1234ABCD);
  p.e(s::stqa(10, 0x4000));       // data in block 8 (0x4000 >> 11), covered by the LS pattern
  p.li(11, 1);
  p.e(s::stqa(11, 0x4010));       // marker: "reached the wait"
  p.dma(0x4010, 80, 16, MFC_PUT);
  // the task library refuses to block unless TaskInfo.context_save_storage (u64 at LS 0x2798, low word = storage | allocated blocks) is set
  p.e(s::lqa(13, 0x2790));
  p.e(s::rotqbyi(13, 13, 12));
  p.e(s::stqa(13, 0x4030));
  p.e(s::ai(82, 80, 0x30));
  p.dma(0x4030, 82, 16, MFC_PUT);
  p.syscall(2);                   // wait for a signal
  p.e(s::ori(12, 3, 0));          // r3 = syscall result, r12 keeps it
  p.e(s::lqa(10, 0x4000));        // restored from the context save area
  p.e(s::a(10, 10, 12));          // + result (0)
  p.e(s::stqa(10, 0x4020));
  p.ch(MFC_LSA, 0x4020); p.ch(MFC_EAH, 0); p.e(s::ai(81, 80, 0x10)); p.e(s::wrch(MFC_EAL, 81)); p.ch(MFC_Size, 16); p.ch(MFC_TagID, 0); p.ch(MFC_Cmd, MFC_PUT);
  p.ch(MFC_WrTagMask, 1); p.ch(MFC_WrTagUpdate, 2); p.e(s::rdch(31, MFC_RdTagStat));
  p.syscall(0);
  const u32 elf = env.image(p, 0x40000, {{1, 0x4000, 0x100, std::vector<u8>(16, 0), 6}});
  const u32 pattern[4] = {0x00800000, 0, 0, 0x00000001};   // blocks 8 and 127
  const u32 size = task_context_save_size(pattern);
  CHECK_EQ(size, 0x400u + 2 * 0x800);
  const u32 arg[4] = {0x60000, 0, 0, 0};
  u32 id = 99;
  CHECK_EQ(env.k->ops().create_task(kTaskset, &id, elf, kCtxBase, size, pattern, arg), 0);
  CHECK_EQ(env.k->ops().task_start(kTaskset, id), 0);
  env.k->wake();
  CHECK(env.wait_for([&] { return env.get32(0x60000) == 1; }));
  CHECK(env.wait_for([&] { return env.bit(tsoff::waiting, id); }));
  CHECK(!env.bit(tsoff::running, id));
  CHECK_EQ(env.get32(0x60030), kCtxBase | 2u);   // TaskInfo.context_save_storage | allocated blocks as the task sees it
  // the context storage holds the LS block with the data and the saved registers
  CHECK_EQ(env.get32(kCtxBase + 0x400), 0x1234ABCDu);   // blocks are stored in pattern order: block 8 first, the stack block 127 second
  bool wake = false;
  CHECK_EQ(env.k->ops().send_signal(kTaskset, id, &wake), 0);
  CHECK(wake);                       // the task was waiting
  env.k->wake();
  CHECK(env.wait_for([&] { return env.get32(0x60010) != 0; }));
  CHECK_EQ(env.get32(0x60010), 0x1234ABCDu);
  CHECK(env.wait_for([&] { return !env.bit(tsoff::enabled, id); }));
  CHECK(env.fatals.empty());
  for (auto& f : env.fatals) std::fprintf(stderr, "fatal: %s\n", f.c_str());
  // a signal to a task that is not waiting only sets the bit
  CHECK_EQ(static_cast<u32>(env.k->ops().send_signal(kTaskset, id, &wake)), static_cast<u32>(CELL_SPURS_TASK_ERROR_SRCH));  // not enabled any more
}

// Two tasks on one SPU: X yields in a loop until Y (created later) has run; the yield switches because Y is ready.
void test_yield() {
  Env env(1);
  env.workload();
  // X: marker, then loop { yield; read flag } -> write "X saw it"
  P x;
  x.set_sp();
  x.e(s::ori(80, 3, 0));
  x.li(11, 1);
  x.e(s::stqa(11, 0x4000));
  x.dma(0x4000, 80, 16, MFC_PUT);                 // "X started" at the result area
  x.li(81, 0x60010);                              // flag set by Y
  const u32 loop = x.here();
  x.syscall(1);                                   // yield
  x.dma(0x4010, 81, 16, MFC_GET);
  x.e(s::lqa(12, 0x4010));
  x.e(s::brz(12, -static_cast<s32>((x.here() - loop) / 4)));      // not set: loop (the offset is relative to the brz itself)
  x.li(13, 0x77);
  x.e(s::stqa(13, 0x4020));
  x.li(82, 0x60020);
  x.dma(0x4020, 82, 16, MFC_PUT);
  x.syscall(0);
  P y;
  y.set_sp();
  y.li(11, 1);
  y.e(s::stqa(11, 0x4000));
  y.li(80, 0x60010);
  y.dma(0x4000, 80, 16, MFC_PUT);
  y.syscall(0);
  const u32 pattern[4] = {0x00800000, 0, 0, 0x00000001};
  const u32 size = task_context_save_size(pattern);
  const u32 ex = env.image(x, 0x40000, {{1, 0x4000, 0x100, std::vector<u8>(16, 0), 6}});
  const u32 ey = env.image(y, 0x44000, {{1, 0x4000, 0x100, std::vector<u8>(16, 0), 6}});
  const u32 ax[4] = {0x60000, 0, 0, 0};
  const u32 ay[4] = {0, 0, 0, 0};
  u32 idx = 99, idy = 99;
  CHECK_EQ(env.k->ops().create_task(kTaskset, &idx, ex, kCtxBase, size, pattern, ax), 0);
  CHECK_EQ(env.k->ops().task_start(kTaskset, idx), 0);
  env.k->wake();
  CHECK(env.wait_for([&] { return env.get32(0x60000) == 1; }));
  std::this_thread::sleep_for(std::chrono::milliseconds(20));   // X keeps polling: no other task is ready, the yield does not switch
  CHECK(env.bit(tsoff::running, idx));
  CHECK_EQ(env.k->ops().create_task(kTaskset, &idy, ey, 0, 0, nullptr, ay), 0);
  CHECK_EQ(env.k->ops().task_start(kTaskset, idy), 0);
  env.k->wake();
  CHECK(env.wait_for([&] { return env.get32(0x60020) == 0x77; }));
  CHECK_EQ(env.get32(0x60010), 1u);
  CHECK(env.wait_for([&] { return !env.bit(tsoff::enabled, idx) && !env.bit(tsoff::enabled, idy); }));
  for (auto& f : env.fatals) std::fprintf(stderr, "fatal: %s\n", f.c_str());
  CHECK(env.fatals.empty());
}

void test_two_spus_two_tasksets_priorities() {
  Env env(2);
  const u32 w0 = env.workload();
  // second taskset in the same SPURS
  const u32 ts2 = 0x30000;
  CHECK_EQ(env.k->ops().init_taskset(kSpurs, ts2, 5, 6400, 0), 0);
  u8 pr[8];
  for (auto& x : pr) x = 3;
  u32 w1 = 99;
  CHECK_EQ(env.k->add_taskset_workload(ts2, pr, 1, 1, "second", &w1), 0);
  CHECK_EQ(w0, 0u);
  CHECK_EQ(w1, 1u);
  CHECK_EQ(env.get32(kSpurs + spoff::wklEnabled), 0xC0000000u);
  CHECK_EQ(env.k->workload_taskset(1), ts2);
  const u32 elf = env.image(exit_task(), 0x40000);
  const u32 a0[4] = {0x60000, 0, 0, 0}, a1[4] = {0x60010, 0, 0, 0};
  u32 i0, i1;
  CHECK_EQ(env.k->ops().create_task(kTaskset, &i0, elf, 0, 0, nullptr, a0), 0);
  CHECK_EQ(env.k->ops().create_task(ts2, &i1, elf, 0, 0, nullptr, a1), 0);
  env.k->ops().task_start(kTaskset, i0);
  env.k->ops().task_start(ts2, i1);
  env.k->wake();
  CHECK(env.wait_for([&] { return env.get32(0x60000) != 0 && env.get32(0x60010) != 0; }));
  CHECK_EQ(env.get32(0x60000), 0xABCDF0u);
  CHECK_EQ(env.get32(0x60010), 6u);
  u8 newp[8] = {1, 1, 1, 1, 1, 1, 1, 16};
  CHECK_EQ(static_cast<u32>(env.k->set_priorities(0, newp)), static_cast<u32>(CELL_SPURS_CORE_ERROR_INVAL));
  CHECK_EQ(static_cast<u32>(env.k->set_priorities(9, newp)), static_cast<u32>(CELL_SPURS_CORE_ERROR_SRCH));
  newp[7] = 15;
  CHECK_EQ(env.k->set_priorities(0, newp), 0);
  CHECK(env.fatals.empty());
}

void test_errors() {
  Env env(1);
  TasksetOps& o = env.k->ops();
  CHECK_EQ(static_cast<u32>(o.init_taskset(0, kTaskset, 0, 6400, 0)), static_cast<u32>(CELL_SPURS_TASK_ERROR_NULL_POINTER));
  CHECK_EQ(static_cast<u32>(o.init_taskset(kSpurs + 8, kTaskset, 0, 6400, 0)), static_cast<u32>(CELL_SPURS_TASK_ERROR_ALIGN));
  CHECK_EQ(static_cast<u32>(o.init_taskset(kSpurs, kTaskset + 64, 0, 6400, 0)), static_cast<u32>(CELL_SPURS_TASK_ERROR_ALIGN));
  CHECK_EQ(static_cast<u32>(o.init_taskset(kSpurs, kTaskset, 0, 100, 0)), static_cast<u32>(CELL_SPURS_TASK_ERROR_INVAL));
  env.workload();
  u32 id;
  const u32 pat_bad[4] = {0x04000000, 0, 0, 0};   // block 5: SPURS management area
  const u32 pat_many[4] = {0x00FF0000, 0, 0, 0};  // 8 blocks
  CHECK_EQ(static_cast<u32>(o.create_task(0, &id, 0x40000, 0, 0, nullptr, nullptr)), static_cast<u32>(CELL_SPURS_TASK_ERROR_NULL_POINTER));
  CHECK_EQ(static_cast<u32>(o.create_task(kTaskset, &id, 0, 0, 0, nullptr, nullptr)), static_cast<u32>(CELL_SPURS_TASK_ERROR_NULL_POINTER));
  CHECK_EQ(static_cast<u32>(o.create_task(kTaskset, &id, 0x40008, 0, 0, nullptr, nullptr)), static_cast<u32>(CELL_SPURS_TASK_ERROR_ALIGN));
  CHECK_EQ(static_cast<u32>(o.create_task(kTaskset, &id, 0x40000, 0x80040, 0x1000, nullptr, nullptr)), static_cast<u32>(CELL_SPURS_TASK_ERROR_ALIGN));   // context needs 128 byte alignment
  CHECK_EQ(static_cast<u32>(o.create_task(kTaskset, &id, 0x40000, 0x80000, 0x200, nullptr, nullptr)), static_cast<u32>(CELL_SPURS_TASK_ERROR_INVAL));    // context smaller than 1 KiB
  CHECK_EQ(static_cast<u32>(o.create_task(kTaskset, &id, 0x40000, 0x80000, 0x1400, pat_bad, nullptr)), static_cast<u32>(CELL_SPURS_TASK_ERROR_INVAL));
  CHECK_EQ(static_cast<u32>(o.create_task(kTaskset, &id, 0x40000, 0x80000, 0x1400, pat_many, nullptr)), static_cast<u32>(CELL_SPURS_TASK_ERROR_INVAL));
  // no context: a pattern is irrelevant
  CHECK_EQ(o.create_task(kTaskset, &id, 0x40000, 0, 0, nullptr, nullptr), 0);
  CHECK_EQ(id, 0u);
  for (u32 i = 1; i < 128; i++) CHECK_EQ(o.create_task(kTaskset, &id, 0x40000, 0, 0, nullptr, nullptr), 0);
  CHECK_EQ(static_cast<u32>(o.create_task(kTaskset, &id, 0x40000, 0, 0, nullptr, nullptr)), static_cast<u32>(CELL_SPURS_TASK_ERROR_AGAIN));
  CHECK_EQ(env.get32(kTaskset + tsoff::enabled + 12), 0xFFFFFFFFu);
  CHECK_EQ(static_cast<u32>(o.task_start(kTaskset, 128)), static_cast<u32>(CELL_SPURS_TASK_ERROR_INVAL));
  bool wake;
  CHECK_EQ(static_cast<u32>(o.send_signal(0, 1, &wake)), static_cast<u32>(CELL_SPURS_TASK_ERROR_NULL_POINTER));
  CHECK_EQ(static_cast<u32>(o.send_signal(kTaskset + 64, 1, &wake)), static_cast<u32>(CELL_SPURS_TASK_ERROR_ALIGN));
  CHECK_EQ(static_cast<u32>(o.send_signal(kTaskset, 128, &wake)), static_cast<u32>(CELL_SPURS_TASK_ERROR_INVAL));
  CHECK_EQ(o.send_signal(kTaskset, 5, &wake), 0);            // enabled but not waiting: sets the bit only
  CHECK(!wake);
  CHECK(env.bit(tsoff::signalled, 5));
  u8 pr[8] = {1, 1, 1, 1, 1, 1, 1, 1};
  u32 wid;
  CHECK_EQ(static_cast<u32>(env.k->add_taskset_workload(kTaskset, pr, 0, 8, "x", &wid)), static_cast<u32>(CELL_SPURS_POLICY_MODULE_ERROR_INVAL));
  pr[3] = 16;
  CHECK_EQ(static_cast<u32>(env.k->add_taskset_workload(kTaskset, pr, 1, 8, "x", &wid)), static_cast<u32>(CELL_SPURS_POLICY_MODULE_ERROR_INVAL));
  CHECK_EQ(static_cast<u32>(env.k->shutdown_workload(5)), static_cast<u32>(CELL_SPURS_POLICY_MODULE_ERROR_SRCH));
  CHECK_EQ(static_cast<u32>(env.k->wait_workload_shutdown(16)), static_cast<u32>(CELL_SPURS_POLICY_MODULE_ERROR_INVAL));
  CHECK_EQ(static_cast<u32>(env.k->finalize()), static_cast<u32>(CELL_SPURS_CORE_ERROR_BUSY));   // a workload still exists
  // event queue ports: static ports below 16, dynamic from 16
  u8 port = 0;
  CHECK_EQ(env.k->attach_event_queue(0x8D000001, &port, true), 0);
  CHECK_EQ(port, 16);
  CHECK_EQ(env.k->attach_event_queue(0x8D000002, &port, false), 0);
  CHECK_EQ(port, 0);
  CHECK_EQ(env.k->detach_event_queue(16), 0);
  CHECK_EQ(static_cast<u32>(env.k->detach_event_queue(16)), static_cast<u32>(CELL_SPURS_CORE_ERROR_SRCH));
  CHECK_EQ(env.k->attach_event_queue(0x8D000003, &port, true), 0);
  CHECK_EQ(port, 16);
}

// A task sends an event through the outbound interrupt mailbox (what spu_printf and the event flags do) to the queue attached to a port.
void test_task_send_event() {
  Env env(1);
  env.workload();
  u8 port = 0;
  CHECK_EQ(env.k->attach_event_queue(0x8D000007, &port, true), 0);
  P p;
  p.set_sp();
  p.e(s::ori(80, 3, 0));
  p.li(20, 0x99);
  p.e(s::wrch(SPU_WrOutMbox, 20));
  p.li(21, (static_cast<u32>(port) << 24) | 0x123456);
  p.e(s::wrch(SPU_WrOutIntrMbox, 21));
  p.e(s::rdch(22, SPU_RdInMbox));
  p.e(s::stqa(22, 0x4000));
  p.dma(0x4000, 80, 16, MFC_PUT);
  p.syscall(0);
  const u32 elf = env.image(p, 0x40000);
  const u32 arg[4] = {0x60000, 0, 0, 0};
  u32 id;
  CHECK_EQ(env.k->ops().create_task(kTaskset, &id, elf, 0, 0, nullptr, arg), 0);
  env.k->ops().task_start(kTaskset, id);
  env.k->wake();
  CHECK(env.wait_for([&] { return !env.bit(tsoff::enabled, id) && env.get32(kTaskset + tsoff::enabled) == 0; }));
  std::lock_guard<std::mutex> lk(env.m);
  CHECK_EQ(env.events.size(), 1u);
  if (!env.events.empty()) {
    CHECK_EQ(env.events[0].q, 0x8D000007u);
    CHECK_EQ(env.events[0].src, static_cast<u64>(SYS_SPU_THREAD_EVENT_USER_KEY));
    CHECK_EQ(env.events[0].d2, (static_cast<u64>(port) << 32) | 0x123456);
    CHECK_EQ(env.events[0].d3, 0x99u);
  }
  CHECK_EQ(env.get32(0x60000), 0u);   // lv2 result CELL_OK
  CHECK(env.fatals.empty());
}

// A job queue: a hand assembled job binary (entry at +0x10, r3 = context, r4 = descriptor in LS) copies the first user data quadword of its
// descriptor {ea, value, ..} to `ea` by DMA. Jobs run in push order, a descriptor can be copied at push time or stay in guest memory.
std::vector<u8> job_binary() {
  P p;
  p.e(s::lqd(5, 4, 3));       // user data at descriptor + 0x30
  p.e(s::stqa(5, 0x2400));
  p.dma(0x2400, 5, 16, MFC_PUT);
  p.e(s::bi(0));
  // layout of the game's job binaries: 16 byte header, entry at +0x10 (a branch), header fields at +0x30..+0x5F (memory size at +0x3C), code from +0x60
  std::vector<u32> words(24, 0);
  words[4] = s::br(24 - 4);
  words.insert(words.end(), p.w.begin(), p.w.end());
  while (words.size() % 4) words.push_back(0);   // the descriptor gives the size in 16 byte units
  return words_to_bytes(words);
}

std::vector<u8> job_descriptor(u32 ea_bin, u32 bin_size, u32 out_ea, u32 value) {
  std::vector<u8> d(0x40, 0);
  auto w = [&](u32 off, u32 v) { for (int i = 0; i < 4; i++) d[off + i] = static_cast<u8>(v >> (24 - 8 * i)); };
  w(4, ea_bin);
  d[8] = static_cast<u8>((bin_size / 16) >> 8);
  d[9] = static_cast<u8>(bin_size / 16);
  w(0x30, out_ea);
  w(0x34, value);
  return d;
}

void test_job_queue() {
  Env env(2);
  auto jq = std::make_shared<SpursJobQueue>();
  u8 pr[8] = {1, 1, 1, 1, 1, 1, 1, 1};
  u32 wid = 99;
  CHECK_EQ(static_cast<u32>(env.k->add_jobqueue_workload(jq, pr, 1, 1, "jq", &wid)), 0u);
  CHECK_EQ(wid, 0u);
  CHECK(env.ram[kSpurs + spoff::wklState1] == SPURS_WKL_STATE_RUNNABLE);
  const std::vector<u8> bin = job_binary();
  std::memcpy(env.ram.data() + 0x50000, bin.data(), bin.size());
  // job 1: descriptor copied at push; job 2: descriptor stays in guest memory
  SpursJob j1;
  j1.copy = job_descriptor(0x50000, static_cast<u32>(bin.size()), 0x60000, 0x1111);
  j1.size = static_cast<u32>(j1.copy.size());
  j1.port = 7;
  jq->push(std::move(j1));
  const std::vector<u8> d2 = job_descriptor(0x50000, static_cast<u32>(bin.size()), 0x60010, 0x2222);
  std::memcpy(env.ram.data() + 0x58000, d2.data(), d2.size());
  SpursJob j2;
  j2.ea = 0x58000;
  j2.size = static_cast<u32>(d2.size());
  j2.port = 8;
  jq->push(std::move(j2));
  env.k->wake();
  jq->wait_idle(7);
  CHECK_EQ(env.get32(0x60000), 0x60000u);   // quad {ea, value}
  CHECK_EQ(env.get32(0x60004), 0x1111u);
  jq->wait_idle(0);
  CHECK_EQ(env.get32(0x60010), 0x60010u);
  CHECK_EQ(env.get32(0x60014), 0x2222u);
  CHECK(jq->idle());
  CHECK_EQ(jq->jobs_done, 2u);
  // shutdown / join of the workload
  CHECK_EQ(static_cast<u32>(env.k->shutdown_workload(wid)), 0u);
  CHECK_EQ(static_cast<u32>(env.k->wait_workload_shutdown(wid)), 0u);
  CHECK(env.fatals.empty());
  for (auto& f : env.fatals) std::fprintf(stderr, "fatal: %s\n", f.c_str());
  {  // a job whose binary is not in guest memory stops the run loudly
    Env e2(1);
    auto q2 = std::make_shared<SpursJobQueue>();
    u32 w2 = 0;
    e2.k->add_jobqueue_workload(q2, pr, 1, 1, "jq", &w2);
    SpursJob bad;
    bad.copy = job_descriptor(0x40000000, 64, 0x60000, 1);   // outside the test's 4 MiB
    bad.size = static_cast<u32>(bad.copy.size());
    q2->push(std::move(bad));
    e2.k->wake();
    CHECK(e2.wait_for([&] { std::lock_guard<std::mutex> lk(e2.m); return !e2.fatals.empty(); }));
    std::lock_guard<std::mutex> lk(e2.m);
    CHECK(!e2.fatals.empty() && e2.fatals[0].find("cannot be loaded") != std::string::npos);
  }
}

void test_loud_failures() {
  {  // a task that executes a stop the policy module does not know
    Env env(1);
    env.workload();
    P p;
    p.set_sp();
    p.e(s::stop(0x1234));
    const u32 elf = env.image(p, 0x40000);
    u32 id;
    CHECK_EQ(env.k->ops().create_task(kTaskset, &id, elf, 0, 0, nullptr, nullptr), 0);
    env.k->ops().task_start(kTaskset, id);
    env.k->wake();
    CHECK(env.wait_for([&] { std::lock_guard<std::mutex> lk(env.m); return !env.fatals.empty(); }));
    std::lock_guard<std::mutex> lk(env.m);
    CHECK(!env.fatals.empty() && env.fatals[0].find("stop 0x1234") != std::string::npos);
  }
  {  // a task that is not an SPU ELF
    Env env(1);
    env.workload();
    u32 id;
    CHECK_EQ(env.k->ops().create_task(kTaskset, &id, 0x40000, 0, 0, nullptr, nullptr), 0);
    env.k->ops().task_start(kTaskset, id);
    env.k->wake();
    CHECK(env.wait_for([&] { std::lock_guard<std::mutex> lk(env.m); return !env.fatals.empty(); }));
    std::lock_guard<std::mutex> lk(env.m);
    CHECK(!env.fatals.empty() && env.fatals[0].find("loading the ELF") != std::string::npos);
  }
}

// ---- CellSpursQueue: the PPU side operations against the SPU side begin / end pop protocol (hand assembled, as the SDK's queue code does it) ----
constexpr u32 kQ = 0x70000, kQBuf = 0x71000, kQDepth = 8;

void queue_init(Env& env, u32 dir) {
  std::memset(env.ram.data() + kQ, 0, 128);
  env.put32(kQ + 8, 16);
  env.put32(kQ + 12, kQDepth);
  env.put32(kQ + 0x14, kQBuf);   // u64 buffer
  env.put32(kQ + 0x18, 0xFFFFFFFFu);
  env.put32(kQ + 0x1C, dir);
  env.put32(kQ + 0x64, kTaskset);
}

// Pops `count` entries: begin (getllar, wait for W0 >= 0 and W0 != W1, store ~W0, putllc), copy the entry (slot W0 mod depth) to the output array,
// end (getllar, store ~cur + 1, putllc). Both putllc retry from their getllar.
P make_popper(u32 out, u32 count) {
  P p;
  p.set_sp();
  p.li(40, kQ); p.li(41, kQBuf); p.li(42, out); p.li(43, count);
  p.e(s::fsmbi(20, 0xF000));                          // selects word 0
  const u32 loop = p.here();
  auto getllar = [&] {
    p.ch(MFC_LSA, 0x80); p.ch(MFC_EAH, 0); p.e(s::wrch(MFC_EAL, 40)); p.ch(MFC_Size, 128); p.ch(MFC_TagID, 0); p.ch(MFC_Cmd, MFC_GETLLAR);
    p.e(s::rdch(9, MFC_RdAtomicStat));
    p.e(s::lqa(10, 0x80));
  };
  auto putllc = [&] {
    p.ch(MFC_LSA, 0x80); p.ch(MFC_EAH, 0); p.e(s::wrch(MFC_EAL, 40)); p.ch(MFC_Size, 128); p.ch(MFC_TagID, 0); p.ch(MFC_Cmd, MFC_PUTLLC);
    p.e(s::rdch(9, MFC_RdAtomicStat));
  };
  // begin
  const u32 begin = p.here();
  getllar();
  p.e(s::rotqbyi(11, 10, 4));                         // W1
  p.e(s::cgti(12, 10, -1));                           // W0 >= 0
  p.e(s::brz(12, -static_cast<s32>((p.here() - begin) / 4)));   // a pop is in progress: retry
  p.e(s::ceq(13, 10, 11));
  p.e(s::brnz(13, -static_cast<s32>((p.here() - begin) / 4)));  // empty: retry
  p.e(s::nor(14, 10, 10));
  p.e(s::selb(15, 10, 14, 20));
  p.e(s::stqa(15, 0x80));
  putllc();
  p.e(s::brnz(9, -static_cast<s32>((p.here() - begin) / 4)));   // reservation lost: retry
  p.e(s::andi(17, 10, kQDepth - 1));
  p.e(s::shli(17, 17, 4));
  p.e(s::a(18, 41, 17));
  p.dma(0x4010, 18, 16, MFC_GET);
  p.dma(0x4010, 42, 16, MFC_PUT);
  p.e(s::ai(42, 42, 16));
  // end
  const u32 end = p.here();
  getllar();
  p.e(s::nor(14, 10, 10));
  p.e(s::ai(14, 14, 1));
  p.e(s::ceqi(16, 14, 2 * kQDepth));
  p.e(s::andc(14, 14, 16));                           // n + 1 == 2 * depth wraps to 0
  p.e(s::selb(15, 10, 14, 20));
  p.e(s::stqa(15, 0x80));
  putllc();
  p.e(s::brnz(9, -static_cast<s32>((p.here() - end) / 4)));
  p.e(s::ai(43, 43, -1));
  p.e(s::brnz(43, -static_cast<s32>((p.here() - loop) / 4)));
  p.syscall(0);
  return p;
}

void test_queue_ppu_ops() {
  Env env(1);
  queue_init(env, 3);
  u8* line = env.ram.data() + kQ;
  u8* buf = env.ram.data() + kQBuf;
  u8 e[16] = {}, out[16];
  u32 waiter;
  auto set_entry = [&](u32 v) { u32 b = be32(v); std::memcpy(e, &b, 4); };
  auto first = [&] { u32 v; std::memcpy(&v, out, 4); return be32(v); };
  CHECK_EQ(spurs_queue::size(line), 0u);
  CHECK_EQ(static_cast<u32>(spurs_queue::pop(line, buf, out, &waiter)), static_cast<u32>(CELL_SPURS_TASK_ERROR_AGAIN));   // empty
  for (u32 i = 0; i < kQDepth; i++) { set_entry(100 + i); CHECK_EQ(spurs_queue::push(line, buf, e, &waiter), 0); }
  CHECK_EQ(spurs_queue::size(line), kQDepth);
  set_entry(999);
  CHECK_EQ(static_cast<u32>(spurs_queue::push(line, buf, e, &waiter)), static_cast<u32>(CELL_SPURS_TASK_ERROR_AGAIN));       // full
  CHECK_EQ(env.get32(kQ + 4), kQDepth);                                                                                         // push counter
  for (u32 i = 0; i < 3; i++) { CHECK_EQ(spurs_queue::pop(line, buf, out, &waiter), 0); CHECK_EQ(first(), 100 + i); }          // FIFO
  CHECK_EQ(env.get32(kQ), 3u);
  CHECK_EQ(spurs_queue::push(line, buf, e, &waiter), 0);                                                                         // wraps to slot 0
  CHECK_EQ(env.get32(kQBuf), 999u);
  CHECK_EQ(spurs_queue::size(line), kQDepth - 3 + 1);
  // an SPU pop in progress (W0 = ~3): the PPU may not pop, and the slot stays occupied
  env.put32(kQ, ~3u);
  CHECK_EQ(static_cast<u32>(spurs_queue::pop(line, buf, out, &waiter)), static_cast<u32>(CELL_SPURS_TASK_ERROR_BUSY));
  CHECK_EQ(static_cast<u32>(spurs_queue::clear(line)), static_cast<u32>(CELL_SPURS_TASK_ERROR_BUSY));
  env.put32(kQ, 4u);
  // a push in progress (W1 = ~n): that entry is not available to a pop
  env.put32(kQ, 9u);
  env.put32(kQ + 4, ~9u);
  CHECK_EQ(static_cast<u32>(spurs_queue::pop(line, buf, out, &waiter)), static_cast<u32>(CELL_SPURS_TASK_ERROR_AGAIN));
  CHECK_EQ(static_cast<u32>(spurs_queue::push(line, buf, e, &waiter)), static_cast<u32>(CELL_SPURS_TASK_ERROR_BUSY));
  env.put32(kQ + 4, 12u);
  CHECK_EQ(spurs_queue::size(line), 3u);
  CHECK_EQ(spurs_queue::clear(line), 0);
  CHECK_EQ(env.get32(kQ), 12u);
  CHECK_EQ(spurs_queue::size(line), 0u);
  // counters wrap at 2 * depth: W1 = 15 (slot 7) -> 0, a queue holding entries across the wrap
  env.put32(kQ, 14u);
  env.put32(kQ + 4, 15u);
  set_entry(555);
  CHECK_EQ(spurs_queue::push(line, buf, e, &waiter), 0);
  CHECK_EQ(env.get32(kQ + 4), 0u);
  CHECK_EQ(env.get32(kQBuf + 16 * 7), 555u);
  CHECK_EQ(spurs_queue::size(line), 2u);                    // (0 - 14) mod 16
  CHECK_EQ(spurs_queue::pop(line, buf, out, &waiter), 0);   // slot 14 mod 8 = 6
  CHECK_EQ(spurs_queue::pop(line, buf, out, &waiter), 0);
  CHECK_EQ(first(), 555u);
  CHECK_EQ(env.get32(kQ), 0u);                              // 15 + 1 wraps
  CHECK_EQ(static_cast<u32>(spurs_queue::pop(line, buf, out, &waiter)), static_cast<u32>(CELL_SPURS_TASK_ERROR_AGAIN));
  env.put32(kQ, 12u);
  env.put32(kQ + 4, 12u);
  // waiters: the first id of the list of the opposite side is reported
  env.ram[kQ + 0x20] = 2; env.ram[kQ + 0x21] = 7; env.ram[kQ + 0x22] = 9;   // two waiting poppers
  env.ram[kQ + 0x30] = 1; env.ram[kQ + 0x31] = 4;                          // one waiting pusher
  CHECK_EQ(spurs_queue::push(line, buf, e, &waiter), 0);      // the queue was empty: wake the first waiting popper
  CHECK_EQ(waiter, 7u);
  CHECK_EQ(spurs_queue::push(line, buf, e, &waiter), 0);      // an entry is already there: the wake in flight covers it
  CHECK_EQ(waiter, 0xFFFFFFFFu);
  CHECK_EQ(spurs_queue::pop(line, buf, out, &waiter), 0);     // not full: no pusher waits for room
  CHECK_EQ(waiter, 0xFFFFFFFFu);
  CHECK_EQ(spurs_queue::pop(line, buf, out, &waiter), 0);
  for (u32 i = 0; i < kQDepth; i++) CHECK_EQ(spurs_queue::push(line, buf, e, &waiter), 0);
  CHECK_EQ(spurs_queue::pop(line, buf, out, &waiter), 0);     // the queue was full: wake the first waiting pusher
  CHECK_EQ(waiter, 4u);
  CHECK_EQ(spurs_queue::pop(line, buf, out, &waiter), 0);
  CHECK_EQ(waiter, 0xFFFFFFFFu);
  // directions: PPU2SPU only pushes from the PPU, SPU2PPU only pops
  env.put32(kQ + 0x1C, 2);
  CHECK_EQ(static_cast<u32>(spurs_queue::pop(line, buf, out, &waiter)), static_cast<u32>(CELL_SPURS_TASK_ERROR_PERM));
  env.put32(kQ + 0x1C, 1);
  CHECK_EQ(static_cast<u32>(spurs_queue::push(line, buf, e, &waiter)), static_cast<u32>(CELL_SPURS_TASK_ERROR_PERM));
  env.put32(kQ + 0x1C, 0);
  CHECK_EQ(static_cast<u32>(spurs_queue::push(line, buf, e, &waiter)), static_cast<u32>(CELL_SPURS_TASK_ERROR_PERM));
}

// Two PPU threads push 2 x 200 unique entries (blocking while full) while two SPU tasks pop 200 each: nothing lost, nothing duplicated, per producer order kept.
void test_queue_stress() {
  Env env(2);
  env.workload();
  queue_init(env, 3);
  const u32 kPer = 200, kOut[2] = {0x90000, 0x94000};
  u32 elf[2], id[2] = {99, 99};
  for (int i = 0; i < 2; i++) {
    elf[i] = env.image(make_popper(kOut[i], kPer), 0x40000 + 0x4000 * i, {{1, 0x4000, 0x100, std::vector<u8>(16, 0), 6}});
    CHECK_EQ(env.k->ops().create_task(kTaskset, &id[i], elf[i], 0, 0, nullptr, nullptr), 0);
  }
  std::vector<std::thread> producers;
  for (u32 t = 0; t < 2; t++)
    producers.emplace_back([&, t] {
      u8* line = env.ram.data() + kQ;
      u8* buf = env.ram.data() + kQBuf;
      for (u32 i = 0; i < kPer; i++) {
        u8 e[16] = {};
        const u32 v = be32(1000 * (t + 1) + i);
        std::memcpy(e, &v, 4);
        u32 waiter;
        s32 rc;
        while ((rc = spurs_queue::push(line, buf, e, &waiter)) == static_cast<s32>(CELL_SPURS_TASK_ERROR_AGAIN)) std::this_thread::sleep_for(std::chrono::microseconds(50));
        CHECK_EQ(rc, 0);
      }
    });
  for (int i = 0; i < 2; i++) CHECK_EQ(env.k->ops().task_start(kTaskset, id[i]), 0);
  env.k->wake();
  for (auto& th : producers) th.join();
  CHECK(env.wait_for([&] { return !env.bit(tsoff::enabled, id[0]) && !env.bit(tsoff::enabled, id[1]); }, 20000));
  CHECK(env.fatals.empty());
  for (auto& f : env.fatals) std::fprintf(stderr, "fatal: %s\n", f.c_str());
  std::vector<int> seen(2 * 1000 + kPer + 1000, 0);
  u32 last[2][2] = {{0, 0}, {0, 0}};   // [consumer][producer]: last index seen
  bool order_ok = true;
  for (int c = 0; c < 2; c++)
    for (u32 i = 0; i < kPer; i++) {
      const u32 v = env.get32(kOut[c] + 16 * i);
      CHECK(v >= 1000 && v < 3000 && (v % 1000) < kPer);
      if (v < 1000 || v >= 3000) continue;
      seen[v]++;
      const u32 prod = v / 1000 - 1, idx = v % 1000;
      if (idx < last[c][prod]) order_ok = false;
      last[c][prod] = idx;
    }
  bool exact = true;
  for (u32 t = 0; t < 2; t++) for (u32 i = 0; i < kPer; i++) if (seen[1000 * (t + 1) + i] != 1) exact = false;
  CHECK(exact);
  CHECK(order_ok);
  CHECK_EQ(env.get32(kQ), (2 * kPer) % (2 * kQDepth));      // both counters wrapped at 2 * depth
  CHECK_EQ(env.get32(kQ + 4), (2 * kPer) % (2 * kQDepth));
}

}  // namespace

int main() {
  test_start_exit_join();
  test_wait_signal_context();
  test_yield();
  test_two_spus_two_tasksets_priorities();
  test_errors();
  test_task_send_event();
  test_job_queue();
  test_loud_failures();
  test_queue_ppu_ops();
  test_queue_stress();
  return finish("spu_test_spurs");
}
