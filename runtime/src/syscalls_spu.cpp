// lv2 SPU system calls (sys_spu_*, _sys_spu_image_*) on top of ps3rt_spu. sys_raw_spu_* and isolated SPUs are not registered: the dispatcher
// aborts with the syscall number and name.
#include <chrono>
#include <memory>
#include <mutex>

#include "libs.hpp"
#include "spu_rt.hpp"

namespace ps3rt {
namespace {

std::unique_ptr<spu::SpuSystem> g_spu;
std::mutex g_spu_m;

inline u64 SR(s32 c) { return static_cast<u64>(static_cast<s64>(c)); }
spu::SpuSystem& S() { return spu_system(); }
Runtime& RT() { return Runtime::get(); }

// sys_spu_image: {u32 type; u32 entry_point; u32 segs; s32 nsegs}; sys_spu_segment (0x18 bytes): {s32 type; u32 ls; u32 size; u32 pad; u32 addr; u32}
constexpr u32 kSegSize = 0x18;

struct ImageRef {
  u32 type, entry, segs;
  s32 nsegs;
};
ImageRef read_img(Memory& m, ea_t p) { return {m.r32(p), m.r32(p + 4), m.r32(p + 8), static_cast<s32>(m.r32(p + 12))}; }

// Writes the segment table of a parsed image into guest memory (libc heap) and fills the sys_spu_image.
u64 publish_image(Args& a, ea_t img, const spu::Image& im) {
  Runtime& r = RT();
  const u32 bytes = static_cast<u32>(im.segs.size()) * kSegSize;
  const ea_t segs = bytes ? r.libs->libc.heap.alloc(bytes, 16) : 0;
  if (bytes && !segs) return R(CELL_ENOMEM);
  for (size_t i = 0; i < im.segs.size(); i++) {
    const ea_t e = segs + static_cast<u32>(i) * kSegSize;
    const spu::Segment& s = im.segs[i];
    a.mem.w32(e, static_cast<u32>(s.type));
    a.mem.w32(e + 4, s.ls);
    a.mem.w32(e + 8, s.size);
    a.mem.w32(e + 12, 0);
    a.mem.w32(e + 16, s.addr);
    a.mem.w32(e + 20, 0);
  }
  a.mem.w32(img, 0);  // SYS_SPU_IMAGE_TYPE_USER
  a.mem.w32(img + 4, im.entry);
  a.mem.w32(img + 8, segs);
  a.mem.w32(img + 12, static_cast<u32>(im.segs.size()));
  return R(CELL_OK);
}

u64 _sys_spu_image_import(Args& a) {
  // (sys_spu_image*, src ea, size, arg4)
  if (!a.mem.is_mapped(a.ptr(0), 16)) return R(CELL_EFAULT);
  const u32 src = a.u32_(1), size = a.u32_(2);
  if (!a.mem.is_mapped(src, size)) return R(CELL_EFAULT);
  spu::Image im;
  const std::string err = spu::parse_spu_elf(a.mem.base() + src, size, src, im);
  if (!err.empty()) {
    log(LogLevel::Warn, "_sys_spu_image_import: %s", err.c_str());
    return R(CELL_ENOEXEC);
  }
  return publish_image(a, a.ptr(0), im);
}

u64 sys_spu_image_open(Args& a) {
  // (sys_spu_image*, const char* path): reads the SPU ELF, the segments refer to a private copy kept in guest memory
  if (!a.mem.is_mapped(a.ptr(0), 16)) return R(CELL_EFAULT);
  const std::string path = a.mem.read_cstr(a.ptr(1));
  u32 fd = 0;
  u32 rc = RT().vfs.open(path, CELL_FS_O_RDONLY, &fd);
  if (rc != CELL_OK) return R(rc);
  FsStat st;
  RT().vfs.fstat(fd, &st);
  std::vector<u8> data(st.size);
  u64 n = 0;
  rc = data.empty() ? CELL_OK : RT().vfs.read(fd, data.data(), data.size(), &n);
  RT().vfs.close(fd);
  if (rc != CELL_OK) return R(rc);
  Runtime& r = RT();
  const ea_t copy = r.libs->libc.heap.alloc(static_cast<u32>(data.size() ? data.size() : 16), 16);
  if (!copy) return R(CELL_ENOMEM);
  a.mem.write(copy, data.data(), data.size());
  spu::Image im;
  const std::string err = spu::parse_spu_elf(data.data(), data.size(), copy, im);
  if (!err.empty()) {
    log(LogLevel::Warn, "sys_spu_image_open(%s): %s", path.c_str(), err.c_str());
    r.libs->libc.heap.free(copy);
    return R(CELL_ENOEXEC);
  }
  return publish_image(a, a.ptr(0), im);
}

u64 _sys_spu_image_close(Args& a) {
  if (!a.mem.is_mapped(a.ptr(0), 16)) return R(CELL_EFAULT);
  const ImageRef im = read_img(a.mem, a.ptr(0));
  if (im.segs) RT().libs->libc.heap.free(im.segs);  // the table; an image copy made by sys_spu_image_open stays (small, process lifetime)
  a.mem.w32(a.ptr(0) + 8, 0);
  a.mem.w32(a.ptr(0) + 12, 0);
  return R(CELL_OK);
}

u64 _sys_spu_image_get_information(Args& a) {
  // (sys_spu_image*, u32* entry_point, s32* nsegs)
  if (!a.mem.is_mapped(a.ptr(0), 16) || !a.mem.is_mapped(a.ptr(1), 4) || !a.mem.is_mapped(a.ptr(2), 4)) return R(CELL_EFAULT);
  const ImageRef im = read_img(a.mem, a.ptr(0));
  a.mem.w32(a.ptr(1), im.entry);
  a.mem.w32(a.ptr(2), static_cast<u32>(im.nsegs));
  return R(CELL_OK);
}

u64 _sys_spu_image_get_segments(Args& a) {
  // (sys_spu_image*, sys_spu_segment* out, s32 nseg)
  if (!a.mem.is_mapped(a.ptr(0), 16)) return R(CELL_EFAULT);
  const ImageRef im = read_img(a.mem, a.ptr(0));
  const s32 n = a.s32_(2);
  if (n < im.nsegs || n < 0) return R(CELL_EINVAL);
  if (!a.mem.is_mapped(a.ptr(1), static_cast<u64>(n) * kSegSize)) return R(CELL_EFAULT);
  for (s32 i = 0; i < im.nsegs; i++) {
    u8 tmp[kSegSize];
    a.mem.read(im.segs + static_cast<u32>(i) * kSegSize, tmp, kSegSize);
    a.mem.write(a.ptr(1) + static_cast<u32>(i) * kSegSize, tmp, kSegSize);
  }
  return R(CELL_OK);
}

u64 sys_spu_thread_group_create(Args& a) {
  // (u32* id, u32 num, s32 prio, sys_spu_thread_group_attribute*{u32 nsize; u32 name; s32 type; u32 ct})
  if (!a.mem.is_mapped(a.ptr(0), 4) || !a.mem.is_mapped(a.ptr(3), 12)) return R(CELL_EFAULT);
  const u32 nsize = a.mem.r32(a.ptr(3));
  const ea_t name = a.mem.r32(a.ptr(3) + 4);
  const s32 type = static_cast<s32>(a.mem.r32(a.ptr(3) + 8));
  std::string n;
  if (name && nsize) n = a.mem.read_cstr(name, nsize);
  u32 id = 0;
  const s32 rc = S().group_create(a.u32_(1), a.s32_(2), type, n, &id);
  if (rc == spu::LV2_OK) a.mem.w32(a.ptr(0), id);
  return SR(rc);
}

u64 sys_spu_thread_group_destroy(Args& a) { return SR(S().group_destroy(a.u32_(0))); }
u64 sys_spu_thread_group_start(Args& a) { return SR(S().group_start(a.u32_(0))); }
u64 sys_spu_thread_group_suspend(Args& a) { return SR(S().group_suspend(a.u32_(0))); }
u64 sys_spu_thread_group_resume(Args& a) { return SR(S().group_resume(a.u32_(0))); }
u64 sys_spu_thread_group_yield(Args& a) { return SR(S().group_yield(a.u32_(0))); }
u64 sys_spu_thread_group_terminate(Args& a) { return SR(S().group_terminate(a.u32_(0), a.s32_(1))); }
u64 sys_spu_thread_group_set_priority(Args& a) { return SR(S().group_set_priority(a.u32_(0), a.s32_(1))); }
u64 sys_spu_thread_group_get_priority(Args& a) {
  if (!a.mem.is_mapped(a.ptr(1), 4)) return R(CELL_EFAULT);
  s32 p = 0;
  const s32 rc = S().group_get_priority(a.u32_(0), &p);
  if (rc == spu::LV2_OK) a.mem.w32(a.ptr(1), static_cast<u32>(p));
  return SR(rc);
}

u64 sys_spu_thread_group_join(Args& a) {
  // (id, u32* cause, u32* status): blocks until every thread of the group stopped
  if (!a.mem.is_mapped(a.ptr(1), 4) || !a.mem.is_mapped(a.ptr(2), 4)) return R(CELL_EFAULT);
  spu::JoinResult jr;
  s32 rc;
  do {
    rc = S().group_join(a.u32_(0), &jr, 100000);
    if (RT().kernel.shutting_down()) return R(CELL_ECANCELED);
  } while (rc == spu::LV2_ETIMEDOUT);
  if (rc == spu::LV2_OK) {
    a.mem.w32(a.ptr(1), jr.cause);
    a.mem.w32(a.ptr(2), static_cast<u32>(jr.status));
  }
  return SR(rc);
}

u64 sys_spu_thread_initialize(Args& a) {
  // (u32* thread, group, spu_num, sys_spu_image*, sys_spu_thread_attribute*{u32 name; u32 name_len; u32 option}, sys_spu_thread_argument*{4 x u64})
  if (!a.mem.is_mapped(a.ptr(0), 4) || !a.mem.is_mapped(a.ptr(3), 16) || !a.mem.is_mapped(a.ptr(4), 12) || !a.mem.is_mapped(a.ptr(5), 32)) return R(CELL_EFAULT);
  const ImageRef im = read_img(a.mem, a.ptr(3));
  if (im.nsegs < 0 || (im.nsegs && !a.mem.is_mapped(im.segs, static_cast<u64>(im.nsegs) * kSegSize))) return R(CELL_EFAULT);
  spu::SpuThreadInit init;
  init.image.entry = im.entry;
  for (s32 i = 0; i < im.nsegs; i++) {
    const ea_t e = im.segs + static_cast<u32>(i) * kSegSize;
    spu::Segment s;
    s.type = static_cast<s32>(a.mem.r32(e));
    s.ls = a.mem.r32(e + 4);
    s.size = a.mem.r32(e + 8);
    s.addr = a.mem.r32(e + 16);
    init.image.segs.push_back(s);
  }
  const ea_t name = a.mem.r32(a.ptr(4));
  const u32 name_len = a.mem.r32(a.ptr(4) + 4);
  if (name && name_len) init.name = a.mem.read_cstr(name, name_len);
  init.option = a.mem.r32(a.ptr(4) + 8);
  for (int i = 0; i < 4; i++) init.args[i] = a.mem.r64(a.ptr(5) + 8 * i);
  u32 tid = 0;
  const s32 rc = S().thread_initialize(a.u32_(1), a.u32_(2), init, &tid);
  if (rc == spu::LV2_OK) a.mem.w32(a.ptr(0), tid);
  return SR(rc);
}

u64 sys_spu_thread_set_argument(Args& a) {
  if (!a.mem.is_mapped(a.ptr(1), 32)) return R(CELL_EFAULT);
  u64 args[4];
  for (int i = 0; i < 4; i++) args[i] = a.mem.r64(a.ptr(1) + 8 * i);
  return SR(S().thread_set_argument(a.u32_(0), args));
}

u64 sys_spu_thread_get_exit_status(Args& a) {
  if (!a.mem.is_mapped(a.ptr(1), 4)) return R(CELL_EFAULT);
  s32 st = 0;
  const s32 rc = S().thread_get_exit_status(a.u32_(0), &st);
  if (rc == spu::LV2_OK) a.mem.w32(a.ptr(1), static_cast<u32>(st));
  return SR(rc);
}

u64 sys_spu_thread_write_ls(Args& a) { return SR(S().thread_write_ls(a.u32_(0), a.u32_(1), a.u64_(2), a.u32_(3))); }
u64 sys_spu_thread_read_ls(Args& a) {
  if (!a.mem.is_mapped(a.ptr(2), 8)) return R(CELL_EFAULT);
  u64 v = 0;
  const s32 rc = S().thread_read_ls(a.u32_(0), a.u32_(1), &v, a.u32_(3));
  if (rc == spu::LV2_OK) a.mem.w64(a.ptr(2), v);
  return SR(rc);
}
u64 sys_spu_thread_write_spu_mb(Args& a) { return SR(S().thread_write_spu_mb(a.u32_(0), a.u32_(1))); }
u64 sys_spu_thread_write_snr(Args& a) { return SR(S().thread_write_snr(a.u32_(0), a.u32_(1), a.u32_(2))); }
u64 sys_spu_thread_set_spu_cfg(Args& a) { return SR(S().thread_set_spu_cfg(a.u32_(0), a.u64_(1))); }
u64 sys_spu_thread_get_spu_cfg(Args& a) {
  if (!a.mem.is_mapped(a.ptr(1), 8)) return R(CELL_EFAULT);
  u64 v = 0;
  const s32 rc = S().thread_get_spu_cfg(a.u32_(0), &v);
  if (rc == spu::LV2_OK) a.mem.w64(a.ptr(1), v);
  return SR(rc);
}
u64 sys_spu_thread_group_connect_event(Args& a) { return SR(S().group_connect_event(a.u32_(0), a.u32_(1), a.u32_(2))); }
u64 sys_spu_thread_group_disconnect_event(Args& a) { return SR(S().group_disconnect_event(a.u32_(0), a.u32_(1))); }
u64 sys_spu_thread_connect_event(Args& a) { return SR(S().thread_connect_event(a.u32_(0), a.u32_(1), a.u32_(2), a.u32_(3))); }
u64 sys_spu_thread_disconnect_event(Args& a) { return SR(S().thread_disconnect_event(a.u32_(0), a.u32_(1), a.u32_(2))); }
u64 sys_spu_thread_bind_queue(Args& a) { return SR(S().thread_bind_queue(a.u32_(0), a.u32_(1), a.u32_(2))); }
u64 sys_spu_thread_unbind_queue(Args& a) { return SR(S().thread_unbind_queue(a.u32_(0), a.u32_(1))); }
u64 sys_spu_thread_group_connect_event_all_threads(Args& a) {
  // (id, eq, u64 req, u8* spup)
  if (!a.mem.is_mapped(a.ptr(3), 1)) return R(CELL_EFAULT);
  u8 spup = 0;
  const s32 rc = S().group_connect_event_all_threads(a.u32_(0), a.u32_(1), a.u64_(2), &spup);
  if (rc == spu::LV2_OK) a.mem.w8(a.ptr(3), spup);
  return SR(rc);
}
u64 sys_spu_thread_group_disconnect_event_all_threads(Args& a) { return SR(S().group_disconnect_event_all_threads(a.u32_(0), a.u32_(1))); }
u64 sys_spu_thread_group_log(Args& a) {
  // (command, s32* status): logging of group scheduling is not modelled; report "off"
  const s32 cmd = a.s32_(0);
  if (cmd == 2 /* GET_STATUS */) {
    if (!a.mem.is_mapped(a.ptr(1), 4)) return R(CELL_EFAULT);
    a.mem.w32(a.ptr(1), 0);
  }
  return R(CELL_OK);
}

}  // namespace

spu::SpuSystem& spu_system() {
  std::lock_guard<std::mutex> lk(g_spu_m);
  if (!g_spu) {
    spu::SystemHost h;
    Runtime& r = Runtime::get();
    h.mem = r.mem.base();
    h.mem_size = Memory::kSize;
    h.is_mapped = [](u32 ea, u32 size) { return Runtime::get().mem.is_mapped(ea, size); };
    h.send_event = [](u32 q, u64 src, u64 d1, u64 d2, u64 d3) -> s32 {
      auto queue = Runtime::get().kernel.queues.get(q);
      if (!queue) return spu::LV2_ENOTCONN;
      KEvent e;
      e.source = src; e.data1 = d1; e.data2 = d2; e.data3 = d3;
      const s32 rc = queue->send(e);
      return rc == static_cast<s32>(CELL_EBUSY) ? spu::LV2_EAGAIN : rc;  // full queue: the SPU thread waits for room
    };
    h.receive_event = [](u32 q, u64 out[4], u64 timeout_us, s32& err) -> bool {
      err = 0;
      auto queue = Runtime::get().kernel.queues.get(q);
      if (!queue) { err = spu::LV2_EINVAL; return false; }
      KEvent e;
      if (timeout_us == 0) {
        const auto v = queue->try_receive(1);
        if (v.empty()) return false;
        e = v[0];
      } else {
        const s32 rc = queue->receive(e, timeout_us);
        if (rc == static_cast<s32>(CELL_ETIMEDOUT)) return false;
        if (rc != 0) { err = rc; return false; }
      }
      out[0] = e.source; out[1] = e.data1; out[2] = e.data2; out[3] = e.data3;
      return true;
    };
    h.queue_exists = [](u32 q) -> s32 { return Runtime::get().kernel.queues.get(q) ? 0 : spu::LV2_ESRCH; };
    h.event_flag_set_bit = [](u32 flag, u64 bit, bool) -> s32 {
      auto f = Runtime::get().kernel.flags.get(flag);
      return f ? f->set(1ull << bit) : spu::LV2_ESRCH;
    };
    h.log = [](const std::string& s) { log(LogLevel::Info, "[spu] %s", s.c_str()); };
    h.fatal = [](const std::string& s) { fatal("SPU: %s", s.c_str()); };
    g_spu.reset(new spu::SpuSystem(h));
  }
  return *g_spu;
}

void shutdown_spu() {
  shutdown_spurs();
  std::unique_ptr<spu::SpuSystem> dead;
  {
    std::lock_guard<std::mutex> lk(g_spu_m);
    dead = std::move(g_spu);
  }
  dead.reset();
}

void register_syscalls_spu(Runtime& r) {
  register_lib_spurs(r);
  SYSCALL(_sys_spu_image_import);
  SYSCALL(sys_spu_image_open);
  SYSCALL(_sys_spu_image_close);
  SYSCALL(_sys_spu_image_get_information);
  SYSCALL(_sys_spu_image_get_segments);
  SYSCALL(sys_spu_thread_group_create);
  SYSCALL(sys_spu_thread_group_destroy);
  SYSCALL(sys_spu_thread_group_start);
  SYSCALL(sys_spu_thread_group_suspend);
  SYSCALL(sys_spu_thread_group_resume);
  SYSCALL(sys_spu_thread_group_yield);
  SYSCALL(sys_spu_thread_group_terminate);
  SYSCALL(sys_spu_thread_group_join);
  SYSCALL(sys_spu_thread_group_set_priority);
  SYSCALL(sys_spu_thread_group_get_priority);
  SYSCALL(sys_spu_thread_initialize);
  SYSCALL(sys_spu_thread_set_argument);
  SYSCALL(sys_spu_thread_get_exit_status);
  SYSCALL(sys_spu_thread_write_ls);
  SYSCALL(sys_spu_thread_read_ls);
  SYSCALL(sys_spu_thread_write_spu_mb);
  SYSCALL(sys_spu_thread_write_snr);
  SYSCALL(sys_spu_thread_set_spu_cfg);
  SYSCALL(sys_spu_thread_get_spu_cfg);
  SYSCALL(sys_spu_thread_group_connect_event);
  SYSCALL(sys_spu_thread_group_disconnect_event);
  SYSCALL(sys_spu_thread_connect_event);
  SYSCALL(sys_spu_thread_disconnect_event);
  SYSCALL(sys_spu_thread_bind_queue);
  SYSCALL(sys_spu_thread_unbind_queue);
  SYSCALL(sys_spu_thread_group_connect_event_all_threads);
  SYSCALL(sys_spu_thread_group_disconnect_event_all_threads);
  SYSCALL(sys_spu_thread_group_log);
}

}  // namespace ps3rt
