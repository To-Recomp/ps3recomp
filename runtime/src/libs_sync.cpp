// cellSync (mutex, queue; the other primitives abort), cellSpurs / cellSpursJq and the codec libraries (abort until their agents).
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

u64 cellSyncQueueInitialize(Args& a) {
  // (queue*, buffer*, u32 size, u32 depth)
  const ea_t q = a.ptr(0), buf = a.ptr(1);
  const u32 size = a.u32_(2), depth = a.u32_(3);
  if (!q || (size && !buf)) return R(CELL_SYNC_ERROR_NULL_POINTER);
  if ((q & 3) || (buf & 0xF)) return R(CELL_SYNC_ERROR_ALIGN);
  if (!depth || size % 16) return R(CELL_SYNC_ERROR_INVAL);
  std::lock_guard<std::mutex> lk(g_sync);
  a.mem.fill(q, 0, 32);
  a.mem.w32(q + 8, size);
  a.mem.w32(q + 12, depth);
  a.mem.w32(q + 16, buf);
  return R(CELL_OK);
}

bool queue_ok(Args& a, ea_t q, u64* err) {
  if (!q) { *err = R(CELL_SYNC_ERROR_NULL_POINTER); return false; }
  if (q & 3) { *err = R(CELL_SYNC_ERROR_ALIGN); return false; }
  if (a.mem.r32(q + 12) == 0) { *err = R(CELL_SYNC_ERROR_STAT); return false; }  // not initialised
  return true;
}

u64 queue_push(Args& a, bool blocking) {
  const ea_t q = a.ptr(0), src = a.ptr(1);
  u64 err = 0;
  if (!src) return R(CELL_SYNC_ERROR_NULL_POINTER);
  if (!queue_ok(a, q, &err)) return err;
  for (;;) {
    {
      std::lock_guard<std::mutex> lk(g_sync);
      const u32 head = a.mem.r32(q), count = a.mem.r32(q + 4), size = a.mem.r32(q + 8), depth = a.mem.r32(q + 12);
      if (count < depth) {
        std::vector<u8> tmp(size);
        a.mem.read(src, tmp.data(), size);
        a.mem.write(a.mem.r32(q + 16) + ((head + count) % depth) * size, tmp.data(), size);
        a.mem.w32(q + 4, count + 1);
        return R(CELL_OK);
      }
    }
    if (!blocking) return R(CELL_SYNC_ERROR_BUSY);
    std::this_thread::yield();
  }
}

u64 queue_pop(Args& a, bool blocking, bool remove) {
  const ea_t q = a.ptr(0), dst = a.ptr(1);
  u64 err = 0;
  if (!dst) return R(CELL_SYNC_ERROR_NULL_POINTER);
  if (!queue_ok(a, q, &err)) return err;
  for (;;) {
    {
      std::lock_guard<std::mutex> lk(g_sync);
      const u32 head = a.mem.r32(q), count = a.mem.r32(q + 4), size = a.mem.r32(q + 8), depth = a.mem.r32(q + 12);
      if (count) {
        std::vector<u8> tmp(size);
        a.mem.read(a.mem.r32(q + 16) + head * size, tmp.data(), size);
        a.mem.write(dst, tmp.data(), size);
        if (remove) {
          a.mem.w32(q, (head + 1) % depth);
          a.mem.w32(q + 4, count - 1);
        }
        return R(CELL_OK);
      }
    }
    if (!blocking) return R(CELL_SYNC_ERROR_BUSY);
    std::this_thread::yield();
  }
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
  std::lock_guard<std::mutex> lk(g_sync);
  return a.mem.r32(a.ptr(0) + 4);
}

u64 cellSyncQueueClear(Args& a) {
  u64 err = 0;
  if (!queue_ok(a, a.ptr(0), &err)) return err;
  std::lock_guard<std::mutex> lk(g_sync);
  a.mem.w32(a.ptr(0), 0);
  a.mem.w32(a.ptr(0) + 4, 0);
  return R(CELL_OK);
}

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
