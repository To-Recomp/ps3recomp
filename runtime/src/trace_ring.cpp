// Per-thread ring buffers behind the opt-in call/branch instrumentation of generated code (tools/ps3_instrument.py inserts
// ps3rt_trace_enter / ps3rt_trace_branch calls). The last entries of the failing thread are printed on a fatal error, a fault or a
// non-zero process exit (see guest_backtrace).
#include <cstdlib>
#include <memory>
#include <vector>
#include <mutex>

#include "ps3rt/abi.hpp"
#include "watch.hpp"

namespace ps3rt {
namespace {
struct Entry {
  u32 kind;  // 1 = function entry, 2 = conditional branch
  u32 addr;
  u32 lr;
  u32 cr;    // 8 x (lt gt eq so) nibbles, CR0 in the top nibble
  u64 r3, r4, r5, r6;
  u64 ctr;
};
// Entries kept per thread: 2^14 by default, PS3RT_TRACE_RING_LOG2=<n> (up to 26) for long windows.
u32 ring_size() {
  static const u32 n = [] {
    const char* s = std::getenv("PS3RT_TRACE_RING_LOG2");
    u32 b = s ? u32(std::atoi(s)) : 14u;
    return 1u << (b < 4 ? 4 : b > 26 ? 26 : b);
  }();
  return n;
}
struct Ring {
  std::unique_ptr<Entry[]> e{new Entry[ring_size()]};
  u32 head = 0;
};
thread_local Ring* t_ring = nullptr;
std::mutex g_m;
std::vector<std::pair<u32, Ring*>> g_rings;

Ring* ring() {
  if (!t_ring) {
    t_ring = new Ring;  // lives until process end: the dump may run after the thread exits
    PPCContext* c = current_guest_context();
    std::lock_guard<std::mutex> lk(g_m);
    g_rings.emplace_back(c ? c->thread_id : 0, t_ring);
  }
  return t_ring;
}
u32 pack_cr(const PPCContext& c) {
  u32 v = 0;
  for (int i = 0; i < 8; ++i) v = (v << 4) | (u32(c.cr[i].lt & 1) << 3) | (u32(c.cr[i].gt & 1) << 2) | (u32(c.cr[i].eq & 1) << 1) | u32(c.cr[i].so & 1);
  return v;
}
}  // namespace

static std::string dump_ring(Ring* r, u32 max_entries);
std::string trace_ring_dump_all(u32 max_entries) {
  std::vector<std::pair<u32, Ring*>> rings;
  {
    std::lock_guard<std::mutex> lk(g_m);
    rings = g_rings;
  }
  std::string out;
  for (auto& r : rings) out += format("=== thread 0x%x ===\n", r.first) + dump_ring(r.second, max_entries);
  return out;
}
std::string trace_ring_dump(u32 max_entries) { return dump_ring(t_ring, max_entries); }
static std::string dump_ring(Ring* r, u32 max_entries) {
  if (!r) return std::string();
  std::string out = format("last guest calls/branches of this thread (oldest first; E=function entry, B=conditional branch with CR0..CR7 nibbles lt|gt|eq|so):\n");
  const u32 kRing = ring_size();
  const u32 n = r->head < kRing ? r->head : kRing;
  const u32 take = n < max_entries ? n : max_entries;
  for (u32 i = n - take; i < n; ++i) {
    const Entry& e = r->e[(r->head - n + i) & (kRing - 1)];
    if (e.kind == 1)
      out += format("  E 0x%08x lr=0x%08x r3=0x%llx r4=0x%llx r5=0x%llx r6=0x%llx\n", e.addr, e.lr, static_cast<unsigned long long>(e.r3),
                    static_cast<unsigned long long>(e.r4), static_cast<unsigned long long>(e.r5), static_cast<unsigned long long>(e.r6));
    else
      out += format("  B 0x%08x cr=%08x ctr=0x%llx r3=0x%llx r4=0x%llx\n", e.addr, e.cr, static_cast<unsigned long long>(e.ctr),
                    static_cast<unsigned long long>(e.r3), static_cast<unsigned long long>(e.r4));
  }
  return out;
}
}  // namespace ps3rt

extern "C++" void ps3rt_trace_enter(PPCContext& ctx, uint32_t addr) {
  using namespace ps3rt;
  Ring* r = ring();
  Entry& e = r->e[r->head++ & (ring_size() - 1)];
  e = {1, addr, static_cast<u32>(ctx.lr), 0, ctx.r[3].u64, ctx.r[4].u64, ctx.r[5].u64, ctx.r[6].u64, 0};
}

extern "C++" void ps3rt_trace_branch(PPCContext& ctx, uint32_t addr) {
  using namespace ps3rt;
  Ring* r = ring();
  Entry& e = r->e[r->head++ & (ring_size() - 1)];
  e = {2, addr, static_cast<u32>(ctx.lr), pack_cr(ctx), ctx.r[3].u64, ctx.r[4].u64, 0, 0, ctx.ctr.u64};
}
