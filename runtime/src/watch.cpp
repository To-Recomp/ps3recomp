#include "watch.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <sys/mman.h>
#endif

namespace ps3rt {

std::string guest_backtrace(Memory& mem, const PPCContext* c) {
  if (!c) return "  (not on a guest thread)\n";
  std::string out = format("guest call stack (thread 0x%x):\n  lr  0x%08llx\n", c->thread_id, static_cast<unsigned long long>(c->lr));
  u32 sp = c->r[1].u32;
  for (int i = 0; i < 32; ++i) {
    if (sp < 0x10000 || !mem.is_mapped(sp, 8)) break;
    const u32 back = mem.r32(sp + 4);  // back chain: big endian doubleword, low word
    if (back <= sp || !mem.is_mapped(back, 24)) break;
    out += format("  #%d  0x%08x  (frame at 0x%08x)\n", i, mem.r32(back + 16 + 4), back);
    sp = back;
  }
  // PS3RT_DUMP_MEM=ADDR:LEN[,ADDR:LEN...] (hex) hex-dumps guest memory with the report.
  if (const char* d = std::getenv("PS3RT_DUMP_MEM")) {
    std::string spec = d;
    for (size_t pos = 0; pos < spec.size();) {
      size_t end = spec.find(',', pos);
      if (end == std::string::npos) end = spec.size();
      const std::string item = spec.substr(pos, end - pos);
      pos = end + 1;
      const size_t colon = item.find(':');
      const u32 a = static_cast<u32>(std::strtoul(item.c_str(), nullptr, 16));
      const u32 len = colon == std::string::npos ? 64 : static_cast<u32>(std::strtoul(item.c_str() + colon + 1, nullptr, 16));
      out += format("memory 0x%08x+0x%x:\n", a, len);
      for (u32 o = 0; o < len; o += 16) {
        if (!mem.is_mapped(a + o, 16)) { out += format("  %08x: <unmapped>\n", a + o); break; }
        out += format("  %08x: %08x %08x %08x %08x\n", a + o, mem.r32(a + o), mem.r32(a + o + 4), mem.r32(a + o + 8), mem.r32(a + o + 12));
      }
    }
  }
  const char* n = std::getenv("PS3RT_TRACE_DUMP");
  out += trace_ring_dump(n ? static_cast<u32>(std::strtoul(n, nullptr, 0)) : 300);
  return out;
}

namespace {
struct W {
  ea_t ea;
  u32 len;
};
std::mutex g_m;
std::vector<W> g_watches;
Runtime* g_rt = nullptr;
std::atomic<int> g_logged{0};
int watch_max() {
  static const int n = std::getenv("PS3RT_WATCH_MAX") ? std::atoi(std::getenv("PS3RT_WATCH_MAX")) : 64;
  return n;
}
std::atomic<bool> g_thread_up{false};
struct Open {
  u64 page;  // host page address
  std::chrono::steady_clock::time_point until;
};
std::vector<Open> g_open;
std::vector<W> g_pending;  // ranges that are not mapped yet; armed by the helper thread once the guest maps them

void arm_range(Memory& mem, const W& w);

void protect(u64 page, bool armed) {
#if defined(_WIN32)
  DWORD old;
  VirtualProtect(reinterpret_cast<void*>(page), Memory::kPage, armed ? PAGE_NOACCESS : PAGE_READWRITE, &old);
#else
  mprotect(reinterpret_cast<void*>(page), Memory::kPage, armed ? PROT_NONE : (PROT_READ | PROT_WRITE));
#endif
}

void rearm_thread() {
  for (;;) {
    std::this_thread::sleep_for(std::chrono::microseconds(300));
    std::lock_guard<std::mutex> lk(g_m);
    const auto now = std::chrono::steady_clock::now();
    for (size_t i = 0; i < g_pending.size();) {
      if (g_rt->mem.is_mapped(g_pending[i].ea, g_pending[i].len)) {
        g_watches.push_back(g_pending[i]);
        arm_range(g_rt->mem, g_pending[i]);
        std::fprintf(stderr, "[ps3rt WATCH] armed 0x%08x:0x%x\n", g_pending[i].ea, g_pending[i].len);
        g_pending.erase(g_pending.begin() + static_cast<long>(i));
      } else {
        ++i;
      }
    }
    for (size_t i = 0; i < g_open.size();) {
      if (g_open[i].until <= now) {
        protect(g_open[i].page, true);
        g_open.erase(g_open.begin() + static_cast<long>(i));
      } else {
        ++i;
      }
    }
  }
}
}  // namespace

namespace {
void arm_range(Memory& mem, const W& w) {
  const u64 first = (reinterpret_cast<u64>(mem.base()) + w.ea) & ~static_cast<u64>(Memory::kPage - 1);
  const u64 last = (reinterpret_cast<u64>(mem.base()) + w.ea + w.len - 1) & ~static_cast<u64>(Memory::kPage - 1);
  for (u64 p = first; p <= last; p += Memory::kPage) protect(p, true);
}
}  // namespace

void arm_pending() {
  std::unique_lock<std::mutex> lk(g_m, std::try_to_lock);
  if (!lk.owns_lock()) return;  // the helper thread is arming
  for (size_t i = 0; i < g_pending.size();) {
    if (g_rt->mem.is_mapped(g_pending[i].ea, g_pending[i].len)) {
      g_watches.push_back(g_pending[i]);
      arm_range(g_rt->mem, g_pending[i]);
      std::fprintf(stderr, "[ps3rt WATCH] armed 0x%08x:0x%x\n%s", g_pending[i].ea, g_pending[i].len,
                   guest_backtrace(g_rt->mem, current_guest_context()).c_str());
      g_pending.erase(g_pending.begin() + static_cast<long>(i));
    } else {
      ++i;
    }
  }
}

bool watch_add(Runtime& rt, ea_t ea, u32 len) {
  if (!len || static_cast<u64>(ea) + len > Memory::kSize) return false;
  std::lock_guard<std::mutex> lk(g_m);
  g_rt = &rt;
  if (rt.mem.is_mapped(ea, len)) {
    g_watches.push_back({ea, len});
    arm_range(rt.mem, {ea, len});
  } else {
    g_pending.push_back({ea, len});
    rt.mem.on_map = [](ea_t, u32) { arm_pending(); };
  }
  if (!g_thread_up.exchange(true)) std::thread(rearm_thread).detach();
  return true;
}

namespace {
thread_local u64 t_step_page = 0;
thread_local u32 t_step_ea = 0;
thread_local bool t_step_log = false;
}
void watch_step_done() {
  if (t_step_page) protect(t_step_page, true);
  if (t_step_log && g_rt) std::fprintf(stderr, "[ps3rt WATCH]   guest 0x%08x now holds 0x%08x (words +0/+4: 0x%08x 0x%08x)\n", t_step_ea, g_rt->mem.r32(t_step_ea), g_rt->mem.r32(t_step_ea & ~3u), g_rt->mem.r32((t_step_ea & ~3u) + 4));
  t_step_log = false;
  t_step_page = 0;
}

int watch_fault(u64 host_addr, bool is_write, bool write_known) {
  Runtime* rt = g_rt;
  if (!rt || g_watches.empty()) return 0;
  const u64 base = reinterpret_cast<u64>(rt->mem.base());
  if (host_addr - base >= Memory::kSize) return 0;
  const u32 ea = static_cast<u32>(host_addr - base);
  const u64 page = host_addr & ~static_cast<u64>(Memory::kPage - 1);
  bool in_page = false, hit = false;
  for (const W& w : g_watches) {
    const u64 p0 = (base + w.ea) & ~static_cast<u64>(Memory::kPage - 1), p1 = (base + w.ea + w.len - 1) & ~static_cast<u64>(Memory::kPage - 1);
    if (page >= p0 && page <= p1) in_page = true;
    if (ea >= w.ea && ea < w.ea + w.len) hit = true;
  }
  if (!in_page) return 0;
  if (hit && g_logged.fetch_add(1) < watch_max()) {
    std::string bt = guest_backtrace(rt->mem, current_guest_context());
    if (write_known && is_write) bt += trace_ring_dump(25);
    std::fprintf(stderr, "[ps3rt WATCH] %s at guest 0x%08x\n%s", write_known ? (is_write ? "write" : "read") : "access", ea, bt.c_str());
  }
  protect(page, false);
#if defined(__x86_64__) || defined(_M_X64)
  // exact: the caller single-steps this one instruction, then the page is armed again (no access is missed)
  t_step_page = page;
  t_step_log = hit && write_known && is_write;
  if (hit) t_step_ea = ea;
  return 2;
#else
  // open the page; the helper thread arms it again shortly (accesses by other threads in that window are missed)
  std::unique_lock<std::mutex> lk(g_m, std::try_to_lock);
  if (lk.owns_lock()) g_open.push_back({page, std::chrono::steady_clock::now() + std::chrono::microseconds(500)});
  return 1;
#endif
}

}  // namespace ps3rt
