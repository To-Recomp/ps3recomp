// cellSpurs (core, taskset, task, event flag) and the aborting parts of the queue / job queue libraries on top of ps3rt_spu's SpursKernel.
// Layouts of the guest structures follow libspurs as documented by public reverse engineering (see docs/SPU.md); parts whose SPU side layout is
// not known (CellSpursQueue / LFQueue contents, job queue job format) stop with a message that names the missing piece.
#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

#include "libs.hpp"
#include "ps3rt/spu.hpp"
#include "ps3rt/spurs.hpp"
#include "spu_rt.hpp"

namespace ps3rt {
namespace {

using namespace spu;

struct SpursObj {
  u32 ea = 0, sdk = 0, n_spus = 0;
  s32 sp = 0, pp = 0;
  bool exit_if_no_work = false, second = false;
  std::string prefix;
  std::unique_ptr<SpursKernel> k;
};

std::mutex g_m;
std::map<u32, std::shared_ptr<SpursObj>> g_spurs;
struct QueueObj { u32 owner = 0; u32 queue_id = 0; u8 port = 0xFF; bool attached = false, lf = false; };
std::map<u32, QueueObj> g_queues;  // CellSpursQueue / LFQueue ea -> host state
std::mutex g_ef;                   // event flag control updates by the PPU side
// The SPU side event flag code updates the same line with getllar/putllc: a PPU check-then-register (wait) or check-then-wake (set) must be atomic against
// it too, or an SPU set that lands between the PPU's look and its write is lost and the waiter sleeps forever.
struct EfGuard {
  std::lock_guard<std::mutex> a{g_ef}, b{spu::reservation_mutex()};
};

inline u64 E(u32 code) { return static_cast<u64>(static_cast<s64>(static_cast<s32>(code))); }
Runtime& RT() { return Runtime::get(); }
u8* P(ea_t ea) { return RT().mem.base() + ea; }
u16 rd16(ea_t ea) { return RT().mem.r16(ea); }
void wr16(ea_t ea, u16 v) { RT().mem.w16(ea, v); }

std::shared_ptr<SpursObj> find_spurs(u32 ea) {
  std::lock_guard<std::mutex> lk(g_m);
  auto it = g_spurs.find(ea);
  return it == g_spurs.end() ? nullptr : it->second;
}
std::shared_ptr<SpursObj> spurs_of_taskset(u32 ts) { return find_spurs(RT().mem.r32(ts + tsoff::spurs + 4)); }

SpursHost make_host() {
  SpursHost h;
  Runtime& r = RT();
  h.mem = r.mem.base();
  h.mem_size = Memory::kSize;
  h.is_mapped = [](u32 ea, u32 size) { return Runtime::get().mem.is_mapped(ea, size); };
  h.send_event = [](u32 q, u64 src, u64 d1, u64 d2, u64 d3) -> s32 {
    auto queue = Runtime::get().kernel.queues.get(q);
    if (!queue) return LV2_ENOTCONN;
    KEvent e;
    e.source = src; e.data1 = d1; e.data2 = d2; e.data3 = d3;
    const s32 rc = queue->send(e);
    return rc == static_cast<s32>(CELL_EBUSY) ? LV2_EAGAIN : rc;
  };
  h.fatal = [](const std::string& s) { fatal("SPURS: %s", s.c_str()); };
  return h;
}

// ---- attributes ----
// CellSpursAttribute: +0 revision, +4 sdkVersion, +8 nSpus, +12 spuThreadGroupPriority, +16 ppuThreadPriority, +0x14 exitIfNoWork (u8),
// +0x15 name prefix (15 bytes), +0x24 prefix size, +0x28 flags (bit 0: spu printf), +0x2C memory container, +0x30 thread group type.
constexpr u32 kAttrSize = 0x200;

u64 _cellSpursAttributeInitialize(Args& a) {
  const ea_t p = a.ptr(0);
  if (!p) return E(CELL_SPURS_CORE_ERROR_NULL_POINTER);
  if (p & 7) return E(CELL_SPURS_CORE_ERROR_ALIGN);
  a.mem.fill(p, 0, kAttrSize);
  a.mem.w32(p, a.u32_(1));
  a.mem.w32(p + 4, a.u32_(2));
  a.mem.w32(p + 8, a.u32_(3));
  a.mem.w32(p + 12, a.u32_(4));
  a.mem.w32(p + 16, a.u32_(5));
  a.mem.w8(p + 0x14, static_cast<u8>(a.u32_(6) & 1));
  return 0;
}
u64 cellSpursAttributeSetNamePrefix(Args& a) {
  const ea_t p = a.ptr(0);
  const u32 n = a.u32_(2);
  if (!p || !a.ptr(1)) return E(CELL_SPURS_CORE_ERROR_NULL_POINTER);
  if (p & 7) return E(CELL_SPURS_CORE_ERROR_ALIGN);
  if (n > 15) return E(CELL_SPURS_CORE_ERROR_INVAL);
  a.mem.fill(p + 0x15, 0, 16);
  a.mem.write(p + 0x15, a.mem.base() + a.ptr(1), n);
  a.mem.w32(p + 0x24, n);
  return 0;
}
u64 cellSpursAttributeSetSpuThreadGroupType(Args& a) {
  const ea_t p = a.ptr(0);
  if (!p) return E(CELL_SPURS_CORE_ERROR_NULL_POINTER);
  if (p & 7) return E(CELL_SPURS_CORE_ERROR_ALIGN);
  a.mem.w32(p + 0x30, a.u32_(1));
  return 0;
}
u64 cellSpursAttributeSetMemoryContainerForSpuThread(Args& a) {
  const ea_t p = a.ptr(0);
  if (!p) return E(CELL_SPURS_CORE_ERROR_NULL_POINTER);
  if (p & 7) return E(CELL_SPURS_CORE_ERROR_ALIGN);
  a.mem.w32(p + 0x2C, a.u32_(1));
  return 0;
}
u64 cellSpursAttributeEnableSpuPrintfIfAvailable(Args& a) {
  const ea_t p = a.ptr(0);
  if (!p) return E(CELL_SPURS_CORE_ERROR_NULL_POINTER);
  if (p & 7) return E(CELL_SPURS_CORE_ERROR_ALIGN);
  a.mem.w32(p + 0x28, a.mem.r32(p + 0x28) | 1);
  return 0;
}

// ---- core ----

u64 spurs_init(Args& a, ea_t spurs, u32 rev, u32 sdk, u32 nspus, s32 sp, s32 pp, bool exit_if_no_work, const std::string& prefix, bool second) {
  (void)rev;
  if (!spurs) return E(CELL_SPURS_CORE_ERROR_NULL_POINTER);
  if (spurs & 127) return E(CELL_SPURS_CORE_ERROR_ALIGN);
  if (nspus < 1 || nspus > kSpursMaxSpu) return E(CELL_SPURS_CORE_ERROR_INVAL);
  if (RT().cfg.skip_spurs_init) {
    log(LogLevel::Warn, "cellSpursInitialize skipped (bring-up): no SPURS instance at 0x%08x", spurs);
    return 0;
  }
  const u32 size = second ? kSpursSize2 : kSpursSize;
  if (!a.mem.is_mapped(spurs, size)) return E(CELL_SPURS_CORE_ERROR_NULL_POINTER);
  a.mem.fill(spurs, 0, size);
  P(spurs)[spoff::nSpus] = static_cast<u8>(nspus);
  P(spurs)[spoff::flags1] = static_cast<u8>((exit_if_no_work ? SF1_EXIT_IF_NO_WORK : 0));
  auto o = std::make_shared<SpursObj>();
  o->ea = spurs; o->sdk = sdk; o->n_spus = nspus; o->sp = sp; o->pp = pp; o->exit_if_no_work = exit_if_no_work; o->second = second; o->prefix = prefix;
  o->k.reset(new SpursKernel(make_host(), spurs, nspus, second, sdk));
  std::lock_guard<std::mutex> lk(g_m);
  if (g_spurs.count(spurs)) return E(CELL_SPURS_CORE_ERROR_STAT);
  g_spurs[spurs] = o;
  return 0;
}
u64 cellSpursInitialize(Args& a) { return spurs_init(a, a.ptr(0), 0, 0, a.u32_(1), a.s32_(2), a.s32_(3), a.u32_(4) & 1, "", false); }
u64 init_with_attr(Args& a, bool second) {
  const ea_t attr = a.ptr(1);
  if (!a.ptr(0) || !attr) return E(CELL_SPURS_CORE_ERROR_NULL_POINTER);
  if (attr & 7) return E(CELL_SPURS_CORE_ERROR_ALIGN);
  const u32 n = a.mem.r32(attr + 0x24);
  std::string prefix(reinterpret_cast<const char*>(P(attr + 0x15)), std::min<u32>(n, 15));
  return spurs_init(a, a.ptr(0), a.mem.r32(attr), a.mem.r32(attr + 4), a.mem.r32(attr + 8), static_cast<s32>(a.mem.r32(attr + 12)),
                    static_cast<s32>(a.mem.r32(attr + 16)), a.mem.r8(attr + 0x14) != 0, prefix, second);
}
u64 cellSpursInitializeWithAttribute(Args& a) { return init_with_attr(a, false); }
u64 cellSpursInitializeWithAttribute2(Args& a) { return init_with_attr(a, true); }
u64 cellSpursFinalize(Args& a) {
  if (!a.ptr(0)) return E(CELL_SPURS_CORE_ERROR_NULL_POINTER);
  if (a.ptr(0) & 127) return E(CELL_SPURS_CORE_ERROR_ALIGN);
  auto o = find_spurs(a.ptr(0));
  if (!o) return RT().cfg.skip_spurs_init ? 0 : E(CELL_SPURS_CORE_ERROR_STAT);
  const s32 rc = o->k->finalize();
  if (rc) return E(static_cast<u32>(rc));
  std::lock_guard<std::mutex> lk(g_m);
  g_spurs.erase(a.ptr(0));
  return 0;
}
u64 cellSpursGetInfo(Args& a) {
  auto o = find_spurs(a.ptr(0));
  if (!o) return E(CELL_SPURS_CORE_ERROR_STAT);
  if (!a.ptr(1)) return E(CELL_SPURS_CORE_ERROR_NULL_POINTER);
  a.mem.fill(a.ptr(1), 0, 280);
  const ea_t p = a.ptr(1);
  a.mem.w32(p, o->n_spus);
  a.mem.w32(p + 4, static_cast<u32>(o->sp));
  a.mem.w32(p + 8, static_cast<u32>(o->pp));
  a.mem.w8(p + 0x0C, o->exit_if_no_work);
  a.mem.w8(p + 0x0D, o->second);
  a.mem.write(p + 0x58, o->prefix.data(), std::min<size_t>(o->prefix.size(), 15));
  a.mem.w32(p + 0x68, static_cast<u32>(o->prefix.size()));
  return 0;
}
u64 cellSpursSetPriorities(Args& a) {
  auto o = find_spurs(a.ptr(0));
  if (!o) return E(CELL_SPURS_CORE_ERROR_STAT);
  if (!a.ptr(2)) return E(CELL_SPURS_CORE_ERROR_NULL_POINTER);
  u8 pr[8];
  std::memcpy(pr, P(a.ptr(2)), 8);
  return E(static_cast<u32>(o->k->set_priorities(a.u32_(1), pr)));
}
u64 cellSpursAttachLv2EventQueue(Args& a) {
  // (spurs, queue, u8* port, s32 isDynamic)
  auto o = find_spurs(a.ptr(0));
  if (!o) return E(CELL_SPURS_CORE_ERROR_STAT);
  if (!a.ptr(2)) return E(CELL_SPURS_CORE_ERROR_NULL_POINTER);
  u8 port = a.mem.r8(a.ptr(2));
  if (a.s32_(3) == 0 && port > 15) return E(CELL_SPURS_CORE_ERROR_PERM);
  const s32 rc = o->k->attach_event_queue(a.u32_(1), &port, a.s32_(3) != 0);
  if (rc == 0) a.mem.w8(a.ptr(2), port);
  return E(static_cast<u32>(rc));
}
u64 cellSpursDetachLv2EventQueue(Args& a) {
  auto o = find_spurs(a.ptr(0));
  if (!o) return E(CELL_SPURS_CORE_ERROR_STAT);
  return E(static_cast<u32>(o->k->detach_event_queue(static_cast<u8>(a.u32_(1)))));
}
u64 cellSpursGetSpuGuid(Args& a) {
  (void)a;
  fatal("cellSpurs::cellSpursGetSpuGuid called: the SPURS kernel image GUID is not modelled (the HLE kernel has no firmware image)");
}

// ---- taskset ----
// CellSpursTasksetAttribute: +0 revision, +4 sdkVersion, +8 args (u64), +0x10 priority[8], +0x18 maxContention, +0x1C name ptr, +0x20 tasksetSize,
// +0x24 enableClearLs. CellSpursTasksetAttribute2: +0 revision, +4 name ptr, +8 args (u64), +0x10 priority[8], +0x18 maxContention,
// +0x1C enableClearLs, +0x20 task name buffer.

u64 _cellSpursTasksetAttributeInitialize(Args& a) {
  // (attr, revision, sdkVersion, args u64, priority*, maxContention)
  const ea_t p = a.ptr(0);
  if (!p) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  if (p & 7) return E(CELL_SPURS_TASK_ERROR_ALIGN);
  if (!a.ptr(4)) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  a.mem.fill(p, 0, 128);
  a.mem.w32(p, a.u32_(1));
  a.mem.w32(p + 4, a.u32_(2));
  a.mem.w64(p + 8, a.u64_(3));
  a.mem.write(p + 0x10, P(a.ptr(4)), 8);
  a.mem.w32(p + 0x18, a.u32_(5));
  a.mem.w32(p + 0x20, kTasksetSize);
  return 0;
}
u64 _cellSpursTasksetAttribute2Initialize(Args& a) {
  const ea_t p = a.ptr(0);
  if (!p) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  if (p & 7) return E(CELL_SPURS_TASK_ERROR_ALIGN);
  a.mem.fill(p, 0, 128);
  a.mem.w32(p, a.u32_(1));
  for (int i = 0; i < 8; i++) a.mem.w8(p + 0x10 + i, 1);
  a.mem.w32(p + 0x18, 8);
  return 0;
}
u64 cellSpursTasksetAttributeSetName(Args& a) {
  if (!a.ptr(0) || !a.ptr(1)) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  if (a.ptr(0) & 7) return E(CELL_SPURS_TASK_ERROR_ALIGN);
  a.mem.w32(a.ptr(0) + 0x1C, a.ptr(1));
  return 0;
}

u64 create_taskset(Args& a, ea_t spurs, ea_t ts, u64 args, const u8 prio[8], u32 max_c, ea_t name_ea, u32 size, s32 clear_ls) {
  if (!spurs || !ts) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  auto o = find_spurs(spurs);
  if (!o) return E(CELL_SPURS_TASK_ERROR_STAT);
  s32 rc = o->k->ops().init_taskset(spurs, ts, args, size, clear_ls);
  if (rc) return E(static_cast<u32>(rc));
  const std::string name = name_ea ? a.mem.read_cstr(name_ea, 32) : std::string("taskset");
  u32 wid = 0;
  rc = o->k->add_taskset_workload(ts, prio, 1, max_c ? max_c : 8, name, &wid);
  if (rc) return E(static_cast<u32>(rc));
  o->k->wake();
  return 0;
}
u64 cellSpursCreateTaskset(Args& a) {
  // (spurs, taskset, args u64, priority*, maxContention)
  u8 pr[8] = {1, 1, 1, 1, 1, 1, 1, 1};
  if (a.ptr(3)) std::memcpy(pr, P(a.ptr(3)), 8);
  return create_taskset(a, a.ptr(0), a.ptr(1), a.u64_(2), pr, a.u32_(4), 0, kTasksetSize, 0);
}
u64 cellSpursCreateTasksetWithAttribute(Args& a) {
  const ea_t at = a.ptr(2);
  if (!at) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  if (at & 7) return E(CELL_SPURS_TASK_ERROR_ALIGN);
  u8 pr[8];
  std::memcpy(pr, P(at + 0x10), 8);
  return create_taskset(a, a.ptr(0), a.ptr(1), a.mem.r64(at + 8), pr, a.mem.r32(at + 0x18), a.mem.r32(at + 0x1C), a.mem.r32(at + 0x20) ? a.mem.r32(at + 0x20) : kTasksetSize,
                        static_cast<s32>(a.mem.r32(at + 0x24)));
}
u64 cellSpursCreateTaskset2(Args& a) {
  const ea_t at = a.ptr(2);
  if (!at) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  if (at & 7) return E(CELL_SPURS_TASK_ERROR_ALIGN);
  u8 pr[8];
  std::memcpy(pr, P(at + 0x10), 8);
  return create_taskset(a, a.ptr(0), a.ptr(1), a.mem.r64(at + 8), pr, a.mem.r32(at + 0x18), a.mem.r32(at + 4), kTaskset2Size, static_cast<s32>(a.mem.r32(at + 0x1C)));
}
u64 cellSpursShutdownTaskset(Args& a) {
  if (!a.ptr(0)) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  if (a.ptr(0) & 127) return E(CELL_SPURS_TASK_ERROR_ALIGN);
  auto o = spurs_of_taskset(a.ptr(0));
  if (!o) return E(CELL_SPURS_TASK_ERROR_STAT);
  const s32 rc = o->k->shutdown_workload(a.mem.r32(a.ptr(0) + tsoff::wid));
  return E(rc == 0 ? 0 : (rc == static_cast<s32>(CELL_SPURS_POLICY_MODULE_ERROR_SRCH) ? CELL_SPURS_TASK_ERROR_SRCH : CELL_SPURS_TASK_ERROR_STAT));
}
u64 cellSpursJoinTaskset(Args& a) {
  if (!a.ptr(0)) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  if (a.ptr(0) & 127) return E(CELL_SPURS_TASK_ERROR_ALIGN);
  auto o = spurs_of_taskset(a.ptr(0));
  if (!o) return E(CELL_SPURS_TASK_ERROR_STAT);
  const s32 rc = o->k->wait_workload_shutdown(a.mem.r32(a.ptr(0) + tsoff::wid));
  return E(rc == 0 ? 0 : (rc == static_cast<s32>(CELL_SPURS_POLICY_MODULE_ERROR_SRCH) ? CELL_SPURS_TASK_ERROR_SRCH : CELL_SPURS_TASK_ERROR_STAT));
}

// cellSpursDestroyTaskset2 (taskset): the taskset must have no task left; its workload is shut down and removed.
u64 cellSpursDestroyTaskset2(Args& a) {
  if (!a.ptr(0)) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  if (a.ptr(0) & 127) return E(CELL_SPURS_TASK_ERROR_ALIGN);
  auto o = spurs_of_taskset(a.ptr(0));
  if (!o) return E(CELL_SPURS_TASK_ERROR_STAT);
  if (o->k->task_count(a.ptr(0))) return E(CELL_SPURS_TASK_ERROR_BUSY);
  const u32 wid = a.mem.r32(a.ptr(0) + tsoff::wid);
  s32 rc = o->k->shutdown_workload(wid);
  if (rc == 0) rc = o->k->wait_workload_shutdown(wid);
  return E(rc == 0 ? 0 : (rc == static_cast<s32>(CELL_SPURS_POLICY_MODULE_ERROR_SRCH) ? CELL_SPURS_TASK_ERROR_SRCH : CELL_SPURS_TASK_ERROR_STAT));
}

// ---- tasks ----
// CellSpursTaskAttribute (ps3rt layout, only this library reads it): +0 revision, +4 sdk, +8 elf, +0x10 lsPattern[4], +0x20 argument[4].
// CellSpursTaskAttribute2: +0 revision, +4 sizeContext, +8 eaContext (u64), +0x10 lsPattern[4], +0x20 name ptr.

void read_words(const Memory& m, ea_t ea, u32 out[4]) { for (int i = 0; i < 4; i++) out[i] = m.r32(ea + 4 * i); }

u64 start_task(const std::shared_ptr<SpursObj>& o, ea_t ts, u32* id, u32 elf, u32 ctx, u32 size, const u32* pat, const u32* arg) {
  s32 rc = o->k->ops().create_task(ts, id, elf, ctx, size, pat, arg, o->sdk);
  if (rc) return E(static_cast<u32>(rc));
  rc = o->k->ops().task_start(ts, *id);
  if (rc) return E(static_cast<u32>(rc));
  o->k->wake();
  return 0;
}
u64 cellSpursCreateTask(Args& a) {
  // (taskset, u32* id, elf, context, size, lsPattern*, argument*)
  if (!a.ptr(0) || !a.ptr(1)) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  if (a.ptr(0) & 127) return E(CELL_SPURS_TASK_ERROR_ALIGN);
  auto o = spurs_of_taskset(a.ptr(0));
  if (!o) return E(CELL_SPURS_TASK_ERROR_STAT);
  u32 pat[4], arg[4], id = 0;
  if (a.ptr(5)) read_words(a.mem, a.ptr(5), pat);
  if (a.ptr(6)) read_words(a.mem, a.ptr(6), arg);
  const u64 rc = start_task(o, a.ptr(0), &id, a.u32_(2), a.u32_(3), a.u32_(4), a.ptr(5) ? pat : nullptr, a.ptr(6) ? arg : nullptr);
  if (rc == 0) a.mem.w32(a.ptr(1), id);
  return rc;
}
u64 cellSpursCreateTask2(Args& a) {
  // (taskset, u32* id, elf, argument*, attr2*)
  if (!a.ptr(0) || !a.ptr(1)) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  if (a.ptr(0) & 127) return E(CELL_SPURS_TASK_ERROR_ALIGN);
  auto o = spurs_of_taskset(a.ptr(0));
  if (!o) return E(CELL_SPURS_TASK_ERROR_STAT);
  u32 pat[4] = {}, arg[4] = {}, id = 0, ctx = 0, size = 0;
  if (a.ptr(3)) read_words(a.mem, a.ptr(3), arg);
  const ea_t at = a.ptr(4);
  if (at) {
    size = a.mem.r32(at + 4);
    ctx = a.mem.r32(at + 0xC);  // eaContext is a 64 bit field at +8
    read_words(a.mem, at + 0x10, pat);
  }
  const u64 rc = start_task(o, a.ptr(0), &id, a.u32_(2), ctx, size, ctx ? pat : nullptr, a.ptr(3) ? arg : nullptr);
  if (rc == 0) a.mem.w32(a.ptr(1), id);
  return rc;
}
// cellSpursCreateTask2WithBinInfo (taskset, u32* id, const CellSpursTaskBinInfo*, const CellSpursTaskArgument*, u64 eaContext, const char* name, ...):
// CellSpursTaskBinInfo { u64 eaElf; u32 sizeContext; u32 reserved; u8 lsPattern[16] }. [Roles read off the game's call site: the binary info is a
// static table of {elf, context size, pattern}, the fourth register holds the 16 byte argument, the fifth the context area (0 for a task that
// never yields), the sixth the task name.]
u64 cellSpursCreateTask2WithBinInfo(Args& a) {
  if (!a.ptr(0) || !a.ptr(1) || !a.ptr(2)) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  if (a.ptr(0) & 127) return E(CELL_SPURS_TASK_ERROR_ALIGN);
  auto o = spurs_of_taskset(a.ptr(0));
  if (!o) return E(CELL_SPURS_TASK_ERROR_STAT);
  const ea_t bi = a.ptr(2);
  u32 pat[4], arg[4] = {}, id = 0;
  read_words(a.mem, bi + 0x10, pat);
  if (a.ptr(3)) read_words(a.mem, a.ptr(3), arg);
  const u32 elf = a.mem.r32(bi + 4), size = a.mem.r32(bi + 8), ctx = a.u32_(4);
  const u64 rc = start_task(o, a.ptr(0), &id, elf, ctx, size, ctx ? pat : nullptr, a.ptr(3) ? arg : nullptr);
  if (rc == 0) a.mem.w32(a.ptr(1), id);
  return rc;
}
// cellSpursJoinTask2 / cellSpursTryJoinTask2 (taskset, task id, s32* exitCode)
u64 join_task2(Args& a, bool block) {
  if (!a.ptr(0)) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  if (a.ptr(0) & 127) return E(CELL_SPURS_TASK_ERROR_ALIGN);
  auto o = spurs_of_taskset(a.ptr(0));
  if (!o) return E(CELL_SPURS_TASK_ERROR_STAT);
  u32 code = 0;
  const s32 rc = o->k->wait_task_exit(a.ptr(0), a.u32_(1), block, &code, [] { return RT().kernel.shutting_down(); });
  if (rc == 0 && a.ptr(2)) a.mem.w32(a.ptr(2), code);
  return E(static_cast<u32>(rc));
}
u64 cellSpursJoinTask2(Args& a) { return join_task2(a, true); }
u64 cellSpursTryJoinTask2(Args& a) { return join_task2(a, false); }

u64 _cellSpursTaskAttributeInitialize(Args& a) {
  // (attr, revision, sdkVersion, elf, context*, argument*, ...)   [roles read off the game's call site: context* points at
  // { eaContext, sizeContext, lsPattern*, ... }, argument* at the 16 byte task argument]
  const ea_t p = a.ptr(0);
  if (!p) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  if (p & 7) return E(CELL_SPURS_TASK_ERROR_ALIGN);
  a.mem.fill(p, 0, 256);
  a.mem.w32(p, a.u32_(1));
  a.mem.w32(p + 4, a.u32_(2));
  a.mem.w32(p + 8, a.u32_(3));
  if (const ea_t c = a.ptr(4)) {
    a.mem.w32(p + 0x30, a.mem.r32(c));
    a.mem.w32(p + 0x34, a.mem.r32(c + 4));
    if (const ea_t lp = a.mem.r32(c + 8)) a.mem.write(p + 0x10, P(lp), 16);
  }
  if (a.ptr(5)) a.mem.write(p + 0x20, P(a.ptr(5)), 16);
  return 0;
}
u64 cellSpursCreateTaskWithAttribute(Args& a) {
  // (taskset, u32* id, attr*)
  if (!a.ptr(0) || !a.ptr(1) || !a.ptr(2)) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  if (a.ptr(0) & 127) return E(CELL_SPURS_TASK_ERROR_ALIGN);
  auto o = spurs_of_taskset(a.ptr(0));
  if (!o) return E(CELL_SPURS_TASK_ERROR_STAT);
  u32 pat[4], arg[4], id = 0;
  read_words(a.mem, a.ptr(2) + 0x10, pat);
  read_words(a.mem, a.ptr(2) + 0x20, arg);
  const u32 ctx = a.mem.r32(a.ptr(2) + 0x30), size = a.mem.r32(a.ptr(2) + 0x34);
  const u64 rc = start_task(o, a.ptr(0), &id, a.mem.r32(a.ptr(2) + 8), ctx, size, ctx ? pat : nullptr, arg);
  if (rc == 0) a.mem.w32(a.ptr(1), id);
  return rc;
}
u64 _cellSpursTaskAttribute2Initialize(Args& a) {
  const ea_t p = a.ptr(0);
  if (!p) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  a.mem.fill(p, 0, 256);
  a.mem.w32(p, a.u32_(1));
  return 0;
}
u64 cellSpursTaskGetContextSaveAreaSize(Args& a) {
  // (u32* size, lsPattern*)
  if (!a.ptr(0) || !a.ptr(1)) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  u32 pat[4];
  read_words(a.mem, a.ptr(1), pat);
  a.mem.w32(a.ptr(0), task_context_save_size(pat));
  return 0;
}

// ---- event flag (CellSpursEventFlag, 128 bytes; layout as libspurs) ----
enum : u32 { EF_events = 0, EF_pendingRecvSpu = 2, EF_ppuWaitMask = 4, EF_ppuWaitSlotMode = 6, EF_ppuPendingRecv = 7, EF_usedSlots = 8, EF_waitMode = 10, EF_spuPort = 12,
             EF_isIwl = 13, EF_direction = 14, EF_clearMode = 15, EF_waitMask = 16, EF_pendingEvents = 48, EF_waitingTask = 80, EF_waitingWkl = 96, EF_addr = 112,
             EF_portId = 120, EF_queueId = 124, kInvalidPort = 0xFF };
enum { DIR_SPU2SPU = 0, DIR_SPU2PPU = 1, DIR_PPU2SPU = 2, DIR_ANY2ANY = 3 };

u64 _cellSpursEventFlagInitialize(Args& a) {
  // (spurs, taskset, eventFlag, clearMode, direction)
  const ea_t spurs = a.ptr(0), ts = a.ptr(1), ef = a.ptr(2);
  if ((!ts && !spurs) || !ef) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  if ((spurs & 127) || (ts & 127) || (ef & 127)) return E(CELL_SPURS_TASK_ERROR_ALIGN);
  if (ts && a.mem.r32(ts + tsoff::wid) >= 32) return E(CELL_SPURS_TASK_ERROR_INVAL);
  if (a.u32_(4) > DIR_ANY2ANY || a.u32_(3) > 1) return E(CELL_SPURS_TASK_ERROR_INVAL);
  a.mem.fill(ef, 0, 128);
  P(ef)[EF_direction] = static_cast<u8>(a.u32_(4));
  P(ef)[EF_clearMode] = static_cast<u8>(a.u32_(3));
  P(ef)[EF_spuPort] = kInvalidPort;
  if (ts) a.mem.w64(ef + EF_addr, ts);
  else { P(ef)[EF_isIwl] = 1; a.mem.w64(ef + EF_addr, spurs); }
  return 0;
}
u64 cellSpursEventFlagClear(Args& a) {
  const ea_t ef = a.ptr(0);
  if (!ef) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  if (ef & 127) return E(CELL_SPURS_TASK_ERROR_ALIGN);
  EfGuard lk;
  wr16(ef + EF_events, rd16(ef + EF_events) & ~static_cast<u16>(a.u32_(1)));
  return 0;
}

std::shared_ptr<SpursObj> ef_spurs(ea_t ef) {
  const ea_t addr = static_cast<ea_t>(RT().mem.r64(ef + EF_addr));
  return P(ef)[EF_isIwl] == 1 ? find_spurs(addr) : spurs_of_taskset(addr);
}
u32 ef_taskset(ea_t ef, u32 wkl) {
  const ea_t addr = static_cast<ea_t>(RT().mem.r64(ef + EF_addr));
  if (P(ef)[EF_isIwl] != 1) return addr;
  auto o = find_spurs(addr);
  return o ? o->k->workload_taskset(wkl) : 0;
}

u64 port_send(u32 port_id) {
  auto p = RT().kernel.ports.get(port_id);
  if (!p) return E(CELL_ESRCH);
  auto q = p->queue_id ? RT().kernel.queues.get(p->queue_id) : nullptr;
  if (!q) return E(CELL_ENOTCONN);
  KEvent e;
  e.source = p->name ? p->name : (static_cast<u64>(1) << 32) | p->id;
  return static_cast<u64>(static_cast<s64>(q->send(e)));
}

u64 cellSpursEventFlagSet(Args& a) {
  const ea_t ef = a.ptr(0);
  const u16 bits = static_cast<u16>(a.u32_(1));
  if (!ef) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  if (ef & 127) return E(CELL_SPURS_TASK_ERROR_ALIGN);
  const u8 dir = P(ef)[EF_direction];
  // the PPU sets flags that SPU tasks wait on (the game's PPU2SPU flags); RPCS3 tests SPU2PPU here, which the game's own flag pairs contradict
  if (dir != DIR_PPU2SPU && dir != DIR_ANY2ANY) return E(CELL_SPURS_TASK_ERROR_PERM);
  bool send = false;
  u8 ppu_slot = 0;
  u16 ppu_events = 0, pending_recv = 0, pending_events[16] = {};
  {
    EfGuard lk;
    u16 events = rd16(ef + EF_events), spu_pending = rd16(ef + EF_pendingRecvSpu), ppu_mask = rd16(ef + EF_ppuWaitMask);
    u8 slot_mode = P(ef)[EF_ppuWaitSlotMode], ppu_pending = P(ef)[EF_ppuPendingRecv];
    u16 to_clear = 0;
    if (dir == DIR_ANY2ANY && ppu_mask) {
      const u16 relevant = (events | bits) & ppu_mask;
      if ((ppu_mask & ~relevant) == 0 || ((slot_mode & 0x0F) == 0 && relevant != 0)) {
        ppu_pending = 1; ppu_mask = 0; ppu_events = relevant; to_clear = relevant; ppu_slot = slot_mode >> 4; send = true;
      }
    }
    s32 i = 15, j = 0;
    u16 slots = rd16(ef + EF_usedSlots) & ~spu_pending;
    const u16 wait_mode = rd16(ef + EF_waitMode);
    while (slots) {
      if (slots & 1) {
        const u16 mask_i = rd16(ef + EF_waitMask + 2 * i);
        const u16 rel = (events | bits) & mask_i;
        if ((mask_i & ~rel) == 0 || (((wait_mode >> j) & 1) == 0 && rel != 0)) {
          to_clear |= rel;
          pending_recv |= static_cast<u16>(1u << j);
          pending_events[i] = rel;   // indexed like the wait mask and the task id (slot bit j <-> index 15 - j); RPCS3 fills [j] and reads [i]
        }
      }
      slots >>= 1; i--; j++;
    }
    events |= bits;
    spu_pending |= pending_recv;
    if (P(ef)[EF_clearMode] == 0) events &= ~to_clear;
    wr16(ef + EF_events, events); wr16(ef + EF_pendingRecvSpu, spu_pending); wr16(ef + EF_ppuWaitMask, ppu_mask);
    P(ef)[EF_ppuPendingRecv] = ppu_pending;
  }
  if (send) {
    wr16(ef + EF_pendingEvents + 2 * ppu_slot, ppu_events);
    const u64 rc = port_send(a.mem.r32(ef + EF_portId));
    if (rc) fatal("cellSpursEventFlagSet: sending the wake-up event to the PPU waiter failed (0x%llx)", static_cast<unsigned long long>(rc));
  }
  if (pending_recv) {
    auto o = ef_spurs(ef);
    for (s32 i = 0; i < 16; i++) {
      if (!(pending_recv & (0x8000 >> i))) continue;
      wr16(ef + EF_pendingEvents + 2 * i, pending_events[i]);
      const u32 ts = ef_taskset(ef, P(ef)[EF_waitingWkl + i]);
      bool wake = false;
      const s32 rc = o ? o->k->ops().send_signal(ts, P(ef)[EF_waitingTask + i], &wake) : static_cast<s32>(CELL_SPURS_TASK_ERROR_STAT);
      if (rc == static_cast<s32>(CELL_SPURS_TASK_ERROR_INVAL) || rc == static_cast<s32>(CELL_SPURS_TASK_ERROR_STAT)) return E(CELL_SPURS_TASK_ERROR_FATAL);
      if (rc) fatal("cellSpursEventFlagSet: signalling task %u failed (0x%08x)", static_cast<unsigned>(P(ef)[EF_waitingTask + i]), static_cast<unsigned>(rc));
      if (wake) o->k->wake();
    }
  }
  return 0;
}

u64 event_flag_wait(Args& a, u32 block) {
  const ea_t ef = a.ptr(0), maskp = a.ptr(1);
  const u32 mode = a.u32_(2);
  if (!ef || !maskp) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  if (ef & 127) return E(CELL_SPURS_TASK_ERROR_ALIGN);
  if (mode > 1) return E(CELL_SPURS_TASK_ERROR_INVAL);
  const u8 dir = P(ef)[EF_direction];
  if (dir != DIR_SPU2PPU && dir != DIR_ANY2ANY) return E(CELL_SPURS_TASK_ERROR_PERM);
  if (block && P(ef)[EF_spuPort] == kInvalidPort) return E(CELL_SPURS_TASK_ERROR_STAT);
  if (rd16(ef + EF_ppuWaitMask) || P(ef)[EF_ppuPendingRecv]) return E(CELL_SPURS_TASK_ERROR_BUSY);
  const u16 mask = rd16(maskp);
  bool recv = false;
  u16 received = 0;
  {
    EfGuard lk;
    u16 events = rd16(ef + EF_events);
    const u16 relevant = events & mask;
    if (dir == DIR_ANY2ANY) {
      u16 slots = rd16(ef + EF_usedSlots) & ~rd16(ef + EF_pendingRecvSpu);
      if (mode == 0) slots &= rd16(ef + EF_waitMode);
      for (s32 i = 15; slots; slots >>= 1, i--)
        if ((slots & 1) && (rd16(ef + EF_waitMask + 2 * i) & mask) && rd16(ef + EF_waitMask + 2 * i) != mask) return E(CELL_SPURS_TASK_ERROR_AGAIN);
    }
    if ((mask & ~relevant) == 0 || (mode == 0 && relevant)) {
      if (P(ef)[EF_clearMode] == 0) wr16(ef + EF_events, events & ~relevant);
      received = relevant;
    } else {
      if (!block) return E(CELL_SPURS_TASK_ERROR_BUSY);
      u8 slot_mode = 0;
      if (dir == DIR_ANY2ANY) {
        s32 i = 0;
        u16 used = rd16(ef + EF_usedSlots);
        while (used & 1) { used >>= 1; i++; }
        if (i == 16) return E(CELL_SPURS_TASK_ERROR_BUSY);
        slot_mode = static_cast<u8>((15 - i) << 4);
      }
      P(ef)[EF_ppuWaitSlotMode] = slot_mode | static_cast<u8>(mode);
      wr16(ef + EF_ppuWaitMask, mask);
      recv = true;
    }
  }
  if (recv) {
    auto q = RT().kernel.queues.get(a.mem.r32(ef + EF_queueId));
    if (!q) return E(CELL_SPURS_TASK_ERROR_STAT);
    KEvent ev;
    const s32 rc = q->receive(ev, 0);
    if (rc) fatal("cellSpursEventFlagWait: waiting on the event queue failed (0x%08x)", static_cast<unsigned>(rc));
    const u32 slot = dir == DIR_ANY2ANY ? (P(ef)[EF_ppuWaitSlotMode] >> 4) : 0;
    received = rd16(ef + EF_pendingEvents + 2 * slot);
    EfGuard lk;
    P(ef)[EF_ppuPendingRecv] = 0;
  }
  wr16(maskp, received);
  return 0;
}
u64 cellSpursEventFlagWait(Args& a) { return event_flag_wait(a, 1); }
u64 cellSpursEventFlagTryWait(Args& a) { return event_flag_wait(a, 0); }

// Creates the event queue of an event flag / queue and attaches it to a SPURS SPU port.
s32 create_attached_queue(const std::shared_ptr<SpursObj>& o, u32* queue_id, u8* port) {
  auto q = std::make_shared<KEventQueue>(8);
  const u32 id = RT().kernel.queues.add(q);
  const s32 rc = o->k->attach_event_queue(id, port, true);
  if (rc) { RT().kernel.queues.remove(id); q->kill(); return rc; }
  *queue_id = id;
  return 0;
}
void destroy_attached_queue(const std::shared_ptr<SpursObj>& o, u32 queue_id, u8 port) {
  o->k->detach_event_queue(port);
  if (auto q = RT().kernel.queues.remove(queue_id)) q->kill();
}

u64 cellSpursEventFlagAttachLv2EventQueue(Args& a) {
  const ea_t ef = a.ptr(0);
  if (!ef) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  if (ef & 127) return E(CELL_SPURS_TASK_ERROR_AGAIN);
  const u8 dir = P(ef)[EF_direction];
  if (dir != DIR_SPU2PPU && dir != DIR_ANY2ANY) return E(CELL_SPURS_TASK_ERROR_PERM);
  if (P(ef)[EF_spuPort] != kInvalidPort) return E(CELL_SPURS_TASK_ERROR_STAT);
  auto o = ef_spurs(ef);
  if (!o) return E(CELL_SPURS_TASK_ERROR_STAT);
  u32 qid = 0;
  u8 port = 0;
  s32 rc = create_attached_queue(o, &qid, &port);
  if (rc) return E((static_cast<u32>(rc) & 0x0FFF0000) == 0x00410000 ? static_cast<u32>(rc) : (0x80410900 | (static_cast<u32>(rc) & 0xFF)));
  if (dir == DIR_ANY2ANY) {
    auto p = std::make_shared<KEventPort>();
    p->queue_id = qid;
    const u32 pid = RT().kernel.ports.add(p);
    p->id = pid;
    a.mem.w32(ef + EF_portId, pid);
  }
  a.mem.w32(ef + EF_queueId, qid);
  P(ef)[EF_spuPort] = port;
  return 0;
}
u64 cellSpursEventFlagDetachLv2EventQueue(Args& a) {
  const ea_t ef = a.ptr(0);
  if (!ef) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  if (ef & 127) return E(CELL_SPURS_TASK_ERROR_AGAIN);
  const u8 dir = P(ef)[EF_direction];
  if (dir != DIR_SPU2PPU && dir != DIR_ANY2ANY) return E(CELL_SPURS_TASK_ERROR_PERM);
  if (P(ef)[EF_spuPort] == kInvalidPort) return E(CELL_SPURS_TASK_ERROR_STAT);
  if (rd16(ef + EF_ppuWaitMask) || P(ef)[EF_ppuPendingRecv]) return E(CELL_SPURS_TASK_ERROR_BUSY);
  auto o = ef_spurs(ef);
  const u8 port = P(ef)[EF_spuPort];
  P(ef)[EF_spuPort] = kInvalidPort;
  if (dir == DIR_ANY2ANY) RT().kernel.ports.remove(a.mem.r32(ef + EF_portId));
  if (o) destroy_attached_queue(o, a.mem.r32(ef + EF_queueId), port);
  return 0;
}
u64 cellSpursEventFlagGetDirection(Args& a) {
  if (!a.ptr(0) || !a.ptr(1)) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  a.mem.w32(a.ptr(1), P(a.ptr(0))[EF_direction]);
  return 0;
}
u64 cellSpursEventFlagGetClearMode(Args& a) {
  if (!a.ptr(0) || !a.ptr(1)) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  a.mem.w32(a.ptr(1), P(a.ptr(0))[EF_clearMode]);
  return 0;
}

// ---- CellSpursQueue / CellSpursLFQueue: the PPU side object is created and its event queue attached; the content layout the SPU side library
// reads is unknown, so the first push stops with a message (see docs/SPU.md). ----

u64 queue_init(Args& a, const char* who) {
  // (taskset or spurs, queue, buffer, size, depth, direction)
  // bit 0 of the first argument tells a SPURS instance (1) from a taskset (0)
  const ea_t owner = a.ptr(0) & ~1u, q = a.ptr(1);
  if (!owner || !q) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  if (((owner & 126)) || (q & 127)) return E(CELL_SPURS_TASK_ERROR_ALIGN);
  (void)who;
  a.mem.fill(q, 0, 128);
  std::lock_guard<std::mutex> lk(g_m);
  QueueObj o;
  o.owner = owner;
  g_queues[q] = o;
  return 0;
}
std::shared_ptr<SpursObj> queue_spurs(u32 owner) {
  if (auto o = find_spurs(owner)) return o;
  return spurs_of_taskset(owner);
}
u64 queue_attach(Args& a) {
  const ea_t q = a.ptr(0);
  if (!q) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  QueueObj rec;
  {
    std::lock_guard<std::mutex> lk(g_m);
    auto it = g_queues.find(q);
    if (it == g_queues.end()) return E(CELL_SPURS_TASK_ERROR_STAT);
    if (it->second.attached) return E(CELL_SPURS_TASK_ERROR_STAT);
    rec = it->second;
  }
  auto o = queue_spurs(rec.owner);
  if (!o) return E(CELL_SPURS_TASK_ERROR_STAT);
  const s32 rc = create_attached_queue(o, &rec.queue_id, &rec.port);
  if (rc) return E(static_cast<u32>(rc));
  rec.attached = true;
  // CellSyncLFQueue: m_bs[0] = SPU port of the attached event queue, m_eq_id = its lv2 id (the CellSpursQueue keeps its own copy)
  if (rec.lf) {
    a.mem.w8(q + 0x20, rec.port);
    a.mem.w32(q + 0x7C, rec.queue_id);
  }
  else a.mem.w32(q + 0x18, rec.port);   // CellSpursQueue: the SPU side throws its events to this port
  std::lock_guard<std::mutex> lk(g_m);
  g_queues[q] = rec;
  return 0;
}
u64 queue_detach(Args& a) {
  const ea_t q = a.ptr(0);
  QueueObj rec;
  {
    std::lock_guard<std::mutex> lk(g_m);
    auto it = g_queues.find(q);
    if (it == g_queues.end() || !it->second.attached) return E(CELL_SPURS_TASK_ERROR_STAT);
    rec = it->second;
    it->second.attached = false;
  }
  if (auto o = queue_spurs(rec.owner)) destroy_attached_queue(o, rec.queue_id, rec.port);
  if (!rec.lf) a.mem.w32(q + 0x18, 0xFFFFFFFFu);
  return 0;
}
// ---- CellSpursQueue (128 bytes). The layout is the one the SPU side queue code of the game's task images reads and writes (found by running that
// code on hand built queues): +0 pop counter, +4 push counter (both run through [0, 2 * depth) and wrap to 0; the value is stored bitwise inverted while a pop / push is
// in progress), +8 entry size, +12 depth, +0x10 u64 buffer, +0x18 SPU port of the attached event queue (0xFFFFFFFF: none), +0x1C direction,
// +0x20 waiting poppers {count, task ids[15]}, +0x30 waiting pushers, +0x40 / +0x50 the matching secondary lists, +0x60 u64 taskset whose tasks are signalled (the SPU
// side halts when it is 0). An SPU pop begins by flagging +0 (~n), copies the entry at (n mod depth) * size, and ends by storing n + 1. ----
u64 _cellSpursQueueInitialize(Args& a) {
  // (spurs, taskset, queue, buffer, size, depth, direction): the owner is the taskset (spurs is null for a task queue)
  const ea_t ts = a.ptr(1), q = a.ptr(2), buffer = a.ptr(3);
  const u32 size = a.u32_(4), depth = a.u32_(5), dir = a.u32_(6);
  if (!ts || !q) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  if ((ts & 127) || (q & 127)) return E(CELL_SPURS_TASK_ERROR_ALIGN);
  if (!buffer && size) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  if (size > 0x4000 || (size & 15) || !depth || depth > 0x7FFF || dir > 3) return E(CELL_SPURS_TASK_ERROR_INVAL);
  if (buffer & 15) return E(CELL_SPURS_TASK_ERROR_ALIGN);
  a.mem.fill(q, 0, 128);
  a.mem.w32(q + 8, size);
  a.mem.w32(q + 12, depth);
  a.mem.w64(q + 0x10, buffer);
  a.mem.w32(q + 0x18, 0xFFFFFFFFu);
  a.mem.w32(q + 0x1C, dir);
  a.mem.w64(q + 0x60, ts);   // the SPU side signals the waiting tasks of this taskset (a null EA there makes its signal call fail)
  std::lock_guard<std::mutex> lk(g_m);
  QueueObj o;
  o.owner = ts;
  g_queues[q] = o;
  return 0;
}
u64 _cellSpursLFQueueInitialize(Args& a) {
  // (spurs | 1 or taskset, queue, buffer, size, depth, direction): CellSyncLFQueue (128 bytes, layout as cellSync) with the owner as signal address
  const u64 rc = queue_init(a, "lfqueue");
  if (rc) return rc;
  {
    std::lock_guard<std::mutex> lk(g_m);
    g_queues[a.ptr(1)].lf = true;
  }
  const ea_t q = a.ptr(1), buffer = a.ptr(2);
  const u32 size = a.u32_(3), depth = a.u32_(4), dir = a.u32_(5);
  if (!buffer && size) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  if (size > 0x4000 || (size & 15) || !depth || depth > 0x7FFF || dir > 3) return E(CELL_SPURS_TASK_ERROR_INVAL);
  if (buffer & 15) return E(CELL_SPURS_TASK_ERROR_ALIGN);
  Memory& m = a.mem;
  m.w32(q + 0x10, size);
  m.w32(q + 0x14, depth);
  m.w64(q + 0x18, dir == 3 ? (static_cast<u64>(buffer) | 1) : buffer);
  m.w32(q + 0x24, dir);
  m.w64(q + 0x70, a.ptr(0));  // eaSignal: the SPURS instance (bit 0) or taskset that is signalled when a waiting popper can proceed
  if (dir == 3) {
    m.w8(q + 0x20, 0xFF); m.w8(q + 0x21, 0xFF);
    m.w32(q + 0x28, 0xFFFFFFFF);
    m.w16(q + 0x30, 0xFFFF);
    m.w16(q + 0x50, 0xFFFF);
  } else {
    for (int i = 0; i < 4; i++) m.w8(q + 0x20 + i, 0xFF);
  }
  return 0;
}
u64 cellSpursQueueAttachLv2EventQueue(Args& a) { return queue_attach(a); }
u64 cellSpursLFQueueAttachLv2EventQueue(Args& a) { return queue_attach(a); }
u64 cellSpursLFQueueDetachLv2EventQueue(Args& a) { return queue_detach(a); }
// Common part of the PPU side queue operations: finds the queue (a CellSpursQueue, not an LFQueue) and its owning taskset.
bool spurs_queue_of(Args& a, ea_t q, u32* owner) {
  std::lock_guard<std::mutex> lk(g_m);
  auto it = g_queues.find(q);
  if (it == g_queues.end() || it->second.lf) return false;
  *owner = it->second.owner;
  return true;
}
void queue_wake(u32 owner, u32 waiter) {
  if (waiter == 0xFFFFFFFFu) return;
  auto o = queue_spurs(owner);
  if (!o) return;
  bool wake = false;
  const s32 rc = o->k->ops().send_signal(owner, waiter, &wake);
  if (rc && rc != static_cast<s32>(CELL_SPURS_TASK_ERROR_SRCH)) fatal("CellSpursQueue: signalling task %u of taskset 0x%08x failed (0x%08x)", waiter, owner, static_cast<unsigned>(rc));
  if (wake) o->k->wake();
}
u64 spurs_queue_xfer(Args& a, bool push) {
  // (queue, entry*, blocking): push copies the guest entry into the queue, pop copies the oldest entry out
  const ea_t q = a.ptr(0), entry = a.ptr(1);
  const bool blocking = a.u32_(2) != 0;
  if (!q || !entry) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  if (q & 127) return E(CELL_SPURS_TASK_ERROR_ALIGN);
  u32 owner;
  if (!spurs_queue_of(a, q, &owner)) return E(CELL_SPURS_TASK_ERROR_STAT);
  const u64 buffer = a.mem.r64(q + 0x10);
  for (;;) {
    u32 waiter;
    const s32 rc = push ? spu::spurs_queue::push(P(q), P(static_cast<ea_t>(buffer)), P(entry), &waiter) : spu::spurs_queue::pop(P(q), P(static_cast<ea_t>(buffer)), P(entry), &waiter);
    if (rc == static_cast<s32>(CELL_SPURS_TASK_ERROR_AGAIN) && blocking) {   // full / empty: wait for the SPU side (the attached event queue is not needed to poll)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      continue;
    }
    if (rc) return E(static_cast<u32>(rc));
    queue_wake(owner, waiter);
    return 0;
  }
}
u64 cellSpursQueuePushBody(Args& a) { return spurs_queue_xfer(a, true); }
u64 cellSpursQueuePopBody(Args& a) { return spurs_queue_xfer(a, false); }
// (queue) -> value or error; signatures of the following are inferred from the SDK naming (cellSync analogues)
u64 cellSpursQueueSize(Args& a) {
  u32 owner;
  if (!a.ptr(0)) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  if (a.ptr(0) & 127) return E(CELL_SPURS_TASK_ERROR_ALIGN);
  if (!spurs_queue_of(a, a.ptr(0), &owner)) return E(CELL_SPURS_TASK_ERROR_STAT);
  return spu::spurs_queue::size(P(a.ptr(0)));
}
u64 cellSpursQueueDepth(Args& a) {
  u32 owner;
  if (!a.ptr(0)) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  if (a.ptr(0) & 127) return E(CELL_SPURS_TASK_ERROR_ALIGN);
  if (!spurs_queue_of(a, a.ptr(0), &owner)) return E(CELL_SPURS_TASK_ERROR_STAT);
  return a.mem.r32(a.ptr(0) + 12);
}
u64 cellSpursQueueGetEntrySize(Args& a) {
  u32 owner;
  if (!a.ptr(0)) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  if (a.ptr(0) & 127) return E(CELL_SPURS_TASK_ERROR_ALIGN);
  if (!spurs_queue_of(a, a.ptr(0), &owner)) return E(CELL_SPURS_TASK_ERROR_STAT);
  return a.mem.r32(a.ptr(0) + 8);
}
u64 cellSpursQueueGetDirection(Args& a) {   // (queue, u32* direction)
  u32 owner;
  if (!a.ptr(0) || !a.ptr(1)) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  if (a.ptr(0) & 127) return E(CELL_SPURS_TASK_ERROR_ALIGN);
  if (!spurs_queue_of(a, a.ptr(0), &owner)) return E(CELL_SPURS_TASK_ERROR_STAT);
  a.mem.w32(a.ptr(1), a.mem.r32(a.ptr(0) + 0x1C));
  return 0;
}
u64 cellSpursQueueGetTasksetAddress(Args& a) {   // (queue, taskset**)
  u32 owner;
  if (!a.ptr(0) || !a.ptr(1)) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  if (a.ptr(0) & 127) return E(CELL_SPURS_TASK_ERROR_ALIGN);
  if (!spurs_queue_of(a, a.ptr(0), &owner)) return E(CELL_SPURS_TASK_ERROR_STAT);
  a.mem.w32(a.ptr(1), owner);
  return 0;
}
u64 cellSpursQueueClear(Args& a) {
  u32 owner;
  if (!a.ptr(0)) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  if (a.ptr(0) & 127) return E(CELL_SPURS_TASK_ERROR_ALIGN);
  if (!spurs_queue_of(a, a.ptr(0), &owner)) return E(CELL_SPURS_TASK_ERROR_STAT);
  return E(static_cast<u32>(spu::spurs_queue::clear(P(a.ptr(0)))));
}
u64 cellSpursQueueDetachLv2EventQueue(Args& a) { return queue_detach(a); }

// ---- CellSyncLFQueue push (the layout cellSync documents, as used by cellSpursLFQueue; ANY2ANY keeps the "waiting poppers" pack in halfword 3 of
// the first quadword instead of the word at +0x30 -- derived from the SPU side pop code of the game's task image, see docs/SPU.md) ----
// +0x00 pop1 {h1 completed, h2 completion mask, h3 flag / waiting pack (ANY2ANY), h4 allocated}, +0x08 push1 {h5 completed, h6 mask, h7, h8 allocated},
// +0x10 size, +0x14 depth, +0x18 buffer (u64, bit 0 set for ANY2ANY), +0x24 direction, +0x30 push2 pack, +0x32 hs1[15], +0x70 eaSignal.
enum : u32 { kLfAny2Any = 3, kLfPpu2Spu = 2 };
int clz16(u32 v) { int n = 0; for (u32 m = 0x8000; m && !(v & m); m >>= 1) n++; return n; }

// Completes the push of slot `pos`; returns the id of the popper to signal (or -1) in *waiter.
s32 lf_complete_push(Memory& m, ea_t q, s32 pos, u32* waiter) {
  const s32 depth = static_cast<s32>(m.r32(q + 0x14));
  const bool any = m.r32(q + 0x24) == kLfAny2Any;
  const ea_t pack_ea = any ? q + 4 : q + 0x30;
  s32 h5 = m.r16(q + 8);
  const u32 h6 = m.r16(q + 0xA);
  s32 var1 = pos - h5;
  if (var1 < 0) var1 += depth * 2;
  s32 var2 = static_cast<s16>(m.r16(q + 6)) - m.r16(q + 0);
  if (var2 < 0) var2 += depth * 2;
  s32 var9_ = 15 - var1;
  var9_ = (var9_ & 0x30) ? 0 : (1 << var9_);
  const s32 var9 = clz16(static_cast<u16>(~(var9_ | h6)));
  s32 var5 = h6 | var9_;
  var5 = (var9 & 0x30) ? 0 : (var5 << var9);
  s32 var3 = h5 + var9;
  if (var3 >= depth * 2) var3 -= depth * 2;
  u16 pack = m.r16(pack_ea);
  s32 var4 = ((pack >> 10) & 0x1f) - ((pack >> 5) & 0x1f);
  if (var4 < 0) var4 += 0x1e;
  u32 var6 = 0xFFFFFFFFu;
  if (var2 + var4 <= 15 && ((pack >> 10) & 0x1f) != (pack & 0x1f)) {
    s32 var11 = (pack >> 10) & 0x1f;
    if (var11 >= 15) var11 -= 15;
    u16 var12 = (pack >> 10) & 0x1f;
    var12 = var12 == 0x1d ? 0 : static_cast<u16>((var12 + 1) << 10);
    pack = static_cast<u16>((pack & 0x83ff) | var12);
    var6 = m.r16(q + 0x32 + 2 * var11);
  }
  if (var2 + var4 >= 16) return static_cast<s32>(CELL_SPURS_TASK_ERROR_FATAL);
  m.w16(pack_ea, pack);
  m.w16(q + 8, static_cast<u16>(var3));
  m.w16(q + 0xA, static_cast<u16>(var5));
  *waiter = var6;
  return 0;
}

u64 _cellSpursLFQueuePushBody(Args& a) {
  // (queue, buffer, isBlocking)
  const ea_t q = a.ptr(0), buf = a.ptr(1);
  const u32 blocking = a.u32_(2);
  if (!q || !buf) return E(CELL_SPURS_TASK_ERROR_NULL_POINTER);
  if ((q & 127) || (buf & 15)) return E(CELL_SPURS_TASK_ERROR_ALIGN);
  Memory& m = a.mem;
  const u32 dir = m.r32(q + 0x24);
  if (dir != kLfAny2Any && dir != kLfPpu2Spu) return E(CELL_SPURS_TASK_ERROR_PERM);
  u32 waiter = 0xFFFFFFFFu;
  u32 signal_ea = 0;
  for (;;) {
    {
      std::lock_guard<std::mutex> lk(reservation_mutex());
      const s32 depth = static_cast<s32>(m.r32(q + 0x14));
      s32 free_slots = static_cast<s16>(m.r16(q + 0xE)) - m.r16(q + 0);
      if (free_slots < 0) free_slots += depth * 2;
      if (free_slots < depth) {
        const s32 pos = static_cast<s16>(m.r16(q + 0xE));
        m.w16(q + 0xE, static_cast<u16>(pos + 1 >= depth * 2 ? 0 : pos + 1));
        const u32 size = m.r32(q + 0x10);
        const ea_t slot = static_cast<ea_t>((m.r64(q + 0x18) & ~1ull) + static_cast<u64>(size) * (pos >= depth ? pos - depth : pos));
        std::memcpy(P(slot), P(buf), size);
        if (std::getenv("PS3RT_SPU_TRACE")) {
          std::fprintf(stderr, "[spurs] LFQueue push pos %d slot 0x%08x entry:", pos, slot);
          for (u32 i = 0; i < size && i < 64; i += 4) std::fprintf(stderr, " %08x", m.r32(buf + i));
          std::fprintf(stderr, "\n");
        }
        const s32 rc = lf_complete_push(m, q, pos, &waiter);
        if (rc) return E(static_cast<u32>(rc));
        signal_ea = static_cast<u32>(m.r64(q + 0x70));
        break;
      }
      if (!blocking) return E(CELL_SPURS_TASK_ERROR_AGAIN);
    }
    host_sleep(std::chrono::microseconds(200));
  }
  if (waiter != 0xFFFFFFFFu) {
    // wake the popper that registered with `waiter` (a task id of the taskset, or an id of the SPURS instance for bit 0 set)
    std::shared_ptr<SpursObj> o;
    u32 ts = 0;
    if (signal_ea & 1) {
      // owner is a SPURS instance: the waiter id is a task id; the taskset is the one of the instance's workloads that has that task waiting
      o = find_spurs(signal_ea & ~1u);
      if (!o) return E(CELL_SPURS_TASK_ERROR_STAT);
      u32 found = 0;
      int n = 0;
      for (u32 w = 0; w < kSpursMaxWorkload; w++) {
        const u32 cand = o->k->workload_taskset(w);
        if (!cand || waiter >= kSpursMaxTask) continue;
        const u32 bit = 0x80000000u >> (waiter & 31);
        if (!(m.r32(cand + tsoff::enabled + 4 * (waiter >> 5)) & bit)) continue;
        // the task that waits on this queue was given the queue address in its argument
        const ea_t args = cand + tsoff::task_info + waiter * tsoff::task_info_size;
        bool has = false;
        for (int i = 0; i < 4; i++) has |= m.r32(args + 4 * i) == q;
        if (has) { found = cand; n++; }
      }
      if (n != 1)
        fatal("cellSpurs::_cellSpursLFQueuePushBody: a popper (id 0x%x) waits on a queue owned by SPURS instance 0x%08x and %d tasksets have such a task with the "
              "queue address in its argument (docs/SPU.md)", waiter, signal_ea & ~1u, n);
      ts = found;
    } else {
      ts = signal_ea;
      o = spurs_of_taskset(ts);
    }
    bool wake = false;
    const s32 rc = o ? o->k->ops().send_signal(ts, waiter, &wake) : static_cast<s32>(CELL_SPURS_TASK_ERROR_STAT);
    if (std::getenv("PS3RT_SPU_TRACE")) std::fprintf(stderr, "[spurs] LFQueue push: signal task %u of taskset 0x%08x rc 0x%x wake %d\n", waiter, ts, static_cast<u32>(rc), wake);
    if (rc) return E(static_cast<u32>(rc));
    if (wake) o->k->wake();
  }
  return 0;
}

// ---- cellSpursJq ----
// Job queues are host side: a FIFO of job descriptors run by the SPUs of the job queue's SPURS workload (SpursKernel::run_jobs). The PPU visible
// parts (CellSpursJobQueue / Port2 memory) are opaque to the game, so they are not written; what the game observes is the effect of the jobs
// (their DMA, atomics and completion records) and the return of Sync/Join. The layout of the job descriptor is described in docs/SPU.md.

struct JqObj {
  std::shared_ptr<SpursJobQueue> q;
  std::shared_ptr<SpursObj> spurs;
  u32 wid = 0;
};
std::map<u32, JqObj> g_jqs;        // CellSpursJobQueue ea
std::map<u32, u32> g_jq_ports;     // Port2 ea -> job queue ea

std::mutex g_jqm;
bool jq_find(u32 port, JqObj* out) {
  std::lock_guard<std::mutex> lk(g_jqm);
  auto p = g_jq_ports.find(port);
  if (p == g_jq_ports.end()) return false;
  auto j = g_jqs.find(p->second);
  if (j == g_jqs.end()) return false;
  *out = j->second;
  return true;
}

u64 cellSpursJobQueueAttributeInitialize(Args&) { return 0; }
u64 _cellSpursCreateJobQueueWithJobDescriptorPool(Args& a) {
  // (revision, sdkVersion, spurs, jobQueue, attr, descriptor pool, ...)
  auto o = find_spurs(a.ptr(2));
  const u32 jq = a.ptr(3);
  if (!o) return E(CELL_SPURS_CORE_ERROR_STAT);
  if (!jq || (jq & 127)) return E(CELL_SPURS_CORE_ERROR_ALIGN);
  JqObj j;
  j.q = std::make_shared<SpursJobQueue>();
  j.spurs = o;
  u8 prio[8];
  for (auto& x : prio) x = 1;
  // one job at a time keeps the order jobs were pushed in
  const s32 rc = o->k->add_jobqueue_workload(j.q, prio, 1, 1, "jobqueue", &j.wid);
  if (rc) return E(static_cast<u32>(rc));
  o->k->wake();
  std::lock_guard<std::mutex> lk(g_jqm);
  g_jqs[jq] = j;
  return 0;
}
u64 cellSpursJobQueuePort2Create(Args& a) {
  // (port2, jobQueue)
  std::lock_guard<std::mutex> lk(g_jqm);
  if (!g_jqs.count(a.ptr(1))) return E(CELL_SPURS_CORE_ERROR_STAT);
  g_jq_ports[a.ptr(0)] = a.ptr(1);
  return 0;
}
u64 cellSpursJobQueuePort2Sync(Args& a) {
  JqObj j;
  if (!jq_find(a.ptr(0), &j)) return E(CELL_SPURS_CORE_ERROR_STAT);
  j.q->wait_idle(a.ptr(0));
  return 0;
}
u64 cellSpursJobQueuePort2Destroy(Args& a) {
  JqObj j;
  if (!jq_find(a.ptr(0), &j)) return E(CELL_SPURS_CORE_ERROR_STAT);
  j.q->wait_idle(a.ptr(0));
  std::lock_guard<std::mutex> lk(g_jqm);
  g_jq_ports.erase(a.ptr(0));
  return 0;
}
u64 cellSpursShutdownJobQueue(Args& a) {
  JqObj j;
  {
    std::lock_guard<std::mutex> lk(g_jqm);
    auto it = g_jqs.find(a.ptr(0));
    if (it == g_jqs.end()) return E(CELL_SPURS_CORE_ERROR_STAT);
    j = it->second;
  }
  const s32 rc = j.spurs->k->shutdown_workload(j.wid);
  return E(rc == 0 || rc == static_cast<s32>(CELL_SPURS_POLICY_MODULE_ERROR_STAT) ? 0u : static_cast<u32>(rc));
}
u64 cellSpursJoinJobQueue(Args& a) {
  JqObj j;
  {
    std::lock_guard<std::mutex> lk(g_jqm);
    auto it = g_jqs.find(a.ptr(0));
    if (it == g_jqs.end()) return E(CELL_SPURS_CORE_ERROR_STAT);
    j = it->second;
  }
  j.q->wait_idle(0);
  const s32 rc = j.spurs->k->wait_workload_shutdown(j.wid);
  if (rc && rc != static_cast<s32>(CELL_SPURS_POLICY_MODULE_ERROR_SRCH)) return E(static_cast<u32>(rc));
  std::lock_guard<std::mutex> lk(g_jqm);
  g_jqs.erase(a.ptr(0));
  return 0;
}
u64 jq_push(Args& a, bool copy) {
  // (port2, job descriptor, size of the descriptor, ...)
  // Bring-up switch for graphics work only: PS3RT_SPURS_DROP_JQ_JOBS=1 accepts the job and never runs it (the job's work does not happen).
  static const bool drop = std::getenv("PS3RT_SPURS_DROP_JQ_JOBS") != nullptr;
  if (drop) return 0;
  JqObj j;
  if (!jq_find(a.ptr(0), &j)) return E(CELL_SPURS_CORE_ERROR_STAT);
  const u32 ea = a.ptr(1), size = a.u32_(2);
  if (!ea || size < 0x30 || !a.mem.is_mapped(ea, size)) return E(CELL_SPURS_CORE_ERROR_INVAL);
  SpursJob job;
  job.port = a.ptr(0);
  job.size = size;
  if (copy) job.copy.assign(P(ea), P(ea) + size);
  else job.ea = ea;
  j.q->push(std::move(job));
  j.spurs->k->wake();
  return 0;
}
u64 _cellSpursJobQueuePort2PushJobBody(Args& a) { return jq_push(a, false); }
u64 _cellSpursJobQueuePort2CopyPushJobBody(Args& a) { return jq_push(a, true); }

}  // namespace

void shutdown_spurs() {
  std::map<u32, std::shared_ptr<SpursObj>> dead;
  {
    std::lock_guard<std::mutex> lk(g_m);
    dead.swap(g_spurs);
    g_queues.clear();
  }
  dead.clear();  // joins the kernel threads
}

void register_lib_spurs(Runtime& r) {
  Hle& h = r.hle;
  const char* S = "cellSpurs";
  HLE_ADD(h, S, cellSpursInitialize);
  HLE_ADD(h, S, cellSpursInitializeWithAttribute);
  HLE_ADD(h, S, cellSpursInitializeWithAttribute2);
  HLE_ADD(h, S, cellSpursFinalize);
  HLE_ADD(h, S, _cellSpursAttributeInitialize);
  HLE_ADD(h, S, cellSpursAttributeSetNamePrefix);
  HLE_ADD(h, S, cellSpursAttributeSetSpuThreadGroupType);
  HLE_ADD(h, S, cellSpursAttributeSetMemoryContainerForSpuThread);
  HLE_ADD(h, S, cellSpursAttributeEnableSpuPrintfIfAvailable);
  HLE_ADD(h, S, cellSpursGetInfo);
  HLE_ADD(h, S, cellSpursSetPriorities);
  HLE_ADD(h, S, cellSpursAttachLv2EventQueue);
  HLE_ADD(h, S, cellSpursDetachLv2EventQueue);
  HLE_ADD(h, S, cellSpursGetSpuGuid);
  HLE_ADD(h, S, _cellSpursTasksetAttributeInitialize);
  HLE_ADD(h, S, _cellSpursTasksetAttribute2Initialize);
  HLE_ADD(h, S, cellSpursTasksetAttributeSetName);
  HLE_ADD(h, S, cellSpursCreateTaskset);
  HLE_ADD(h, S, cellSpursCreateTasksetWithAttribute);
  HLE_ADD(h, S, cellSpursCreateTaskset2);
  HLE_ADD(h, S, cellSpursShutdownTaskset);
  HLE_ADD(h, S, cellSpursJoinTaskset);
  HLE_ADD(h, S, cellSpursCreateTask);
  HLE_ADD(h, S, cellSpursCreateTask2);
  HLE_ADD(h, S, cellSpursCreateTask2WithBinInfo);
  HLE_ADD(h, S, cellSpursJoinTask2);
  HLE_ADD(h, S, cellSpursTryJoinTask2);
  HLE_ADD(h, S, cellSpursDestroyTaskset2);
  HLE_ADD(h, S, cellSpursCreateTaskWithAttribute);
  HLE_ADD(h, S, _cellSpursTaskAttributeInitialize);
  HLE_ADD(h, S, _cellSpursTaskAttribute2Initialize);
  HLE_ADD(h, S, cellSpursTaskGetContextSaveAreaSize);
  HLE_ADD(h, S, _cellSpursEventFlagInitialize);
  HLE_ADD(h, S, cellSpursEventFlagClear);
  HLE_ADD(h, S, cellSpursEventFlagSet);
  HLE_ADD(h, S, cellSpursEventFlagWait);
  HLE_ADD(h, S, cellSpursEventFlagTryWait);
  HLE_ADD(h, S, cellSpursEventFlagAttachLv2EventQueue);
  HLE_ADD(h, S, cellSpursEventFlagDetachLv2EventQueue);
  HLE_ADD(h, S, cellSpursEventFlagGetDirection);
  HLE_ADD(h, S, cellSpursEventFlagGetClearMode);
  HLE_ADD(h, S, _cellSpursQueueInitialize);
  HLE_ADD(h, S, cellSpursQueueAttachLv2EventQueue);
  HLE_ADD(h, S, cellSpursQueuePushBody);
  HLE_ADD(h, S, cellSpursQueuePopBody);
  HLE_ADD(h, S, cellSpursQueueSize);
  HLE_ADD(h, S, cellSpursQueueDepth);
  HLE_ADD(h, S, cellSpursQueueGetEntrySize);
  HLE_ADD(h, S, cellSpursQueueGetDirection);
  HLE_ADD(h, S, cellSpursQueueGetTasksetAddress);
  HLE_ADD(h, S, cellSpursQueueClear);
  HLE_ADD(h, S, cellSpursQueueDetachLv2EventQueue);
  HLE_ADD(h, S, _cellSpursLFQueueInitialize);
  HLE_ADD(h, S, _cellSpursLFQueuePushBody);
  HLE_ADD(h, S, cellSpursLFQueueAttachLv2EventQueue);
  HLE_ADD(h, S, cellSpursLFQueueDetachLv2EventQueue);
  const char* J = "cellSpursJq";
  HLE_ADD(h, J, cellSpursJobQueueAttributeInitialize);
  HLE_ADD(h, J, _cellSpursCreateJobQueueWithJobDescriptorPool);
  HLE_ADD(h, J, cellSpursJobQueuePort2Create);
  HLE_ADD(h, J, cellSpursJobQueuePort2Destroy);
  HLE_ADD(h, J, cellSpursJobQueuePort2Sync);
  HLE_ADD(h, J, cellSpursShutdownJobQueue);
  HLE_ADD(h, J, cellSpursJoinJobQueue);
  HLE_ADD(h, J, _cellSpursJobQueuePort2PushJobBody);
  HLE_ADD(h, J, _cellSpursJobQueuePort2CopyPushJobBody);
}

}  // namespace ps3rt
