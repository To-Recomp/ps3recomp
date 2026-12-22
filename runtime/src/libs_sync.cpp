// cellSync (mutex, queue; the other primitives abort), cellSpurs / cellSpursJq and the codec libraries (abort until their agents).
#include "ps3rt/spu.hpp"
#include <thread>

#include "libs.hpp"

namespace ps3rt {
namespace {

constexpr u32 CELL_SYNC_ERROR_INVAL = 0x80410102, CELL_SYNC_ERROR_BUSY = 0x8041010A, CELL_SYNC_ERROR_ALIGN = 0x80410110,
              CELL_SYNC_ERROR_NULL_POINTER = 0x80410111, CELL_SYNC_ERROR_STAT = 0x8041010F;

// The sync objects live in guest memory and are shared by guest threads: every operation takes one host lock. The layouts are the
// SDK's for the mutex (u16 release count, u16 acquire count); the queue is ps3rt's own (only the library itself looks inside it):
// +0 head, +4 count, +8 element size, +12 depth, +16 buffer.
std::mutex g_sync;

// ---- mutex ----

u64 cellSyncMutexInitialize(Args& a) {
  const ea_t m = a.ptr(0);
  if (!m) return R(CELL_SYNC_ERROR_NULL_POINTER);
  if (m & 3) return R(CELL_SYNC_ERROR_ALIGN);
  std::lock_guard<std::mutex> lk(g_sync);
  a.mem.w32(m, 0);
  return R(CELL_OK);
}

u64 cellSyncMutexTryLock(Args& a) {
  const ea_t m = a.ptr(0);
  if (!m) return R(CELL_SYNC_ERROR_NULL_POINTER);
  if (m & 3) return R(CELL_SYNC_ERROR_ALIGN);
  std::lock_guard<std::mutex> lk(g_sync);
  const u16 rel = a.mem.r16(m), acq = a.mem.r16(m + 2);
  if (rel != acq) return R(CELL_SYNC_ERROR_BUSY);
  a.mem.w16(m + 2, static_cast<u16>(acq + 1));
  return R(CELL_OK);
}

u64 cellSyncMutexLock(Args& a) {
  const ea_t m = a.ptr(0);
  if (!m) return R(CELL_SYNC_ERROR_NULL_POINTER);
  if (m & 3) return R(CELL_SYNC_ERROR_ALIGN);
  u16 ticket;
  {
    std::lock_guard<std::mutex> lk(g_sync);
    ticket = a.mem.r16(m + 2);
    a.mem.w16(m + 2, static_cast<u16>(ticket + 1));
  }
  for (;;) {
    {
      std::lock_guard<std::mutex> lk(g_sync);
      if (a.mem.r16(m) == ticket) return R(CELL_OK);
    }
    std::this_thread::yield();
  }
}

u64 cellSyncMutexUnlock(Args& a) {
  const ea_t m = a.ptr(0);
  if (!m) return R(CELL_SYNC_ERROR_NULL_POINTER);
  if (m & 3) return R(CELL_SYNC_ERROR_ALIGN);
  std::lock_guard<std::mutex> lk(g_sync);
  a.mem.w16(m, static_cast<u16>(a.mem.r16(m) + 1));
  return R(CELL_OK);
}

// ---- queue ----
// CellSyncQueue in its real layout (the SPU side of cellSync, SPURS job runtimes, reads and writes it with atomics on the same 32 bytes):
// +0 ctrl.x0 {bits 0..23 next write position, bits 24..31 pop in progress}, +4 ctrl.x4 {bits 0..23 count, bits 24..31 push in progress},
// +8 size, +12 depth, +16 buffer (u64). The PPU side runs its read-modify-write under the SPU reservation mutex so SPU putllc is atomic with it.

u64 cellSyncQueueInitialize(Args& a) {
  // (queue*, buffer*, u32 size, u32 depth)
  const ea_t q = a.ptr(0), buf = a.ptr(1);
  const u32 size = a.u32_(2), depth = a.u32_(3);
  if (!q || (size && !buf)) return R(CELL_SYNC_ERROR_NULL_POINTER);
  if ((q & 3) || (buf & 0xF)) return R(CELL_SYNC_ERROR_ALIGN);
  if (!depth || size % 16) return R(CELL_SYNC_ERROR_INVAL);
  std::lock_guard<std::mutex> lk(spu::reservation_mutex());
  a.mem.fill(q, 0, 32);
  a.mem.w32(q + 8, size);
  a.mem.w32(q + 12, depth);
  a.mem.w64(q + 16, buf);
  return R(CELL_OK);
}

bool queue_ok(Args& a, ea_t q, u64* err) {
  if (!q) { *err = R(CELL_SYNC_ERROR_NULL_POINTER); return false; }
  if (q & 3) { *err = R(CELL_SYNC_ERROR_ALIGN); return false; }
  if (a.mem.r32(q + 12) == 0) { *err = R(CELL_SYNC_ERROR_STAT); return false; }  // not initialised
  return true;
}

// begin: reserves a position (and the in progress flag); end: clears the flag. `kind` 0 push, 1 pop, 2 peek.
bool queue_begin(Memory& m, ea_t q, int kind, u32* pos) {
  std::lock_guard<std::mutex> lk(spu::reservation_mutex());
  u32 x0 = m.r32(q), x4 = m.r32(q + 4);
  const u32 depth = m.r32(q + 12);
  u32 next = x0 & 0xFFFFFF, pop = x0 >> 24, count = x4 & 0xFFFFFF, push = x4 >> 24;
  if (kind == 0) {
    if (push || count + pop >= depth) return false;
    *pos = next;
    next = *pos + 1 != depth ? *pos + 1 : 0;
    count++;
    push = 1;
  } else {
    if (pop || count <= push) return false;
    pop = 1;
    *pos = (next + depth - count) % depth;
    if (kind == 1) count--;
  }
  m.w32(q, (pop << 24) | next);
  m.w32(q + 4, (push << 24) | count);
  return true;
}
void queue_end(Memory& m, ea_t q, int kind) {
  std::lock_guard<std::mutex> lk(spu::reservation_mutex());
  if (kind == 0) m.w32(q + 4, m.r32(q + 4) & 0xFFFFFF);
  else m.w32(q, m.r32(q) & 0xFFFFFF);
}

u64 queue_push(Args& a, bool blocking) {
  const ea_t q = a.ptr(0), src = a.ptr(1);
  u64 err = 0;
  if (!src) return R(CELL_SYNC_ERROR_NULL_POINTER);
  if (!queue_ok(a, q, &err)) return err;
  u32 pos;
  while (!queue_begin(a.mem, q, 0, &pos)) {
    if (!blocking) return R(CELL_SYNC_ERROR_BUSY);
    std::this_thread::yield();
  }
  const u32 size = a.mem.r32(q + 8);
  std::vector<u8> tmp(size);
  a.mem.read(src, tmp.data(), size);
  a.mem.write(a.mem.r32(q + 20) + pos * size, tmp.data(), size);
  queue_end(a.mem, q, 0);
  return R(CELL_OK);
}

u64 queue_pop(Args& a, bool blocking, bool remove) {
  const ea_t q = a.ptr(0), dst = a.ptr(1);
  u64 err = 0;
  if (!dst) return R(CELL_SYNC_ERROR_NULL_POINTER);
  if (!queue_ok(a, q, &err)) return err;
  u32 pos;
  while (!queue_begin(a.mem, q, remove ? 1 : 2, &pos)) {
    if (!blocking) return R(CELL_SYNC_ERROR_BUSY);
    std::this_thread::yield();
  }
  const u32 size = a.mem.r32(q + 8);
  std::vector<u8> tmp(size);
  a.mem.read(a.mem.r32(q + 20) + pos * size, tmp.data(), size);
  a.mem.write(dst, tmp.data(), size);
  queue_end(a.mem, q, 1);
  return R(CELL_OK);
}

u64 cellSyncQueuePush(Args& a) { return queue_push(a, true); }
u64 cellSyncQueueTryPush(Args& a) { return queue_push(a, false); }
u64 cellSyncQueuePop(Args& a) { return queue_pop(a, true, true); }
u64 cellSyncQueueTryPop(Args& a) { return queue_pop(a, false, true); }
u64 cellSyncQueuePeek(Args& a) { return queue_pop(a, true, false); }
u64 cellSyncQueueTryPeek(Args& a) { return queue_pop(a, false, false); }

u64 cellSyncQueueSize(Args& a) {
  u64 err = 0;
  if (!queue_ok(a, a.ptr(0), &err)) return err;
  return a.mem.r32(a.ptr(0) + 4) & 0xFFFFFF;
}

u64 cellSyncQueueClear(Args& a) {
  u64 err = 0;
  if (!queue_ok(a, a.ptr(0), &err)) return err;
  for (;;) {
    {
      std::lock_guard<std::mutex> lk(spu::reservation_mutex());
      const u32 x0 = a.mem.r32(a.ptr(0)), x4 = a.mem.r32(a.ptr(0) + 4);
      if ((x0 >> 24) == 0 && (x4 >> 24) == 0) {  // no push / pop in progress
        a.mem.w32(a.ptr(0), 0);
        a.mem.w32(a.ptr(0) + 4, 0);
        return R(CELL_OK);
      }
    }
    std::this_thread::yield();
  }
}

// ---- cellSpurs attribute: plain data (CellSpursAttribute, 0x1000 bytes reserved by the caller; ps3rt's layout, only this library reads it) ----
// +0 revision, +4 sdkVersion, +8 nSpus, +12 spuThreadGroupPriority, +16 ppuThreadPriority, +20 exitIfNoWork, +24 name prefix (<= 15 chars),
// +40 prefix size, +44 thread group type, +48 spu printf enabled.

u64 _cellSpursAttributeInitialize(Args& a) {
  // (attr, revision, sdkVersion, nSpus, spuPriority, ppuPriority, exitIfNoWork)
  const ea_t p = a.ptr(0);
  if (!p) return R(0x80410711);  // CELL_SPURS_CORE_ERROR_NULL_POINTER
  if (p & 7) return R(0x80410710);  // ALIGN
  a.mem.fill(p, 0, 0x80);
  a.mem.w32(p, a.u32_(1));
  a.mem.w32(p + 4, a.u32_(2));
  a.mem.w32(p + 8, a.u32_(3));
  a.mem.w32(p + 12, a.u32_(4));
  a.mem.w32(p + 16, a.u32_(5));
  a.mem.w8(p + 20, static_cast<u8>(a.u32_(6) & 1));
  return R(CELL_OK);
}
u64 cellSpursAttributeSetNamePrefix(Args& a) {
  const ea_t p = a.ptr(0);
  const u32 n = a.u32_(2);
  if (!p || !a.ptr(1)) return R(0x80410711);
  if (p & 7) return R(0x80410710);
  if (n > 15) return R(0x80410702);  // CELL_SPURS_CORE_ERROR_INVAL
  a.mem.fill(p + 24, 0, 16);
  a.mem.write(p + 24, a.mem.base() + a.ptr(1), n);
  a.mem.w32(p + 40, n);
  return R(CELL_OK);
}
u64 cellSpursAttributeSetSpuThreadGroupType(Args& a) {
  const ea_t p = a.ptr(0);
  if (!p) return R(0x80410711);
  if (p & 7) return R(0x80410710);
  a.mem.w32(p + 44, a.u32_(1));
  return R(CELL_OK);
}
u64 cellSpursAttributeEnableSpuPrintfIfAvailable(Args& a) {
  const ea_t p = a.ptr(0);
  if (!p) return R(0x80410711);
  if (p & 7) return R(0x80410710);
  a.mem.w32(p + 48, 1);
  return R(CELL_OK);
}

// Task / taskset attributes: plain data as well. ps3rt layout: +0 revision, +4 sdkVersion, +8.. caller-visible flags, +0x20 name pointer.
u64 attr_init(Args& a, u32 words) {
  const ea_t p = a.ptr(0);
  if (!p) return R(0x80410711);
  if (p & 7) return R(0x80410710);
  a.mem.fill(p, 0, 0x80);
  a.mem.w32(p, a.u32_(1));
  a.mem.w32(p + 4, a.u32_(2));
  (void)words;
  return R(CELL_OK);
}
u64 _cellSpursTaskAttributeInitialize(Args& a) { return attr_init(a, 0); }
u64 _cellSpursTaskAttribute2Initialize(Args& a) { return attr_init(a, 0); }
u64 _cellSpursTasksetAttributeInitialize(Args& a) { return attr_init(a, 0); }
u64 _cellSpursTasksetAttribute2Initialize(Args& a) { return attr_init(a, 0); }
u64 cellSpursTasksetAttributeSetName(Args& a) {
  if (!a.ptr(0) || !a.ptr(1)) return R(0x80410711);
  a.mem.w32(a.ptr(0) + 0x20, a.ptr(1));
  return R(CELL_OK);
}

// Bring-up switch (ps3-run --bringup-skip-spurs): no SPURS instance exists, so anything that uses it aborts later by name.
u64 cellSpursInitializeWithAttribute(Args& a) {
  if (!Runtime::get().cfg.skip_spurs_init)
    fatal("cellSpurs::cellSpursInitializeWithAttribute called from lr=0x%llx: cellSpurs needs SPU emulation (SPU agent); "
          "--bringup-skip-spurs lets the run continue without it", static_cast<unsigned long long>(a.ctx.lr));
  log(LogLevel::Warn, "cellSpursInitializeWithAttribute skipped (bring-up): no SPURS instance at 0x%08x", a.ptr(0));
  return R(CELL_OK);
}
u64 cellSpursFinalize(Args&) { return R(CELL_OK); }

}  // namespace

void register_lib_sync(Runtime& r) {
  Hle& h = r.hle;
  const char* S = "cellSync";
  HLE_ADD(h, S, cellSyncMutexInitialize);
  HLE_ADD(h, S, cellSyncMutexLock);
  HLE_ADD(h, S, cellSyncMutexTryLock);
  HLE_ADD(h, S, cellSyncMutexUnlock);
  HLE_ADD(h, S, cellSyncQueueInitialize);
  HLE_ADD(h, S, cellSyncQueuePush);
  HLE_ADD(h, S, cellSyncQueueTryPush);
  HLE_ADD(h, S, cellSyncQueuePop);
  HLE_ADD(h, S, cellSyncQueueTryPop);
  HLE_ADD(h, S, cellSyncQueuePeek);
  HLE_ADD(h, S, cellSyncQueueTryPeek);
  HLE_ADD(h, S, cellSyncQueueSize);
  HLE_ADD(h, S, cellSyncQueueClear);
  for (const char* n : {"cellSyncBarrierInitialize", "cellSyncBarrierNotify", "cellSyncBarrierTryNotify", "cellSyncBarrierWait",
                        "cellSyncBarrierTryWait", "cellSyncRwmInitialize", "cellSyncRwmRead", "cellSyncRwmTryRead", "cellSyncRwmWrite",
                        "cellSyncRwmTryWrite", "cellSyncLFQueueInitialize", "cellSyncLFQueuePush", "cellSyncLFQueuePop"})
    h.add_abort(S, n, "cellSync primitive not implemented yet");

  // SPURS needs the SPU: SPU agent. Every function a module imports aborts naming itself.
  static const char* const spurs[] = {
      "cellSpursInitialize", "cellSpursInitializeWithAttribute", "cellSpursInitializeWithAttribute2", "cellSpursFinalize",
      "_cellSpursAttributeInitialize", "cellSpursAttributeSetNamePrefix", "cellSpursAttributeSetSpuThreadGroupType",
      "cellSpursAttributeEnableSpuPrintfIfAvailable", "cellSpursAttributeSetMemoryContainerForSpuThread",
      "_cellSpursEventFlagInitialize", "cellSpursEventFlagAttachLv2EventQueue", "cellSpursEventFlagDetachLv2EventQueue",
      "cellSpursEventFlagSet", "cellSpursEventFlagWait", "cellSpursEventFlagClear", "cellSpursEventFlagTryWait",
      "_cellSpursLFQueueInitialize", "_cellSpursLFQueuePushBody", "cellSpursLFQueueAttachLv2EventQueue",
      "cellSpursLFQueueDetachLv2EventQueue", "_cellSpursQueueInitialize", "cellSpursQueueAttachLv2EventQueue",
      "cellSpursQueuePushBody", "_cellSpursTaskAttribute2Initialize", "_cellSpursTaskAttributeInitialize",
      "_cellSpursTasksetAttribute2Initialize", "_cellSpursTasksetAttributeInitialize", "cellSpursCreateTask", "cellSpursCreateTask2",
      "cellSpursCreateTaskWithAttribute", "cellSpursCreateTaskset", "cellSpursCreateTaskset2", "cellSpursCreateTasksetWithAttribute",
      "cellSpursJoinTaskset", "cellSpursShutdownTaskset", "cellSpursTaskGetContextSaveAreaSize", "cellSpursTasksetAttributeSetName",
      "cellSpursGetSpuGuid", "cellSpursGetInfo", "cellSpursSetPriorities", "cellSpursAttachLv2EventQueue"};
  for (const char* n : spurs) h.add_abort("cellSpurs", n, "cellSpurs needs SPU emulation (SPU agent)");
  HLE_ADD(h, "cellSpurs", _cellSpursAttributeInitialize);
  HLE_ADD(h, "cellSpurs", cellSpursAttributeSetNamePrefix);
  HLE_ADD(h, "cellSpurs", cellSpursAttributeSetSpuThreadGroupType);
  HLE_ADD(h, "cellSpurs", cellSpursAttributeEnableSpuPrintfIfAvailable);
  HLE_ADD(h, "cellSpurs", _cellSpursTaskAttributeInitialize);
  HLE_ADD(h, "cellSpurs", _cellSpursTaskAttribute2Initialize);
  HLE_ADD(h, "cellSpurs", _cellSpursTasksetAttributeInitialize);
  HLE_ADD(h, "cellSpurs", _cellSpursTasksetAttribute2Initialize);
  HLE_ADD(h, "cellSpurs", cellSpursTasksetAttributeSetName);
  HLE_ADD(h, "cellSpurs", cellSpursInitializeWithAttribute);
  HLE_ADD(h, "cellSpurs", cellSpursFinalize);
  static const char* const jq[] = {"_cellSpursCreateJobQueueWithJobDescriptorPool", "_cellSpursJobQueuePort2CopyPushJobBody",
                                   "_cellSpursJobQueuePort2PushJobBody", "cellSpursJobQueueAttributeInitialize",
                                   "cellSpursJobQueuePort2Create", "cellSpursJobQueuePort2Destroy", "cellSpursJobQueuePort2Sync",
                                   "cellSpursJoinJobQueue", "cellSpursShutdownJobQueue", "cellSpursCreateJobQueue"};
  for (const char* n : jq) h.add_abort("cellSpursJq", n, "cellSpursJq needs SPU emulation (SPU agent)");
  for (const char* n : {"cellSpursModuleStart"}) h.add_abort("cellSpurs", n, "needs SPU emulation");

  // Media codecs: not implemented.
  for (const char* n : {"cellPngDecCreate", "cellPngDecOpen", "cellPngDecReadHeader", "cellPngDecSetParameter", "cellPngDecDecodeData",
                        "cellPngDecClose", "cellPngDecDestroy"})
    h.add_abort("cellPngDec", n, "PNG decoder HLE not implemented");
  for (const char* n : {"cellJpgDecCreate", "cellJpgDecOpen", "cellJpgDecReadHeader", "cellJpgDecSetParameter", "cellJpgDecDecodeData",
                        "cellJpgDecClose", "cellJpgDecDestroy"})
    h.add_abort("cellJpgDec", n, "JPEG decoder HLE not implemented");
  for (const char* n : {"cellDmuxOpen", "cellDmuxClose", "cellDmuxSetStream", "cellDmuxEnableEs"})
    h.add_abort("cellDmux", n, "demuxer HLE not implemented");
  for (const char* n : {"cellVdecOpen", "cellVdecClose", "cellVdecStartSeq", "cellVdecDecodeAu", "cellVdecGetPicture"})
    h.add_abort("cellVdec", n, "video decoder HLE not implemented");
  for (const char* n : {"cellAdecOpen", "cellAdecClose", "cellAdecStartSeq", "cellAdecDecodeAu", "cellAdecGetPcm"})
    h.add_abort("cellAdec", n, "audio decoder HLE not implemented");
}

}  // namespace ps3rt
