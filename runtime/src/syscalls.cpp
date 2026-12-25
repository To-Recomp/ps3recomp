// Syscall table, dispatcher (ps3rt_syscall) and lookup of syscall names.
#include <cstring>

#include "internal.hpp"
#include "ps3rt/profile.hpp"

#include <chrono>
#include <cstring>

namespace ps3rt {

namespace {
bool is_sync_syscall(const char* name) {
  static const char* const kinds[] = {"wait", "lock", "sleep", "join", "receive", "yield", "send", "signal", "_set", "post", "ppu_thread", "cond", "trylock"};
  for (const char* k : kinds)
    if (std::strstr(name, k)) return true;
  return false;
}
}  // namespace


namespace {
struct NameEntry {
  u32 number;
  const char* name;
};
const NameEntry kNames[] = {
#include "syscall_names.inc"
};
SyscallFn g_table[1024];
}  // namespace

const char* syscall_name(u32 number) {
  for (const auto& n : kNames)
    if (n.number == number) return n.name;
  return "";
}

void add_syscall(const char* name, SyscallFn fn) {
  for (const auto& n : kNames)
    if (std::strcmp(n.name, name) == 0) {
      g_table[n.number] = fn;
      return;
    }
  fatal("add_syscall: no lv2 syscall named %s", name);
}

SyscallFn find_syscall(u32 number) { return number < 1024 ? g_table[number] : nullptr; }

}  // namespace ps3rt

void ps3rt_syscall(PPCContext& ctx, uint8_t*) {
  using namespace ps3rt;
  Runtime& R = Runtime::get();
  const u32 n = ctx.r[11].u32;
  SyscallFn fn = find_syscall(n);
  if (!fn)
    fatal("unimplemented lv2 syscall %u (%s) at lr=0x%llx, r3=0x%llx r4=0x%llx r5=0x%llx r6=0x%llx r7=0x%llx (thread 0x%x)", n, syscall_name(n),
          static_cast<unsigned long long>(ctx.lr), static_cast<unsigned long long>(ctx.r[3].u64),
          static_cast<unsigned long long>(ctx.r[4].u64), static_cast<unsigned long long>(ctx.r[5].u64),
          static_cast<unsigned long long>(ctx.r[6].u64), static_cast<unsigned long long>(ctx.r[7].u64), ctx.thread_id);
  R.syscall_counter().fetch_add(1, std::memory_order_relaxed);
  Args a{ctx, R.mem};
  if (R.cfg.trace_syscalls) {
    log(LogLevel::Info, "[sc] %s(0x%llx, 0x%llx, 0x%llx, 0x%llx) lr=0x%llx", syscall_name(n), static_cast<unsigned long long>(ctx.r[3].u64),
        static_cast<unsigned long long>(ctx.r[4].u64), static_cast<unsigned long long>(ctx.r[5].u64),
        static_cast<unsigned long long>(ctx.r[6].u64), static_cast<unsigned long long>(ctx.lr));
  }
  const bool sync_trace = R.cfg.trace_sync && is_sync_syscall(syscall_name(n));
  const u64 a0 = ctx.r[3].u64, a1 = ctx.r[4].u64, a2 = ctx.r[5].u64, a3 = ctx.r[6].u64, lr0 = ctx.lr;
  const auto t0 = std::chrono::steady_clock::now();
  if (sync_trace) log(LogLevel::Info, "[sync] t%u %s(0x%llx, 0x%llx, 0x%llx, 0x%llx) lr=0x%llx ...", ctx.thread_id, syscall_name(n), static_cast<unsigned long long>(a0),
                      static_cast<unsigned long long>(a1), static_cast<unsigned long long>(a2), static_cast<unsigned long long>(a3), static_cast<unsigned long long>(lr0));
  u64 res;
  if (PS3RT_UNLIKELY(profile_enabled())) {
    res = fn(a);
    profile_call(syscall_name(n), static_cast<unsigned>(lr0), std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count(), a0, res);
  } else {
    res = fn(a);
  }
  if (sync_trace)
    log(LogLevel::Info, "[sync] t%u %s -> 0x%llx after %lld us", ctx.thread_id, syscall_name(n), static_cast<unsigned long long>(res),
        static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count()));
  ctx.r[3].u64 = res;
  if (R.cfg.trace_syscalls) log(LogLevel::Info, "[sc]   -> 0x%llx", static_cast<unsigned long long>(res));
}
