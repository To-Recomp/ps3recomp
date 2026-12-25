// cellGcmSys: the part of libgcm that is not RSX command processing.
#include <algorithm>
#include <chrono>
#include <thread>

#include "libs.hpp"
#include "ps3rt/profile.hpp"

namespace ps3rt {

namespace {

Runtime& RT() { return Runtime::get(); }
Runtime::Libs::Gcm& G() { return Runtime::get().libs->gcm; }

constexpr u32 CELL_GCM_ERROR_FAILURE = 0x802100ff, CELL_GCM_ERROR_NO_IO_PAGE_TABLE = 0x80210001, CELL_GCM_ERROR_INVALID_ENUM = 0x80210002,
              CELL_GCM_ERROR_INVALID_VALUE = 0x80210003, CELL_GCM_ERROR_INVALID_ALIGNMENT = 0x80210004;
constexpr u32 kSegment = 0x8000;         // default command buffer segment: 32 KiB
constexpr u32 kFlipMethod = 0xFEAC;      // flip command method (GCM_FLIP_COMMAND << 2)
constexpr u32 kSemaphoreOffset = 0x64;   // NV406E_SEMAPHORE_OFFSET; the next word (0x68) acquires
constexpr u32 kOldJump = 0x20000000;
constexpr u32 kIoPages = 0x1000;         // 1 MiB granules of a 4 GiB address space
constexpr u32 kIoWindow = 0x10000000;    // 256 MiB of io address space

struct IoMap {
  u32 ea, io, size;
};
std::mutex g_io_m;
std::vector<IoMap> g_maps;
std::vector<u16> g_ea2io(kIoPages, 0xFFFF);

// Offset of `ea` in the io address space (0 when it is not mapped).
u32 io_offset(ea_t ea) {
  const u16 g = g_ea2io[ea >> 20];
  return g == 0xFFFF ? 0 : (static_cast<u32>(g) << 20) | (ea & 0xFFFFF);
}

bool io_free(u32 io, u32 size) {
  for (auto& m : g_maps)
    if (io < m.io + m.size && m.io < io + size) return false;
  return true;
}

void map_io_locked(ea_t ea, u32 io, u32 size) {
  for (u32 i = 0; i < size >> 20; ++i) g_ea2io[(ea >> 20) + i] = static_cast<u16>((io >> 20) + i);
  g_maps.push_back({ea, io, size});
  RT().gpu->map_io(io, ea, size);
}

u64 cellGcmCallback(Args& a);

u64 _cellGcmInitBody(Args& a) {
  // (CellGcmContextData** context, u32 cmdSize, u32 ioSize, u32 ioAddress)
  Runtime& r = RT();
  Runtime::Libs::Gcm& g = G();
  std::lock_guard<std::mutex> lk(g.m);
  const ea_t ctx_ptr = a.ptr(0);
  const u32 cmd_size = a.u32_(1), io_size = a.u32_(2);
  const ea_t io_addr = a.ptr(3);
  if (g.initialised) return R(CELL_GCM_ERROR_FAILURE);
  if (!ctx_ptr || !r.mem.is_mapped(ctx_ptr, 4) || cmd_size < kSegment || (io_size & 0xFFFFF) || !io_size || (io_addr & 0xFFFFF) ||
      cmd_size > io_size)
    return R(CELL_GCM_ERROR_FAILURE);
  Memory& m = r.mem;

  // control register {put, get, ref}, label area, context data {begin, end, current, callback}, tile table
  Runtime::Libs& L = *r.libs;
  g.ctrl = L.libc.heap.alloc(0x1000, 0x1000);
  g.label_area = L.libc.heap.alloc(0x10000, 0x1000);
  g.context = L.libc.heap.alloc(0x100, 0x100);
  g.tiles = L.libc.heap.alloc(0x1000, 0x100);
  if (!g.ctrl || !g.label_area || !g.context || !g.tiles) fatal("cellGcmInit: out of guest memory");
  m.fill(g.ctrl, 0, 0x1000);
  m.fill(g.label_area, 0, 0x10000);
  m.fill(g.context, 0, 0x100);
  m.fill(g.tiles, 0, 0x1000);

  g.cmd_base = io_addr;
  g.cmd_size = cmd_size;
  g.io_base = io_addr;
  g.io_size = io_size;
  g.local_size = 0x0F900000;  // 249 MiB of video memory usable by the game
  m.map(map::kRsxLocal, map::kRsxLocalSize);

  {
    std::lock_guard<std::mutex> il(g_io_m);
    g_ea2io.assign(kIoPages, 0xFFFF);
    g_maps.clear();
    map_io_locked(io_addr, 0, io_size);
  }

  // the first segment keeps 4 KiB for the system at its start and a jump word at its end
  const ea_t begin = io_addr + 0x1000, end = io_addr + kSegment - 4;
  m.w32(g.context + 0, begin);
  m.w32(g.context + 4, end);
  m.w32(g.context + 8, begin);
  m.w32(g.context + 12, r.hle.resolve_function("cellGcmSys", nid_of("cellGcmCallback")));  // descriptor of the HLE callback
  m.w32(ctx_ptr, g.context);
  m.w32(g.ctrl, 0x1000);      // put
  m.w32(g.ctrl + 4, 0x1000);  // get
  m.w32(g.ctrl + 8, 0);       // ref

  GpuAttach at;
  at.command_base = io_addr;
  at.command_size = cmd_size;
  at.ctrl_ea = g.ctrl;
  at.io_base = io_addr;
  at.io_size = io_size;
  at.local_base = map::kRsxLocal;
  at.local_size = g.local_size;
  at.report_ea = g.label_area;
  at.driver_info_ea = g.context;
  r.gpu->attach(m, at);
  g.initialised = true;
  return R(CELL_OK);
}

u64 cellGcmGetConfiguration(Args& a) {
  Runtime::Libs::Gcm& g = G();
  if (!g.initialised || !a.ptr(0)) return R(CELL_OK);
  Memory& m = a.mem;
  m.w32(a.ptr(0) + 0, map::kRsxLocal);
  m.w32(a.ptr(0) + 4, g.io_base);
  m.w32(a.ptr(0) + 8, g.local_size);
  m.w32(a.ptr(0) + 12, g.io_size);
  m.w32(a.ptr(0) + 16, 650000000);
  m.w32(a.ptr(0) + 20, 500000000);
  return R(CELL_OK);
}

u64 cellGcmGetControlRegister(Args&) { return G().ctrl; }
u64 cellGcmGetDefaultCommandWordSize(Args&) { return 0x400; }
u64 cellGcmGetDefaultSegmentWordSize(Args&) { return 0x100; }
u64 cellGcmSetDefaultFifoSize(Args&) { return R(CELL_OK); }
u64 cellGcmGetLabelAddress(Args& a) { return G().label_area + 0x10 * (a.u32_(0) & 0xFF); }
u64 cellGcmGetVBlankCount(Args&) { return G().vblank_count.load(); }
u64 cellGcmGetFlipStatus(Args&) { return G().flip_status.load(); }
u64 cellGcmResetFlipStatus(Args&) {
  G().flip_status = 1;  // CELL_GCM_DISPLAY_FLIP_STATUS_WAITING
  return 0;
}
u64 cellGcmSetFlipMode(Args&) { return 0; }
u64 cellGcmGetTimeStamp(Args& a) {
  // report area: 0x10 per report, the timestamp in the first u64 (written by the RSX)
  const u32 idx = a.u32_(0);
  if (idx >= 2048) return 0;
  return a.mem.r64(G().label_area + 0x1000 + idx * 0x10);
}

u64 cellGcmSetFlipHandler(Args& a) {
  G().flip_handler = a.ptr(0);
  return 0;
}
u64 cellGcmSetVBlankHandler(Args& a) {
  G().vblank_handler = a.ptr(0);
  return 0;
}

u64 cellGcmSetDisplayBuffer(Args& a) {
  // (u8 id, offset, pitch, width, height)
  const u32 id = a.u32_(0) & 0xFF;
  if (id > 7) return R(CELL_GCM_ERROR_FAILURE);
  RT().gpu->set_display_buffer(id, a.u32_(1), a.u32_(2), a.u32_(3), a.u32_(4));
  return R(CELL_OK);
}

// ---- io mapping ----

u64 cellGcmAddressToOffset(Args& a) {
  // (ea, u32* offset)
  const ea_t ea = a.ptr(0);
  if (!a.mem.is_mapped(a.ptr(1), 4)) return R(CELL_EFAULT);
  Runtime::Libs::Gcm& g = G();
  u32 result;
  if (ea - map::kRsxLocal < g.local_size) {
    result = ea - map::kRsxLocal;
  } else {
    std::lock_guard<std::mutex> lk(g_io_m);
    const u16 io = g_ea2io[ea >> 20];
    if (io == 0xFFFF) return R(CELL_GCM_ERROR_FAILURE);
    result = (static_cast<u32>(io) << 20) | (ea & 0xFFFFF);
  }
  a.mem.w32(a.ptr(1), result);
  return R(CELL_OK);
}

u64 cellGcmMapMainMemory(Args& a) {
  // (ea, size, u32* offset)
  const ea_t ea = a.ptr(0);
  const u32 size = a.u32_(1);
  if (!size || (ea & 0xFFFFF) || (size & 0xFFFFF)) return R(CELL_GCM_ERROR_FAILURE);
  if (!a.mem.is_mapped(a.ptr(2), 4)) return R(CELL_EFAULT);
  std::lock_guard<std::mutex> lk(g_io_m);
  for (u32 io = 0; io + size <= kIoWindow; io += 0x100000) {
    if (io_free(io, size)) {
      map_io_locked(ea, io, size);
      a.mem.w32(a.ptr(2), io);
      return R(CELL_OK);
    }
  }
  return R(CELL_GCM_ERROR_NO_IO_PAGE_TABLE);
}

u64 cellGcmUnmapEaIoAddress(Args& a) {
  const ea_t ea = a.ptr(0) & ~0xFFFFFu;
  std::lock_guard<std::mutex> lk(g_io_m);
  for (auto it = g_maps.begin(); it != g_maps.end(); ++it) {
    if (it->ea == ea) {
      for (u32 i = 0; i < it->size >> 20; ++i) g_ea2io[(ea >> 20) + i] = 0xFFFF;
      RT().gpu->unmap_io(it->io, it->size);
      g_maps.erase(it);
      return R(CELL_OK);
    }
  }
  return R(CELL_GCM_ERROR_FAILURE);
}

// ---- tiles ----

u64 cellGcmSetTileInfo(Args& a) {
  // (u8 index, u8 location, offset, size, pitch, u8 comp, u16 base, u8 bank)
  const u32 index = a.u32_(0) & 0xFF, location = a.u32_(1) & 0xFF, comp = a.u32_(5) & 0xFF, base = a.u32_(6) & 0xFFFF, bank = a.u32_(7) & 0xFF;
  if (index >= 15 || base >= 2048 || bank >= 4) return R(CELL_GCM_ERROR_INVALID_VALUE);
  if ((a.u32_(2) & 0xFFFF) || (a.u32_(3) & 0xFFFF) || (a.u32_(4) & 0xFF)) return R(CELL_GCM_ERROR_INVALID_ALIGNMENT);
  if (location >= 2 || (comp != 0 && (comp < 7 || comp > 12))) return R(CELL_GCM_ERROR_INVALID_ENUM);
  Runtime::Libs::Gcm& g = G();
  std::lock_guard<std::mutex> lk(g.m);
  GpuTile& t = g.tile[index];
  t.location = location;
  t.offset = a.u32_(2);
  t.size = a.u32_(3);
  t.pitch = a.u32_(4);
  t.comp = comp;
  t.base = base;
  t.bank = bank;
  RT().gpu->set_tile(index, t);
  return R(CELL_OK);
}
u64 cellGcmBindTile(Args& a) {
  const u32 index = a.u32_(0) & 0xFF;
  if (index >= 15) return R(CELL_GCM_ERROR_INVALID_VALUE);
  Runtime::Libs::Gcm& g = G();
  std::lock_guard<std::mutex> lk(g.m);
  g.tile[index].bound = true;
  RT().gpu->set_tile(index, g.tile[index]);
  return R(CELL_OK);
}
u64 cellGcmUnbindTile(Args& a) {
  const u32 index = a.u32_(0) & 0xFF;
  if (index >= 15) return R(CELL_GCM_ERROR_INVALID_VALUE);
  Runtime::Libs::Gcm& g = G();
  std::lock_guard<std::mutex> lk(g.m);
  g.tile[index].bound = false;
  RT().gpu->set_tile(index, g.tile[index]);
  return R(CELL_OK);
}


// Integer argument number n (0 based) of the call: r3..r10, then the parameter save area, big endian low word.
u32 call_arg(Args& a, int n) {
  if (n < 8) return a.u32_(n);
  return a.mem.r32(a.ctx.r[1].u32 + 0x30 + 8 * n + 4);
}

// Depth-cull region bind (arguments: index, offset, width, height, start, zformat, aaformat, dir, format, sfunc, sref, smask)
// and unbind (argument: index).
u64 gcm_region(Args& a, bool bind) {
  const u32 index = a.u32_(0) & 0xFF;
  if (index > 7) return R(CELL_GCM_ERROR_INVALID_VALUE);
  Runtime::Libs::Gcm& g = G();
  std::lock_guard<std::mutex> lk(g.m);
  GpuRegion& z = g.rg[index];
  if (bind) {
    z.offset = call_arg(a, 1);
    z.width = call_arg(a, 2);
    z.height = call_arg(a, 3);
    z.cull_start = call_arg(a, 4);
    z.zformat = call_arg(a, 5);
    z.aaformat = call_arg(a, 6);
    z.cull_dir = call_arg(a, 7);
    z.cull_format = call_arg(a, 8);
    z.sfunc = call_arg(a, 9);
    z.sref = call_arg(a, 10);
    z.smask = call_arg(a, 11);
  }
  z.bound = bind;
  RT().gpu->set_region(index, z);
  return R(CELL_OK);
}
u64 gcm_bind_region(Args& a) { return gcm_region(a, true); }
u64 gcm_unbind_region(Args& a) { return gcm_region(a, false); }

u64 cellGcmGetTiledPitchSize(Args& a) {
  static const u32 pitches[] = {0x200,  0x300,  0x400,  0x500,  0x600,  0x700,  0x800,  0xA00,  0xC00,  0xD00,  0xE00,
                                0x1000, 0x1400, 0x1800, 0x1A00, 0x1C00, 0x2000, 0x2800, 0x3000, 0x3400, 0x3800, 0x4000,
                                0x5000, 0x6000, 0x6800, 0x7000, 0x8000, 0xA000, 0xC000, 0xD000, 0xE000, 0x10000};
  const u32 size = a.u32_(0);
  u32 prev = 0;
  for (u32 p : pitches) {
    if (prev < size && size <= p) return p;
    prev = p;
  }
  return 0;
}

// ---- command stream ----

// Moves the context to the next command buffer segment (a jump word links them) and waits until the RSX left it.
u64 cellGcmCallback(Args& a) {
  // (CellGcmContextData* ctx, u32 count)
  Runtime::Libs::Gcm& g = G();
  Memory& m = a.mem;
  const ea_t ctx = a.ptr(0);
  const ea_t cur = m.r32(ctx + 8);
  m.w32(g.ctrl, io_offset(cur));  // flush: the RSX may read up to current
  const u32 count = std::max<u32>(1, g.cmd_size / kSegment);
  const u32 seg = (cur - g.cmd_base) / kSegment;
  const u32 next = (seg + 1) % count;
  const ea_t nbegin = g.cmd_base + next * kSegment + (next == 0 ? 0x1000 : 0);
  const ea_t nend = g.cmd_base + (next + 1) * kSegment - 4;
  m.w32(cur, kOldJump | io_offset(nbegin));
  m.w32(ctx + 0, nbegin);
  m.w32(ctx + 4, nend);
  m.w32(ctx + 8, nbegin);
  const u32 lo = io_offset(g.cmd_base + next * kSegment), hi = lo + kSegment;
  for (int spin = 0;; ++spin) {
    const u32 get = m.r32(g.ctrl + 4);
    if (get < lo || get >= hi) break;
    RT().gpu->wait_for_fifo(m.r32(g.ctrl));
    if (spin > 100) std::this_thread::sleep_for(std::chrono::microseconds(200));
    else std::this_thread::yield();
  }
  return R(CELL_OK);
}

// Makes room for `words` command words in the context (calling cellGcmCallback when the segment is full).
void reserve_words(Args& a, ea_t ctx, u32 words) {
  if (a.mem.r32(ctx + 8) + 4 * words >= a.mem.r32(ctx + 4)) {
    const u64 s3 = a.ctx.r[3].u64, s4 = a.ctx.r[4].u64;
    a.ctx.r[3].u64 = ctx;
    a.ctx.r[4].u64 = words;
    Args b{a.ctx, a.mem};
    cellGcmCallback(b);
    a.ctx.r[3].u64 = s3;
    a.ctx.r[4].u64 = s4;
  }
}

u64 prepare_flip(Args& a, ea_t ctx, u32 id, u32 wait_label, u32 wait_value, bool with_label) {
  if (id > 7) return R(CELL_GCM_ERROR_FAILURE);
  Runtime::Libs::Gcm& g = G();
  Memory& m = a.mem;
  reserve_words(a, ctx, 8);
  ea_t cur = m.r32(ctx + 8);
  if (with_label) {
    m.w32(cur, (2u << 18) | kSemaphoreOffset);
    m.w32(cur + 4, wait_label * 0x10);
    m.w32(cur + 8, wait_value);
    cur += 12;
  }
  g.flip_status = 1;
  profile_event("flip queued", id);
  m.w32(cur, (1u << 18) | kFlipMethod);
  m.w32(cur + 4, id);
  cur += 8;
  m.w32(ctx + 8, cur);
  if (ctx == g.context) m.w32(g.ctrl, io_offset(cur));
  RT().gpu->flip(0, id);
  return id;
}

u64 cellGcmSetPrepareFlip(Args& a) { return prepare_flip(a, a.ptr(0), a.u32_(1), 0, 0, false); }
u64 cellGcmSetFlip(Args& a) {
  const u64 r = prepare_flip(a, a.ptr(0), a.u32_(1), 0, 0, false);
  return static_cast<s32>(r) < 0 ? R(CELL_GCM_ERROR_FAILURE) : R(CELL_OK);
}
u64 _cellGcmSetFlipCommand(Args& a) {
  RT().flips.fetch_add(1, std::memory_order_relaxed);
  prepare_flip(a, a.ptr(0), a.u32_(1), 0, 0, false);
  return 0;
}
u64 _cellGcmSetFlipCommandWithWaitLabel(Args& a) {
  RT().flips.fetch_add(1, std::memory_order_relaxed);
  // (ctx, id, label_index, label_value)
  prepare_flip(a, a.ptr(0), a.u32_(1), a.u32_(2), a.u32_(3), true);
  return 0;
}
u64 _cellGcmFunc15(Args&) { return 0; }

}  // namespace

void gpu_report_vblank() {
  Runtime* r = Runtime::try_get();
  if (!r) return;
  Runtime::Libs::Gcm& g = r->libs->gcm;
  ++g.vblank_count;
  profile_event("vblank handler", g.vblank_count.load());
  if (g.vblank_handler) r->call_guest_async(g.vblank_handler, 1);
}

void gpu_report_flip_done() {
  Runtime* r = Runtime::try_get();
  if (!r) return;
  Runtime::Libs::Gcm& g = r->libs->gcm;
  g.flip_status = 0;  // CELL_GCM_DISPLAY_FLIP_STATUS_DONE
  profile_event("flip done");
  if (g.flip_handler) r->call_guest_async(g.flip_handler, 1);
}

void register_lib_gcm(Runtime& r) {
  Hle& h = r.hle;
  const char* G1 = "cellGcmSys";
  HLE_ADD(h, G1, _cellGcmInitBody);
  HLE_ADD(h, G1, cellGcmGetConfiguration);
  HLE_ADD(h, G1, cellGcmGetControlRegister);
  HLE_ADD(h, G1, cellGcmGetDefaultCommandWordSize);
  HLE_ADD(h, G1, cellGcmGetDefaultSegmentWordSize);
  HLE_ADD(h, G1, cellGcmSetDefaultFifoSize);
  HLE_ADD(h, G1, cellGcmGetLabelAddress);
  HLE_ADD(h, G1, cellGcmGetVBlankCount);
  HLE_ADD(h, G1, cellGcmGetFlipStatus);
  HLE_ADD(h, G1, cellGcmResetFlipStatus);
  HLE_ADD(h, G1, cellGcmSetFlipMode);
  HLE_ADD(h, G1, cellGcmGetTimeStamp);
  HLE_ADD(h, G1, cellGcmSetFlipHandler);
  HLE_ADD(h, G1, cellGcmSetVBlankHandler);
  HLE_ADD(h, G1, cellGcmSetDisplayBuffer);
  HLE_ADD(h, G1, cellGcmAddressToOffset);
  HLE_ADD(h, G1, cellGcmMapMainMemory);
  HLE_ADD(h, G1, cellGcmUnmapEaIoAddress);
  HLE_ADD(h, G1, cellGcmSetTileInfo);
  HLE_ADD(h, G1, cellGcmBindTile);
  HLE_ADD(h, G1, cellGcmUnbindTile);
  h.add(G1, (std::string("cellGcmBind") + "Z" + "cull").c_str(), &hle_thunk<gcm_bind_region>);
  h.add(G1, (std::string("cellGcmUnbind") + "Z" + "cull").c_str(), &hle_thunk<gcm_unbind_region>);
  HLE_ADD(h, G1, cellGcmGetTiledPitchSize);
  HLE_ADD(h, G1, cellGcmCallback);
  HLE_ADD(h, G1, cellGcmSetPrepareFlip);
  HLE_ADD(h, G1, cellGcmSetFlip);
  HLE_ADD(h, G1, _cellGcmSetFlipCommand);
  HLE_ADD(h, G1, _cellGcmSetFlipCommandWithWaitLabel);
  HLE_ADD(h, G1, _cellGcmFunc15);
}

}  // namespace ps3rt
