// lv2 syscalls: process, PPU threads, time, memory, mmapper, vm, tty, random, prx.
#include <chrono>
#include <cstring>
#include <random>
#include <thread>

#include "internal.hpp"
#include "ps3rt/timed_wait.hpp"
#include "libs.hpp"

namespace ps3rt {
namespace {

Runtime& RT() { return Runtime::get(); }

// ---- process ----

u64 sys_process_getpid(Args&) { return 1; }
u64 sys_process_getppid(Args&) { return 0; }

u64 sys_process_get_sdk_version(Args& a) {
  // (pid, u32* version)
  if (!a.mem.is_mapped(a.ptr(1), 4)) return R(CELL_EFAULT);
  a.mem.w32(a.ptr(1), RT().param.sdk_version);
  return R(CELL_OK);
}

u64 sys_process_exit(Args& a) { RT().exit_process(a.s32_(0)); }

u64 _sys_process_get_paramsfo(Args& a) {
  // 64 bytes: a zero byte followed by the title id (the form the libraries expect)
  const ea_t buf = a.ptr(0);
  if (!a.mem.is_mapped(buf, 0x40)) return R(CELL_EFAULT);
  a.mem.fill(buf, 0, 0x40);
  const std::string t = RT().game_title_id().substr(0, 9);
  a.mem.write(buf + 1, t.data(), t.size());
  return R(CELL_OK);
}

// ---- PPU threads ----

u64 _sys_ppu_thread_exit(Args& a) { throw ThreadExit{a.u64_(0)}; }

// Games spin on yield (lock; check; unlock; yield) waiting for another thread. On the console the yielding thread gives its core to
// the other thread; here every guest thread has its own host core, so a long run of yields is turned into short sleeps instead of
// burning the core (about 1M yields per second were measured in the title and movie code).
u64 sys_ppu_thread_yield(Args&) {
  static thread_local u32 run = 0;
  if ((++run & 15) == 0) std::this_thread::sleep_for(std::chrono::microseconds(50));
  else std::this_thread::yield();
  return R(CELL_OK);
}

u64 sys_ppu_thread_join(Args& a) {
  u64 code = 0;
  const s32 r = RT().kernel.join_thread(a.u64_(0), &code);
  if (r == 0 && a.ptr(1)) a.mem.w64(a.ptr(1), code);
  return R(static_cast<u32>(r));
}

u64 sys_ppu_thread_detach(Args& a) { return R(static_cast<u32>(RT().kernel.detach_thread(a.u64_(0)))); }

u64 sys_ppu_thread_get_join_state(Args& a) {
  // (s32* isjoinable)
  if (!a.mem.is_mapped(a.ptr(0), 4)) return R(CELL_EFAULT);
  auto* t = Kernel::current_thread();
  a.mem.w32(a.ptr(0), t && !t->detached ? 1 : 0);
  return R(CELL_OK);
}

u64 sys_ppu_thread_set_priority(Args& a) {
  auto t = RT().kernel.thread(a.u64_(0));
  if (!t) return R(CELL_ESRCH);
  if (a.s32_(1) < 0 || a.s32_(1) > 3071) return R(CELL_EINVAL);
  t->prio = a.s32_(1);
  return R(CELL_OK);
}

u64 sys_ppu_thread_get_priority(Args& a) {
  auto t = RT().kernel.thread(a.u64_(0));
  if (!t) return R(CELL_ESRCH);
  if (!a.mem.is_mapped(a.ptr(1), 4)) return R(CELL_EFAULT);
  a.mem.w32(a.ptr(1), static_cast<u32>(t->prio));
  return R(CELL_OK);
}

u64 sys_ppu_thread_get_stack_information(Args& a) {
  // (sys_ppu_thread_stack_t* { u32 addr; u32 size })
  auto* t = Kernel::current_thread();
  if (!t) return R(CELL_ESRCH);
  if (!a.mem.is_mapped(a.ptr(0), 8)) return R(CELL_EFAULT);
  a.mem.w32(a.ptr(0), t->stack_addr);
  a.mem.w32(a.ptr(0) + 4, t->stack_size);
  return R(CELL_OK);
}

u64 sys_ppu_thread_rename(Args& a) {
  auto t = RT().kernel.thread(a.u64_(0));
  if (!t) return R(CELL_ESRCH);
  t->name = a.mem.read_cstr(a.ptr(1), 27);
  return R(CELL_OK);
}

u64 sys_ppu_thread_start(Args& a) { return R(static_cast<u32>(RT().kernel.start_thread(a.u64_(0)))); }

u64 _sys_ppu_thread_create(Args& a) {
  // (u64* thread_id, {u32 entry_opd; u32 tls}* param, u64 arg, u64 unk, s32 prio, u32 stacksize, u64 flags, char* name)
  const ea_t out = a.ptr(0), param = a.ptr(1);
  if (!a.mem.is_mapped(out, 8) || !a.mem.is_mapped(param, 8)) return R(CELL_EFAULT);
  const u32 stack = a.u32_(5);
  if (stack < 0x4000 || stack > 0x10000000) return R(CELL_EINVAL);
  u32 err = 0;
  const std::string name = a.ptr(7) ? a.mem.read_cstr(a.ptr(7), 27) : std::string();
  auto t = RT().kernel.create_thread(a.mem.r32(param), a.u64_(2), a.u64_(3), a.s32_(4), stack, a.mem.r32(param + 4), name, &err);
  if (!t) return R(err);
  t->detached = (a.u64_(6) & 1) == 0;  // not joinable: released when it ends
  a.mem.w64(out, t->id);
  return R(CELL_OK);
}

// ---- time ----

u64 sys_time_get_rtc(Args& a) {
  // 100 ns ... the rtc tick is a microsecond count since 0001-01-01
  if (!a.mem.is_mapped(a.ptr(0), 8)) return R(CELL_EFAULT);
  const auto now = std::chrono::system_clock::now().time_since_epoch();
  const u64 us = static_cast<u64>(std::chrono::duration_cast<std::chrono::microseconds>(now).count());
  a.mem.w64(a.ptr(0), us + 62135596800ull * 1000000ull);
  return R(CELL_OK);
}

u64 sys_timer_usleep(Args& a) {
  precise_sleep(std::chrono::microseconds(scaled_host_us(a.u64_(0))));
  return R(CELL_OK);
}
u64 sys_timer_sleep(Args& a) {
  std::this_thread::sleep_for(std::chrono::microseconds(scaled_host_us(static_cast<u64>(a.u32_(0)) * 1000000ull)));
  return R(CELL_OK);
}
u64 sys_time_get_timezone(Args& a) {
  if (a.ptr(0)) a.mem.w32(a.ptr(0), 0);
  if (a.ptr(1)) a.mem.w32(a.ptr(1), 0);
  return R(CELL_OK);
}
u64 sys_time_get_current_time(Args& a) {
  if (!a.mem.is_mapped(a.ptr(0), 8) || !a.mem.is_mapped(a.ptr(1), 8)) return R(CELL_EFAULT);
  const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
  a.mem.w64(a.ptr(0), static_cast<u64>(ns / 1000000000));
  a.mem.w64(a.ptr(1), static_cast<u64>(ns % 1000000000));
  return R(CELL_OK);
}
u64 sys_time_get_timebase_frequency(Args&) { return kTimebaseFrequency; }
u64 sys_time_get_system_time(Args&) { return system_time_us(); }

// ---- memory ----

u32 page_size_of(u64 flags) { return (flags & 0xF00) == 0x200 ? 0x10000u : 0x100000u; }

u64 sys_memory_allocate(Args& a) {
  // (size, flags, u32* addr)
  const u32 size = a.u32_(0);
  const u32 page = page_size_of(a.u64_(1));
  if (size == 0 || size % page) return R(CELL_EALIGN);
  if (!a.mem.is_mapped(a.ptr(2), 4)) return R(CELL_EFAULT);
  Runtime& r = RT();
  const ea_t p = r.kernel.user_mem.alloc(size, page);
  if (!p) return R(CELL_ENOMEM);
  r.mem.map(p, size);
  r.mem.fill(p, 0, size);
  a.mem.w32(a.ptr(2), p);
  return R(CELL_OK);
}

u64 sys_memory_free(Args& a) {
  const u32 size = RT().kernel.user_mem.free(a.ptr(0));
  if (!size) return R(CELL_EINVAL);
  RT().mem.unmap(a.ptr(0), size);
  return R(CELL_OK);
}

u64 sys_memory_allocate_from_container(Args& a) {
  // (size, cid, flags, u32* addr)
  const u32 size = a.u32_(0);
  const u32 page = page_size_of(a.u64_(2));
  if (size == 0 || size % page) return R(CELL_EALIGN);
  if (!a.mem.is_mapped(a.ptr(3), 4)) return R(CELL_EFAULT);
  Runtime& r = RT();
  const ea_t p = r.kernel.user_mem.alloc(size, page);
  if (!p) return R(CELL_ENOMEM);
  r.mem.map(p, size);
  r.mem.fill(p, 0, size);
  a.mem.w32(a.ptr(3), p);
  return R(CELL_OK);
}

u64 sys_memory_get_user_memory_size(Args& a) {
  if (!a.mem.is_mapped(a.ptr(0), 8)) return R(CELL_EFAULT);
  a.mem.w32(a.ptr(0), map::kUserMemSize);
  a.mem.w32(a.ptr(0) + 4, RT().kernel.user_mem.free_bytes());
  return R(CELL_OK);
}

struct Container {
  u32 size;
};
std::mutex g_cont_m;
std::map<u32, Container> g_containers;
u32 g_next_container = 0x3F000001;

u64 sys_memory_container_create(Args& a) {
  // (u32* cid, size)
  if (!a.mem.is_mapped(a.ptr(0), 4)) return R(CELL_EFAULT);
  std::lock_guard<std::mutex> lk(g_cont_m);
  const u32 id = g_next_container++;
  g_containers[id] = {a.u32_(1)};
  a.mem.w32(a.ptr(0), id);
  return R(CELL_OK);
}
u64 sys_memory_container_destroy(Args& a) {
  std::lock_guard<std::mutex> lk(g_cont_m);
  return g_containers.erase(a.u32_(0)) ? R(CELL_OK) : R(CELL_ESRCH);
}
u64 sys_memory_container_get_size(Args& a) {
  // (mem_info* {total, available}, cid)
  std::lock_guard<std::mutex> lk(g_cont_m);
  auto it = g_containers.find(a.u32_(1));
  if (it == g_containers.end()) return R(CELL_ESRCH);
  if (!a.mem.is_mapped(a.ptr(0), 8)) return R(CELL_EFAULT);
  a.mem.w32(a.ptr(0), it->second.size);
  a.mem.w32(a.ptr(0) + 4, it->second.size);
  return R(CELL_OK);
}

// ---- mmapper / vm ----

u64 sys_mmapper_allocate_address(Args& a) {
  // (size, flags, alignment, u32* alloc_addr)
  const u32 size = a.u32_(0), align = a.u32_(2);
  if (size == 0 || align == 0 || (align & (align - 1)) || size % 0x10000) return R(CELL_EALIGN);
  if (!a.mem.is_mapped(a.ptr(3), 4)) return R(CELL_EFAULT);
  const ea_t p = RT().kernel.mmapper.alloc(size, std::max<u32>(align, 0x10000));
  if (!p) return R(CELL_ENOMEM);
  a.mem.w32(a.ptr(3), p);
  return R(CELL_OK);
}
u64 sys_mmapper_allocate_fixed_address(Args&) { return R(CELL_OK); }
u64 sys_mmapper_free_address(Args& a) {
  if (!RT().kernel.mmapper.free(a.ptr(0))) return R(CELL_EINVAL);
  return R(CELL_OK);
}
u64 sys_mmapper_enable_page_fault_notification(Args&) { return R(CELL_OK); }
u64 sys_mmapper_change_address_access_right(Args&) { return R(CELL_OK); }

u64 alloc_shm(Args& a, u32 size, ea_t out) {
  if (size == 0 || size % 0x10000) return R(CELL_EALIGN);
  if (!a.mem.is_mapped(out, 4)) return R(CELL_EFAULT);
  auto s = std::make_shared<KSharedMemory>();
  s->size = size;
  a.mem.w32(out, RT().kernel.shm.add(s));
  return R(CELL_OK);
}
u64 sys_mmapper_allocate_shared_memory(Args& a) { return alloc_shm(a, a.u32_(1), a.ptr(3)); }  // (ipc_key, size, flags, u32* mem_id)
u64 sys_mmapper_allocate_shared_memory_from_container(Args& a) { return alloc_shm(a, a.u32_(1), a.ptr(4)); }  // (key, size, cid, flags, id*)
u64 sys_mmapper_free_shared_memory(Args& a) {
  auto s = RT().kernel.shm.remove(a.u32_(0));
  if (!s) return R(CELL_ESRCH);
  if (s->mapped_at) return R(CELL_EBUSY);
  return R(CELL_OK);
}
u64 sys_mmapper_map_shared_memory(Args& a) {
  // (addr, mem_id, flags)
  auto s = RT().kernel.shm.get(a.u32_(1));
  if (!s) return R(CELL_ESRCH);
  if (s->mapped_at) return R(CELL_EBUSY);
  const ea_t addr = a.ptr(0);
  RT().mem.map(addr, s->size);
  if (!s->saved.empty()) RT().mem.write(addr, s->saved.data(), s->saved.size());
  s->mapped_at = addr;
  return R(CELL_OK);
}
u64 sys_mmapper_search_and_map(Args& a) {
  // (start_addr, mem_id, flags, u32* alloc_addr)
  auto s = RT().kernel.shm.get(a.u32_(1));
  if (!s) return R(CELL_ESRCH);
  if (s->mapped_at) return R(CELL_EBUSY);
  if (!a.mem.is_mapped(a.ptr(3), 4)) return R(CELL_EFAULT);
  const ea_t addr = RT().kernel.mmapper.alloc(s->size, 0x10000);
  if (!addr) return R(CELL_ENOMEM);
  RT().mem.map(addr, s->size);
  if (!s->saved.empty()) RT().mem.write(addr, s->saved.data(), s->saved.size());
  s->mapped_at = addr;
  a.mem.w32(a.ptr(3), addr);
  return R(CELL_OK);
}
u64 sys_mmapper_unmap_shared_memory(Args& a) {
  // (addr, u32* mem_id)
  const ea_t addr = a.ptr(0);
  if (!a.mem.is_mapped(a.ptr(1), 4)) return R(CELL_EFAULT);
  std::shared_ptr<KSharedMemory> found;
  u32 found_id = 0;
  RT().kernel.shm.for_each([&](u32 id, const std::shared_ptr<KSharedMemory>& s) {
    if (s->mapped_at == addr) {
      found = s;
      found_id = id;
    }
  });
  if (!found) return R(CELL_EINVAL);
  found->saved.resize(found->size);
  RT().mem.read(addr, found->saved.data(), found->size);
  RT().mem.unmap(addr, found->size);
  found->mapped_at = 0;
  a.mem.w32(a.ptr(1), found_id);
  return R(CELL_OK);
}

u64 sys_vm_memory_map(Args& a) {
  // (vsize, psize, cid, flags, policy, u32* addr)
  const u32 vsize = a.u32_(0);
  if (vsize == 0 || vsize % 0x100000) return R(CELL_EALIGN);
  if (!a.mem.is_mapped(a.ptr(5), 4)) return R(CELL_EFAULT);
  const ea_t p = RT().kernel.mmapper.alloc(vsize, 0x100000);
  if (!p) return R(CELL_ENOMEM);
  RT().mem.map(p, vsize);
  a.mem.w32(a.ptr(5), p);
  return R(CELL_OK);
}
u64 sys_vm_unmap(Args& a) {
  const u32 size = RT().kernel.mmapper.free(a.ptr(0));
  if (!size) return R(CELL_EINVAL);
  RT().mem.unmap(a.ptr(0), size);
  return R(CELL_OK);
}
// Pages are always resident and there is no swap: these succeed without doing anything.
u64 sys_vm_noop(Args&) { return R(CELL_OK); }

// ---- tty, random ----

u64 sys_tty_write(Args& a) {
  // (ch, const char* buf, len, u32* nwritten)
  const u32 len = a.u32_(2);
  if (len && !a.mem.is_mapped(a.ptr(1), len)) return R(CELL_EFAULT);
  std::string s(reinterpret_cast<const char*>(a.mem.base() + a.ptr(1)), len);
  Runtime& r = RT();
  if (r.tty_sink) r.tty_sink(s);
  else log(LogLevel::Info, "[tty] %s", s.c_str());
  if (a.ptr(3)) a.mem.w32(a.ptr(3), len);
  return R(CELL_OK);
}
u64 sys_tty_read(Args& a) {
  if (a.ptr(3)) a.mem.w32(a.ptr(3), 0);
  return R(CELL_OK);
}

u64 sys_ss_random_number_generator(Args& a) {
  // (pkg_id, u8* buf, size)
  const u32 n = a.u32_(2);
  if (a.u32_(0) != 2) return R(CELL_ENOSYS);
  if (n && !a.mem.is_mapped(a.ptr(1), n)) return R(CELL_EFAULT);
  static std::mutex m;
  static std::mt19937_64 gen{std::random_device{}()};
  std::lock_guard<std::mutex> lk(m);
  for (u32 i = 0; i < n; ++i) a.mem.w8(a.ptr(1) + i, static_cast<u8>(gen()));
  return R(CELL_OK);
}

// ---- debug ----

// (mode, handler descriptor, flags): registers a handler for PPU exceptions. There are no hardware exceptions here (a guest fault ends
// the process with the fault report), so the registration is accepted and never called.
u64 sys_dbg_register_ppu_exception_handler(Args&) { return R(CELL_OK); }

// ---- SPU ----

// (max_usable_spu, max_raw_spu): configures how many SPUs the process may use. Only the limits are recorded here; thread groups
// and SPU execution belong to the SPU emulation.
u64 sys_spu_initialize(Args& a) {
  const u32 usable = a.u32_(0), raw = a.u32_(1);
  if (usable > 6 || raw > 5 || usable < raw) return R(CELL_EINVAL);
  return R(CELL_OK);
}

// ---- prx ----

u64 _sys_prx_load_module(Args& a) {
  // (const char* path, u64 flags, opt*) -> module id
  const std::string path = a.mem.read_cstr(a.ptr(0));
  Runtime& r = RT();
  LoadedModule* m = r.find_module_by_path(path);
  if (!m) {
    log(LogLevel::Warn, "sys_prx_load_module(%s): no translated module with that file name", path.c_str());
    return R(CELL_ENOENT);
  }
  std::string err;
  if (!r.load_module(*m, err)) fatal("sys_prx_load_module(%s): %s", path.c_str(), err.c_str());
  return m->id;
}

u64 _sys_prx_start_module(Args& a) {
  // lv2 form (id, flags, opt* start_stop_option): runs the module's start function (the option carries it); our modules know it.
  LoadedModule* m = RT().find_module_by_id(a.u32_(0));
  if (!m) return R(CELL_ESRCH);
  const s32 res = RT().start_module(*m, a.ctx, 0, 0);
  if (a.ptr(2) && a.mem.is_mapped(a.ptr(2), 0x20)) a.mem.w64(a.ptr(2) + 0x18, static_cast<u64>(static_cast<s64>(res)));
  return R(CELL_OK);
}
u64 _sys_prx_stop_module(Args&) { return R(CELL_OK); }  // module_stop functions are not run: the process ends instead
u64 _sys_prx_unload_module(Args&) { return R(CELL_OK); }
u64 _sys_prx_register_module(Args&) { return R(CELL_OK); }
u64 _sys_prx_register_library(Args&) { return R(CELL_OK); }
u64 _sys_prx_unregister_library(Args&) { return R(CELL_OK); }
u64 _sys_prx_link_library(Args&) { return R(CELL_OK); }
u64 _sys_prx_unlink_library(Args&) { return R(CELL_OK); }

u64 _sys_prx_get_module_id_by_name(Args& a) {
  // (const char* name, flags, opt*) -> id
  LoadedModule* m = RT().find_module_by_name(a.mem.read_cstr(a.ptr(0)));
  if (!m || !m->loaded) return R(CELL_ESRCH);
  return m->id;
}

}  // namespace

void register_syscalls_process(Runtime&) {
  SYSCALL(sys_process_getpid);
  SYSCALL(sys_process_getppid);
  SYSCALL(sys_process_get_sdk_version);
  add_syscall("_sys_process_exit", sys_process_exit);
  add_syscall("sys_process_exit3", sys_process_exit);
  add_syscall("_sys_process_exit2", sys_process_exit);
  SYSCALL(_sys_process_get_paramsfo);
  SYSCALL(_sys_ppu_thread_exit);
  SYSCALL(sys_ppu_thread_yield);
  SYSCALL(sys_ppu_thread_join);
  SYSCALL(sys_ppu_thread_detach);
  SYSCALL(sys_ppu_thread_get_join_state);
  SYSCALL(sys_ppu_thread_set_priority);
  SYSCALL(sys_ppu_thread_get_priority);
  SYSCALL(sys_ppu_thread_get_stack_information);
  SYSCALL(sys_ppu_thread_rename);
  SYSCALL(sys_ppu_thread_start);
  SYSCALL(_sys_ppu_thread_create);
  SYSCALL(sys_time_get_rtc);
  SYSCALL(sys_timer_usleep);
  SYSCALL(sys_timer_sleep);
  SYSCALL(sys_time_get_timezone);
  SYSCALL(sys_time_get_current_time);
  SYSCALL(sys_time_get_timebase_frequency);
  SYSCALL(sys_time_get_system_time);
  SYSCALL(sys_memory_allocate);
  SYSCALL(sys_memory_free);
  SYSCALL(sys_memory_allocate_from_container);
  SYSCALL(sys_memory_get_user_memory_size);
  add_syscall("sys_memory_container_create", sys_memory_container_create);
  add_syscall("sys_memory_container_destroy", sys_memory_container_destroy);
  SYSCALL(sys_memory_container_get_size);
  SYSCALL(sys_mmapper_allocate_address);
  SYSCALL(sys_mmapper_allocate_fixed_address);
  SYSCALL(sys_mmapper_free_address);
  SYSCALL(sys_mmapper_enable_page_fault_notification);
  SYSCALL(sys_mmapper_change_address_access_right);
  SYSCALL(sys_mmapper_allocate_shared_memory);
  SYSCALL(sys_mmapper_allocate_shared_memory_from_container);
  SYSCALL(sys_mmapper_free_shared_memory);
  SYSCALL(sys_mmapper_map_shared_memory);
  SYSCALL(sys_mmapper_search_and_map);
  SYSCALL(sys_mmapper_unmap_shared_memory);
  SYSCALL(sys_vm_memory_map);
  SYSCALL(sys_vm_unmap);
  for (const char* n : {"sys_vm_append_memory", "sys_vm_return_memory", "sys_vm_lock", "sys_vm_unlock", "sys_vm_touch", "sys_vm_flush",
                        "sys_vm_invalidate", "sys_vm_store", "sys_vm_sync"})
    add_syscall(n, sys_vm_noop);
  SYSCALL(sys_spu_initialize);
  SYSCALL(sys_dbg_register_ppu_exception_handler);
  SYSCALL(sys_tty_write);
  SYSCALL(sys_tty_read);
  SYSCALL(sys_ss_random_number_generator);
  SYSCALL(_sys_prx_load_module);
  SYSCALL(_sys_prx_start_module);
  SYSCALL(_sys_prx_stop_module);
  SYSCALL(_sys_prx_unload_module);
  SYSCALL(_sys_prx_register_module);
  SYSCALL(_sys_prx_register_library);
  SYSCALL(_sys_prx_unregister_library);
  SYSCALL(_sys_prx_link_library);
  SYSCALL(_sys_prx_unlink_library);
  SYSCALL(_sys_prx_get_module_id_by_name);
}

}  // namespace ps3rt
