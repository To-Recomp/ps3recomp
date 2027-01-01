#include "ps3rt/kernel.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "ps3rt/profile.hpp"
#include "ps3rt/timed_wait.hpp"
#include "ps3rt/runtime.hpp"

namespace ps3rt {

namespace {
thread_local PpuThread* t_current = nullptr;
}

PPCContext* current_guest_context() { return t_current ? t_current->ctx.get() : nullptr; }

Kernel::Kernel(Memory& m)
    : mem(m),
      user_mem(map::kUserMem, map::kUserMemSize),
      mmapper(map::kMmapper, map::kMmapperSize),
      stacks(map::kStacks, map::kStacksSize),
      libc_heap_range(map::kLibcHeap, map::kLibcHeapSize) {}

Kernel::~Kernel() = default;

void Kernel::register_queue_key(u64 key, u32 id) {
  std::lock_guard<std::mutex> lk(queue_keys_m_);
  queue_keys_[key] = id;
}
void Kernel::unregister_queue(u32 id) {
  std::lock_guard<std::mutex> lk(queue_keys_m_);
  for (auto it = queue_keys_.begin(); it != queue_keys_.end();) it = it->second == id ? queue_keys_.erase(it) : std::next(it);
}
std::shared_ptr<KEventQueue> Kernel::queue_by_key(u64 key) const {
  u32 id;
  {
    std::lock_guard<std::mutex> lk(queue_keys_m_);
    auto it = queue_keys_.find(key);
    if (it == queue_keys_.end()) return nullptr;
    id = it->second;
  }
  return queues.get(id);
}

PpuThread* Kernel::current_thread() { return t_current; }

std::shared_ptr<PpuThread> Kernel::create_thread(ea_t entry_opd, u64 arg0, u64 arg1, s32 prio, u32 stack_size, ea_t tls,
                                                 const std::string& name, u32* err) {
  if (stack_size < 0x4000) stack_size = 0x4000;
  stack_size = (stack_size + 0xFFFF) & ~0xFFFFu;
  const ea_t stack = stacks.alloc(stack_size, 0x10000);
  if (!stack) {
    *err = CELL_ENOMEM;
    return nullptr;
  }
  mem.map(stack, stack_size);
  mem.fill(stack, 0, stack_size);
  auto t = std::make_shared<PpuThread>();
  t->name = name;
  t->prio = prio;
  t->entry_opd = entry_opd;
  t->arg0 = arg0;
  t->arg1 = arg1;
  t->tls = tls;
  t->stack_addr = stack;
  t->stack_size = stack_size;
  t->ctx.reset(new PPCContext());
  std::memset(static_cast<void*>(t->ctx.get()), 0, sizeof(PPCContext));
  std::lock_guard<std::mutex> lk(tm_);
  t->id = next_tid_++;
  threads_[t->id] = t;
  *err = CELL_OK;
  return t;
}

std::shared_ptr<PpuThread> Kernel::thread(u64 id) const {
  std::lock_guard<std::mutex> lk(tm_);
  auto it = threads_.find(id);
  return it == threads_.end() ? nullptr : it->second;
}

size_t Kernel::thread_count() const {
  std::lock_guard<std::mutex> lk(tm_);
  return threads_.size();
}

u64 Kernel::run_guest(PPCContext& ctx, ea_t opd, u64 a0, u64 a1) {
  const u32 entry = mem.r32(opd);
  const u32 toc = mem.r32(opd + 4);
  const u64 saved_toc = ctx.r[2].u64;
  const u64 saved_lr = ctx.lr;
  ctx.r[2].u64 = toc;
  ctx.r[3].u64 = a0;
  ctx.r[4].u64 = a1;
  ctx.lr = 0;
  ps3rt_call_indirect(ctx, mem.base(), entry);
  ctx.r[2].u64 = saved_toc;
  ctx.lr = saved_lr;
  return ctx.r[3].u64;
}

s32 Kernel::start_thread(u64 id) {
  auto t = thread(id);
  if (!t) return static_cast<s32>(CELL_ESRCH);
  {
    std::lock_guard<std::mutex> lk(t->m);
    if (t->started) return static_cast<s32>(CELL_ESTAT);
    t->started = true;
  }
  // Guest call chains are host call chains: give every guest thread a large (lazily committed) host stack.
  const bool ok = t->host.start([this, t] { thread_body(t); }, 64u << 20);
  if (!ok) {
    std::lock_guard<std::mutex> lk(t->m);
    t->started = false;
    return static_cast<s32>(CELL_EAGAIN);
  }
  return 0;
}

void Kernel::thread_body(std::shared_ptr<PpuThread> t) {
  {
    char name[16];
    std::snprintf(name, sizeof name, "ppu%u", static_cast<unsigned>(t->id & 0xFFFF));
    set_thread_name(name);
  }
  set_current_thread_id(t->id);
  t_current = t.get();
  PPCContext& ctx = *t->ctx;
  ctx.user[0] = reinterpret_cast<u64>(t.get());
  ctx.thread_id = static_cast<u32>(t->id);
  ctx.poll = 4096;
  ctx.r[1].u64 = t->initial_sp ? t->initial_sp : t->stack_addr + t->stack_size - 0x80;
  ctx.r[13].u64 = t->tls;
  ctx.msr = 0x8000000000008000ull;
  u64 code = 0;
  const bool tr = Runtime::try_get() && Runtime::try_get()->cfg.trace_sync;
  if (tr) log(LogLevel::Info, "[sync] thread t%u start: opd=0x%08x arg=0x%llx sp=0x%llx tls=0x%llx prio=%d", ctx.thread_id, t->entry_opd, static_cast<unsigned long long>(t->arg0), static_cast<unsigned long long>(ctx.r[1].u64), static_cast<unsigned long long>(t->tls), static_cast<int>(t->prio));
  try {
    code = run_guest(ctx, t->entry_opd, t->arg0, t->arg1);
  } catch (const ThreadExit& e) {
    code = e.code;
  }
  if (tr) log(LogLevel::Info, "[sync] thread t%u exit code=0x%llx", ctx.thread_id, static_cast<unsigned long long>(code));
  if (thread_exit_hook) thread_exit_hook(*t);
  bool release = false;
  {
    std::lock_guard<std::mutex> lk(t->m);
    t->exit_code = code;
    t->finished = true;
    release = t->detached;
    t->cv.notify_all();
  }
  if (release) {
    {
      std::lock_guard<std::mutex> lk(tm_);
      threads_.erase(t->id);
    }
    stacks.free(t->stack_addr);
    mem.unmap(t->stack_addr, t->stack_size);
    t->host.detach();
  }
  t_current = nullptr;
}

s32 Kernel::join_thread(u64 id, u64* exit_code) {
  auto t = thread(id);
  if (!t) return static_cast<s32>(CELL_ESRCH);
  {
    std::unique_lock<std::mutex> lk(t->m);
    if (t->detached) return static_cast<s32>(CELL_EINVAL);
    if (t->joined) return static_cast<s32>(CELL_EINVAL);
    if (!t->started) return static_cast<s32>(CELL_ESTAT);
    t->joined = true;
    t->cv.wait(lk, [&] { return t->finished; });
    if (exit_code) *exit_code = t->exit_code;
  }
  t->host.join();
  {
    std::lock_guard<std::mutex> lk(tm_);
    threads_.erase(id);
  }
  stacks.free(t->stack_addr);
  mem.unmap(t->stack_addr, t->stack_size);
  return 0;
}

s32 Kernel::detach_thread(u64 id) {
  auto t = thread(id);
  if (!t) return static_cast<s32>(CELL_ESRCH);
  bool release = false;
  {
    std::lock_guard<std::mutex> lk(t->m);
    if (t->detached || t->joined) return static_cast<s32>(CELL_EINVAL);
    t->detached = true;
    release = t->finished;
  }
  if (release) {
    t->host.join();
    {
      std::lock_guard<std::mutex> lk(tm_);
      threads_.erase(id);
    }
    stacks.free(t->stack_addr);
    mem.unmap(t->stack_addr, t->stack_size);
  } else if (t->started) {
    t->host.detach();
  }
  return 0;
}

void Kernel::request_shutdown() { shutdown_ = true; }

// ---- KTimer ----

KTimer::~KTimer() { stop(); }

void KTimer::stop() {
  std::thread th;
  {
    std::lock_guard<std::mutex> lk(m_);
    stop_ = true;
    running_ = false;
    ++generation_;
    cv_.notify_all();
    th = std::move(th_);
  }
  if (th.joinable()) th.join();
}

bool KTimer::running() {
  std::lock_guard<std::mutex> lk(m_);
  return running_;
}

s32 KTimer::start(std::shared_ptr<KEventQueue> q, u64 source, u64 d1, u64 d2, u64 first_us, u64 period_us) {
  stop();
  std::lock_guard<std::mutex> lk(m_);
  stop_ = false;
  running_ = true;
  const u64 gen = generation_;
  th_ = std::thread([this, q, source, d1, d2, first_us, period_us, gen] {
    u64 next = first_us;
    std::unique_lock<std::mutex> l(m_);
    while (!stop_ && generation_ == gen) {
      const u64 now = system_time_us();
      if (now >= next) {
        KEvent e;
        e.source = source;
        e.data1 = d1;
        e.data2 = d2;
        e.data3 = now;
        q->send(e);
        if (period_us == 0) {
          if (generation_ == gen) running_ = false;
          return;
        }
        next += period_us;
        if (next < now) next = now + period_us;
      } else {
        timed_wait(cv_, l, std::chrono::microseconds(next - now));
      }
    }
  });
  return 0;
}

}  // namespace ps3rt

namespace ps3rt {
void Kernel::sample_lrs(std::vector<std::pair<u32, u32>>& out) const {
  std::lock_guard<std::mutex> lk(tm_);
  for (const auto& kv : threads_)
    if (kv.second->ctx && kv.second->started) out.emplace_back(static_cast<u32>(kv.first), static_cast<u32>(kv.second->ctx->lr));
}
}  // namespace ps3rt
