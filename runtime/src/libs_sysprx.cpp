// sysPrxForUser: user-space part of the lv2 library (lwmutex, lwcond, thread helpers with TLS, process, prx, malloc helpers) and
// the generic forwarding of library functions that are plain syscall wrappers.
#include <algorithm>
#include <cstring>

#include "libs.hpp"

namespace ps3rt {
namespace {

Runtime& RT() { return Runtime::get(); }
Runtime::Libs& L() { return *Runtime::get().libs; }
Kernel& K() { return Runtime::get().kernel; }
inline u64 SR(s32 c) { return static_cast<u64>(static_cast<s64>(c)); }
u64 self() { return current_thread_id(); }

// sys_lwmutex_t: +0 owner, +4 waiter, +8 attribute, +12 recursive_count, +16 sleep_queue (kernel id), +20 pad
constexpr u32 kLwEmpty = 0xFFFFFFFF;

void lw_mirror(Memory& m, ea_t p, KMutex& k) {
  const u64 o = k.owner();
  m.w32(p + 0, o ? static_cast<u32>(o) : kLwEmpty);
  m.w32(p + 12, k.count() ? k.count() - 1 : 0);
}

u64 sys_lwmutex_create(Args& a) {
  // (sys_lwmutex_t*, attr*) attr: +0 protocol, +4 recursive (0x10 / 0x20)
  const ea_t p = a.ptr(0);
  if (!a.mem.is_mapped(p, 24) || !a.mem.is_mapped(a.ptr(1), 16)) return R(CELL_EFAULT);
  const u32 protocol = a.mem.r32(a.ptr(1)), rec = a.mem.r32(a.ptr(1) + 4);
  if (rec != 0x10 && rec != 0x20) return R(CELL_EINVAL);
  const u32 id = K().lwmutexes.add(std::make_shared<KMutex>(rec == 0x10));
  a.mem.fill(p, 0, 24);
  a.mem.w32(p, kLwEmpty);
  a.mem.w32(p + 8, protocol | rec);
  a.mem.w32(p + 16, id);
  return R(CELL_OK);
}

u64 sys_lwmutex_destroy(Args& a) {
  const ea_t p = a.ptr(0);
  auto m = K().lwmutexes.get(a.mem.r32(p + 16));
  if (!m) return R(CELL_ESRCH);
  if (m->busy()) return R(CELL_EBUSY);
  K().lwmutexes.remove(a.mem.r32(p + 16));
  m->kill();
  a.mem.w32(p + 16, 0xFFFFFFFF);
  return R(CELL_OK);
}

u64 sys_lwmutex_lock(Args& a) {
  const ea_t p = a.ptr(0);
  auto m = K().lwmutexes.get(a.mem.r32(p + 16));
  if (!m) return R(CELL_ESRCH);
  const s32 r = m->lock(self(), a.u64_(1));
  if (r == 0) lw_mirror(a.mem, p, *m);
  return SR(r);
}
u64 sys_lwmutex_trylock(Args& a) {
  const ea_t p = a.ptr(0);
  auto m = K().lwmutexes.get(a.mem.r32(p + 16));
  if (!m) return R(CELL_ESRCH);
  const s32 r = m->trylock(self());
  if (r == 0) lw_mirror(a.mem, p, *m);
  return SR(r);
}
u64 sys_lwmutex_unlock(Args& a) {
  const ea_t p = a.ptr(0);
  auto m = K().lwmutexes.get(a.mem.r32(p + 16));
  if (!m) return R(CELL_ESRCH);
  const s32 r = m->unlock(self());
  if (r == 0) lw_mirror(a.mem, p, *m);
  return SR(r);
}

// sys_lwcond_t: +0 lwmutex ea, +4 kernel cond id
u64 sys_lwcond_create(Args& a) {
  // (sys_lwcond_t*, sys_lwmutex_t*, attr*)
  const ea_t c = a.ptr(0), mp = a.ptr(1);
  if (!a.mem.is_mapped(c, 8) || !a.mem.is_mapped(mp, 24)) return R(CELL_EFAULT);
  auto m = K().lwmutexes.get(a.mem.r32(mp + 16));
  if (!m) return R(CELL_ESRCH);
  a.mem.w32(c, mp);
  a.mem.w32(c + 4, K().lwconds.add(std::make_shared<KCond>(m)));
  return R(CELL_OK);
}
u64 sys_lwcond_destroy(Args& a) {
  auto c = K().lwconds.get(a.mem.r32(a.ptr(0) + 4));
  if (!c) return R(CELL_ESRCH);
  if (c->busy()) return R(CELL_EBUSY);
  K().lwconds.remove(a.mem.r32(a.ptr(0) + 4));
  c->kill();
  return R(CELL_OK);
}
u64 sys_lwcond_wait(Args& a) {
  const ea_t cp = a.ptr(0);
  auto c = K().lwconds.get(a.mem.r32(cp + 4));
  if (!c) return R(CELL_ESRCH);
  const ea_t mp = a.mem.r32(cp);
  const s32 r = c->wait(self(), a.u64_(1));
  lw_mirror(a.mem, mp, c->mutex());
  return SR(r);
}
u64 sys_lwcond_signal(Args& a) {
  auto c = K().lwconds.get(a.mem.r32(a.ptr(0) + 4));
  return c ? SR(c->signal()) : R(CELL_ESRCH);
}
u64 sys_lwcond_signal_all(Args& a) {
  auto c = K().lwconds.get(a.mem.r32(a.ptr(0) + 4));
  return c ? SR(c->signal_all()) : R(CELL_ESRCH);
}
u64 sys_lwcond_signal_to(Args& a) {
  auto c = K().lwconds.get(a.mem.r32(a.ptr(0) + 4));
  return c ? SR(c->signal_to(a.u64_(1))) : R(CELL_ESRCH);
}

// ---- TLS and threads ----

ea_t alloc_tls() {
  Runtime::Libs::SysPrx& s = L().sysprx;
  const u32 size = s.tls_memsz + 0x30 + 0x10;
  const ea_t block = L().libc.heap.alloc(size, 0x10);
  if (!block) return 0;
  Memory& m = RT().mem;
  m.fill(block, 0, size);
  if (s.tls_filesz) {
    std::vector<u8> img(s.tls_filesz);
    m.read(s.tls_image, img.data(), s.tls_filesz);
    m.write(block + 0x30, img.data(), s.tls_filesz);
  }
  return block;
}

u64 sys_initialize_tls(Args& a) {
  // (u64 main_thread_id, u32 tls_seg_addr, u32 tls_seg_size, u32 tls_mem_size)
  Runtime::Libs::SysPrx& s = L().sysprx;
  {
    std::lock_guard<std::mutex> lk(s.m);
    if (s.tls_ready) return R(CELL_OK);
    s.tls_image = a.ptr(1);
    s.tls_filesz = a.u32_(2);
    s.tls_memsz = a.u32_(3);
    s.tls_ready = true;
  }
  const ea_t block = alloc_tls();
  if (!block) fatal("sys_initialize_tls: out of memory");
  a.ctx.r[13].u64 = block + 0x7030;
  L().main_tls = static_cast<ea_t>(a.ctx.r[13].u64);
  if (auto* t = Kernel::current_thread()) t->tls = L().main_tls;
  return R(CELL_OK);
}

u64 sys_ppu_thread_create(Args& a) {
  // (u64* thread_id, u32 entry_opd, u64 arg, s32 prio, u32 stacksize, u64 flags, const char* name)
  const ea_t out = a.ptr(0);
  if (!a.mem.is_mapped(out, 8)) return R(CELL_EFAULT);
  ea_t tls = 0, block = 0;
  if (L().sysprx.tls_ready) {
    block = alloc_tls();
    if (!block) return R(CELL_ENOMEM);
    tls = block + 0x7030;
  }
  u32 err = 0;
  const std::string name = a.ptr(6) ? a.mem.read_cstr(a.ptr(6), 27) : std::string();
  auto t = K().create_thread(a.u32_(1), a.u64_(2), 0, a.s32_(3), a.u32_(4), tls, name, &err);
  if (!t) {
    if (block) L().libc.heap.free(block);
    return R(err);
  }
  t->tls_block = block;
  t->detached = (a.u64_(5) & 1) == 0;
  a.mem.w64(out, t->id);
  const s32 r = K().start_thread(t->id);
  return SR(r);
}

u64 sys_ppu_thread_get_id(Args& a) {
  if (!a.mem.is_mapped(a.ptr(0), 8)) return R(CELL_EFAULT);
  a.mem.w64(a.ptr(0), a.ctx.thread_id);
  return R(CELL_OK);
}

u64 sys_ppu_thread_exit(Args& a) {
  const u64 code = a.u64_(0);
  std::vector<ea_t> fns;
  {
    std::lock_guard<std::mutex> lk(L().sysprx.m);
    fns = L().sysprx.atexit_funcs;
  }
  for (auto it = fns.rbegin(); it != fns.rend(); ++it) call_guest(a.ctx, *it);
  throw ThreadExit{code};
}

u64 sys_ppu_thread_once(Args& a) {
  // (u32* ctrl, void (*init)()) ctrl: 0 = not run, 1 = done
  static std::mutex once_m;
  std::lock_guard<std::mutex> lk(once_m);
  if (!a.mem.is_mapped(a.ptr(0), 4)) return R(CELL_EFAULT);
  if (a.mem.r32(a.ptr(0)) == 0) {
    call_guest(a.ctx, a.ptr(1));
    a.mem.w32(a.ptr(0), 1);
  }
  return R(CELL_OK);
}

u64 sys_ppu_thread_register_atexit(Args& a) {
  std::lock_guard<std::mutex> lk(L().sysprx.m);
  L().sysprx.atexit_funcs.push_back(a.ptr(0));
  return R(CELL_OK);
}

// ---- process, time, misc ----

u64 sys_process_exit(Args& a) { RT().exit_process(a.s32_(0)); }
u64 sys_time_get_system_time(Args&) { return system_time_us(); }
u64 sys_process_is_stack(Args& a) {
  const ea_t p = a.ptr(0);
  return (p >= map::kStacks && p < map::kStacks + map::kStacksSize) ? 1 : 0;
}
u64 ret_ok(Args&) { return R(CELL_OK); }
u64 sys_get_random_number(Args& a) {
  // (u8* buf, u64 size)
  const u64 n = a.u64_(1);
  if (n > 0x1000) return R(CELL_EINVAL);
  Args b{a.ctx, a.mem};
  a.ctx.r[3].u64 = 2;  // package id of the random number generator
  a.ctx.r[4].u64 = a.ptr(0);
  a.ctx.r[5].u64 = n;
  return find_syscall(865)(b);
}
u64 console_write(Args& a) {
  const u32 len = a.u32_(1);
  if (len && !a.mem.is_mapped(a.ptr(0), len)) return R(CELL_EFAULT);
  const std::string s(reinterpret_cast<const char*>(a.mem.base() + a.ptr(0)), len);
  Runtime& r = RT();
  if (r.tty_sink) r.tty_sink(s);
  else log(LogLevel::Info, "[tty] %s", s.c_str());
  return R(CELL_OK);
}

// ---- prx ----

u64 sys_prx_load_module(Args& a) { return find_syscall(480)(a); }
u64 sys_prx_start_module(Args& a) {
  // (id, args(u32), argp, s32* result, flags, opt*): runs module_start; the module's return value goes to *result
  LoadedModule* m = RT().find_module_by_id(a.u32_(0));
  if (!m) return R(CELL_ESRCH);
  const s32 res = RT().start_module(*m, a.ctx, a.u32_(1), a.ptr(2));
  if (a.ptr(3) && a.mem.is_mapped(a.ptr(3), 4)) a.mem.w32(a.ptr(3), static_cast<u32>(res));
  return R(CELL_OK);
}
u64 sys_prx_stop_module(Args& a) {
  if (a.ptr(3) && a.mem.is_mapped(a.ptr(3), 4)) a.mem.w32(a.ptr(3), 0);
  return R(CELL_OK);
}
u64 sys_prx_register_library(Args&) { return R(CELL_OK); }
u64 sys_prx_get_module_id_by_name(Args& a) { return find_syscall(496)(a); }

// ---- SPU image library: wrappers of _sys_spu_image_import / _sys_spu_image_close ----

SyscallFn syscall_by_name(const char* name) {
  for (u32 n = 1; n < 1024; ++n)
    if (std::strcmp(syscall_name(n), name) == 0) return find_syscall(n);
  return nullptr;
}
// Size of an SPU ELF in memory: the end of the furthest program header, section header table or segment.
u32 spu_elf_size(const Memory& m, ea_t p) {
  if (!m.is_mapped(p, 0x34)) return 0;
  u32 end = std::max<u32>(m.r32(p + 28) + 32u * m.r16(p + 44), m.r32(p + 32) + 40u * m.r16(p + 48));
  const u32 phoff = m.r32(p + 28), phentsize = m.r16(p + 42), phnum = m.r16(p + 44);
  for (u32 i = 0; i < phnum; i++) {
    const ea_t ph = p + phoff + i * phentsize;
    if (!m.is_mapped(ph, 32)) return 0;
    end = std::max(end, m.r32(ph + 4) + m.r32(ph + 16));
  }
  return end;
}
u64 sys_spu_image_import(Args& a) {
  // (sys_spu_image*, const void* elf, u32 type)
  const SyscallFn fn = syscall_by_name("_sys_spu_image_import");
  if (!fn) return R(CELL_ENOSYS);
  a.ctx.r[5].u64 = spu_elf_size(a.mem, a.ptr(1));
  a.ctx.r[6].u64 = a.u32_(2);
  return fn(a);
}
u64 sys_spu_image_close(Args& a) {
  const SyscallFn fn = syscall_by_name("_sys_spu_image_close");
  return fn ? fn(a) : R(CELL_ENOSYS);
}

// ---- abort entries ----
// (registered with add_abort below)

// Forwards a library function to the syscall of the same name (HleEntry::aux holds the SyscallFn).
void hle_syscall_wrapper(PPCContext& ctx, uint8_t*) {
  const HleEntry* e = reinterpret_cast<const HleEntry*>(ctx.user[3]);
  Args a{ctx, RT().mem};
  ctx.r[3].u64 = reinterpret_cast<SyscallFn>(e->aux)(a);
}

void add_sc_wrapper(Hle& h, const char* lib, const char* name) {
  SyscallFn fn = nullptr;
  for (u32 n = 1; n < 1024; ++n)
    if (std::strcmp(syscall_name(n), name) == 0) fn = find_syscall(n);
  if (!fn) {
    h.add_abort(lib, name, "lv2 syscall wrapper: the syscall behind it is not implemented");
    return;
  }
  h.add(lib, name, &hle_syscall_wrapper);
  h.by_nid(nid_of(name))->aux = reinterpret_cast<void*>(fn);
}

// ---- sys_fs library (cellFs*): the same bodies as the syscalls ----

u64 cellFsOpen(Args& a) { return sc_fs_open(a); }
u64 cellFsSdataOpen(Args& a) { return sc_fs_open(a); }  // SDATA wrapping is not applied: the file is read as it is
u64 cellFsRead(Args& a) { return sc_fs_read(a); }
u64 cellFsWrite(Args& a) { return sc_fs_write(a); }
u64 cellFsClose(Args& a) { return sc_fs_close(a); }
u64 cellFsOpendir(Args& a) { return sc_fs_opendir(a); }
u64 cellFsReaddir(Args& a) { return sc_fs_readdir(a); }
u64 cellFsClosedir(Args& a) { return sc_fs_closedir(a); }
u64 cellFsStat(Args& a) { return sc_fs_stat(a); }
u64 cellFsFstat(Args& a) { return sc_fs_fstat(a); }
u64 cellFsMkdir(Args& a) { return sc_fs_mkdir(a); }
u64 cellFsRmdir(Args& a) { return sc_fs_rmdir(a); }
u64 cellFsUnlink(Args& a) { return sc_fs_unlink(a); }
u64 cellFsRename(Args& a) { return sc_fs_rename(a); }
u64 cellFsLseek(Args& a) { return sc_fs_lseek(a); }
u64 cellFsFsync(Args& a) { return sc_fs_fsync(a); }
u64 cellFsFtruncate(Args& a) { return sc_fs_ftruncate(a); }
u64 cellFsTruncate(Args& a) { return sc_fs_truncate(a); }
u64 cellFsGetFreeSize(Args& a) {
  // (path, u32* block_size, u64* free_block_count)
  if (!a.ptr(1) || !a.ptr(2) || !a.mem.is_mapped(a.ptr(1), 4) || !a.mem.is_mapped(a.ptr(2), 8)) return R(CELL_EFAULT);
  u64 f = 0, t = 0;
  const u32 r = RT().vfs.disk_free(a.mem.read_cstr(a.ptr(0), 1024), &f, &t);
  if (r != CELL_OK) return R(r);
  a.mem.w32(a.ptr(1), 4096);
  a.mem.w64(a.ptr(2), f / 4096);
  return R(CELL_OK);
}

}  // namespace

void register_lib_sysprx(Runtime& r) {
  Hle& h = r.hle;
  const char* L1 = "sysPrxForUser";
  HLE_ADD(h, L1, sys_lwmutex_create);
  HLE_ADD(h, L1, sys_lwmutex_destroy);
  HLE_ADD(h, L1, sys_lwmutex_lock);
  HLE_ADD(h, L1, sys_lwmutex_trylock);
  HLE_ADD(h, L1, sys_lwmutex_unlock);
  HLE_ADD(h, L1, sys_lwcond_create);
  HLE_ADD(h, L1, sys_lwcond_destroy);
  HLE_ADD(h, L1, sys_lwcond_wait);
  HLE_ADD(h, L1, sys_lwcond_signal);
  HLE_ADD(h, L1, sys_lwcond_signal_all);
  HLE_ADD(h, L1, sys_lwcond_signal_to);
  HLE_ADD(h, L1, sys_initialize_tls);
  HLE_ADD(h, L1, sys_ppu_thread_create);
  HLE_ADD(h, L1, sys_ppu_thread_get_id);
  HLE_ADD(h, L1, sys_ppu_thread_exit);
  HLE_ADD(h, L1, sys_ppu_thread_once);
  HLE_ADD(h, L1, sys_ppu_thread_register_atexit);
  HLE_ADD(h, L1, sys_process_exit);
  HLE_ADD(h, L1, sys_time_get_system_time);
  HLE_ADD(h, L1, sys_process_is_stack);
  HLE_ADD(h, L1, sys_get_random_number);
  HLE_ADD(h, L1, console_write);
  HLE_ADD(h, L1, sys_prx_load_module);
  HLE_ADD(h, L1, sys_prx_start_module);
  HLE_ADD(h, L1, sys_prx_stop_module);
  HLE_ADD(h, L1, sys_prx_register_library);
  HLE_ADD(h, L1, sys_prx_get_module_id_by_name);
  HLE_ADD(h, L1, sys_spu_image_import);
  HLE_ADD(h, L1, sys_spu_image_close);
  h.add(L1, "sys_prx_unload_module", hle_thunk<ret_ok>);
  h.add(L1, "_sys_process_atexitspawn", hle_thunk<ret_ok>);
  h.add(L1, "_sys_process_at_Exitspawn", hle_thunk<ret_ok>);
  h.add(L1, "_sys_spu_printf_initialize", hle_thunk<ret_ok>);
  h.add(L1, "_sys_spu_printf_finalize", hle_thunk<ret_ok>);
  h.add_abort(L1, "sys_prx_exitspawn_with_level", "spawning another process is not supported");
  h.add_abort(L1, "sys_game_process_exitspawn2", "spawning another process is not supported");
  h.add_abort(L1, "sys_game_process_exitspawn", "spawning another process is not supported");
  h.add_abort(L1, "sys_process_exit2", "unsupported");

  // Library functions that are exactly the lv2 syscall of the same name.
  for (const char* n :
       {"sys_mutex_create", "sys_mutex_destroy", "sys_mutex_lock", "sys_mutex_trylock", "sys_mutex_unlock", "sys_cond_create",
        "sys_cond_destroy", "sys_cond_wait", "sys_cond_signal", "sys_cond_signal_all", "sys_cond_signal_to", "sys_semaphore_create",
        "sys_semaphore_destroy", "sys_semaphore_wait", "sys_semaphore_trywait", "sys_semaphore_post", "sys_semaphore_get_value",
        "sys_rwlock_create", "sys_rwlock_destroy", "sys_rwlock_rlock", "sys_rwlock_tryrlock", "sys_rwlock_runlock", "sys_rwlock_wlock",
        "sys_rwlock_trywlock", "sys_rwlock_wunlock", "sys_event_queue_create", "sys_event_queue_destroy", "sys_event_queue_receive",
        "sys_event_queue_tryreceive", "sys_event_queue_drain", "sys_event_port_create", "sys_event_port_destroy",
        "sys_event_port_connect_local", "sys_event_port_disconnect", "sys_event_port_send", "sys_event_flag_create",
        "sys_event_flag_destroy", "sys_event_flag_wait", "sys_event_flag_trywait", "sys_event_flag_set", "sys_event_flag_clear",
        "sys_event_flag_get", "sys_event_flag_cancel", "sys_timer_create", "sys_timer_destroy", "sys_timer_connect_event_queue",
        "sys_timer_disconnect_event_queue", "sys_timer_stop", "sys_timer_usleep", "sys_timer_sleep", "sys_memory_allocate",
        "sys_memory_free", "sys_memory_get_user_memory_size", "sys_memory_container_create", "sys_memory_container_destroy",
        "sys_memory_container_get_size", "sys_memory_allocate_from_container", "sys_mmapper_allocate_address",
        "sys_mmapper_free_address", "sys_mmapper_allocate_shared_memory", "sys_mmapper_free_shared_memory",
        "sys_mmapper_map_shared_memory", "sys_mmapper_unmap_shared_memory", "sys_mmapper_search_and_map", "sys_vm_memory_map",
        "sys_vm_unmap", "sys_ppu_thread_join", "sys_ppu_thread_detach", "sys_ppu_thread_set_priority", "sys_ppu_thread_get_priority",
        "sys_ppu_thread_get_stack_information", "sys_ppu_thread_rename", "sys_ppu_thread_yield", "sys_process_getpid",
        "sys_process_getppid", "sys_process_get_sdk_version", "sys_time_get_current_time", "sys_time_get_timebase_frequency",
        "sys_time_get_timezone", "sys_time_get_rtc", "sys_ss_random_number_generator"})
    add_sc_wrapper(h, L1, n);
  add_sc_wrapper(h, L1, "sys_tty_write");

  const char* FS = "sys_fs";
  HLE_ADD(h, FS, cellFsOpen); HLE_ADD(h, FS, cellFsSdataOpen); HLE_ADD(h, FS, cellFsRead); HLE_ADD(h, FS, cellFsWrite);
  HLE_ADD(h, FS, cellFsClose); HLE_ADD(h, FS, cellFsOpendir); HLE_ADD(h, FS, cellFsReaddir); HLE_ADD(h, FS, cellFsClosedir);
  HLE_ADD(h, FS, cellFsStat); HLE_ADD(h, FS, cellFsFstat); HLE_ADD(h, FS, cellFsMkdir); HLE_ADD(h, FS, cellFsRmdir);
  HLE_ADD(h, FS, cellFsUnlink); HLE_ADD(h, FS, cellFsRename); HLE_ADD(h, FS, cellFsLseek); HLE_ADD(h, FS, cellFsFsync);
  HLE_ADD(h, FS, cellFsFtruncate); HLE_ADD(h, FS, cellFsTruncate); HLE_ADD(h, FS, cellFsGetFreeSize);
  for (const char* n : {"cellFsAioInit", "cellFsAioFinish", "cellFsAioRead", "cellFsAioWrite", "cellFsStReadInit", "cellFsStReadStart"})
    h.add_abort(FS, n, "asynchronous / streaming file I/O is not implemented");
}

}  // namespace ps3rt
