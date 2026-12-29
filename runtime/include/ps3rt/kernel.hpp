// lv2 kernel state: object tables, PPU threads, memory containers, timers. The syscall wrappers (syscalls_*.cpp) decode guest
// memory and call into these objects; the HLE of sysPrxForUser reuses the same tables.
#pragma once
#include <atomic>
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "ps3rt/abi.hpp"
#include "ps3rt/host.hpp"
#include "ps3rt/memory.hpp"
#include "ps3rt/sync.hpp"
#include "ps3rt/types.hpp"

namespace ps3rt {

// Thrown inside a guest thread to unwind its host stack: sys_ppu_thread_exit and sys_process_exit.
struct ThreadExit {
  u64 code;
};

// Context of the guest thread running on the calling host thread (null elsewhere).
PPCContext* current_guest_context();

template <class T>
class ObjectTable {
 public:
  explicit ObjectTable(u32 tag) : tag_(tag) {}
  u32 add(std::shared_ptr<T> obj) {
    std::lock_guard<std::mutex> lk(m_);
    const u32 id = (tag_ << 24) | (++counter_ & 0xFFFFFF);
    map_[id] = std::move(obj);
    return id;
  }
  std::shared_ptr<T> get(u32 id) const {
    std::lock_guard<std::mutex> lk(m_);
    auto it = map_.find(id);
    return it == map_.end() ? nullptr : it->second;
  }
  std::shared_ptr<T> remove(u32 id) {
    std::lock_guard<std::mutex> lk(m_);
    auto it = map_.find(id);
    if (it == map_.end()) return nullptr;
    auto o = std::move(it->second);
    map_.erase(it);
    return o;
  }
  template <class F>
  void for_each(F f) const {
    std::lock_guard<std::mutex> lk(m_);
    for (auto& kv : map_) f(kv.first, kv.second);
  }
  size_t size() const {
    std::lock_guard<std::mutex> lk(m_);
    return map_.size();
  }

 private:
  mutable std::mutex m_;
  std::unordered_map<u32, std::shared_ptr<T>> map_;
  u32 tag_;
  u32 counter_ = 0;
};

struct PpuThread {
  u64 id = 0;
  std::string name;
  s32 prio = 1001;
  ea_t entry_opd = 0;
  u64 arg0 = 0, arg1 = 0;
  ea_t tls = 0;  // initial r13
  ea_t tls_block = 0;   // libc-heap block holding the TLS image (released when the thread ends)
  ea_t initial_sp = 0;  // initial r1 (0 = just below the top of the stack)
  ea_t stack_addr = 0;
  u32 stack_size = 0;
  bool detached = false;
  bool started = false;
  bool finished = false;
  bool joined = false;
  u64 exit_code = 0;
  std::unique_ptr<PPCContext> ctx;
  HostThread host;
  std::mutex m;
  std::condition_variable cv;
};

struct KEventPort {
  u32 queue_id = 0;  // 0 = not connected
  u64 name = 0;
  u32 id = 0;
};

class KTimer {
 public:
  ~KTimer();
  // Delivers an event to `queue` at `first_us` (monotonic system time in us) and then every `period_us` (0 = once).
  s32 start(std::shared_ptr<KEventQueue> queue, u64 source, u64 data1, u64 data2, u64 first_us, u64 period_us);
  void stop();
  bool running();
  // connected state (set by sys_timer_connect_event_queue)
  std::shared_ptr<KEventQueue> queue;
  u64 source = 0, data1 = 0, data2 = 0;

 private:
  std::mutex m_;
  std::condition_variable cv_;
  std::thread th_;
  bool stop_ = false;
  bool running_ = false;
  u64 generation_ = 0;
};

struct KSharedMemory {
  u32 size = 0;
  std::vector<u8> saved;  // contents while not mapped
  ea_t mapped_at = 0;
};

class Kernel {
 public:
  Kernel(Memory& mem);
  ~Kernel();

  Memory& mem;

  ObjectTable<KMutex> mutexes{0x85};
  ObjectTable<KMutex> lwmutexes{0x95};
  ObjectTable<KCond> conds{0x86};
  ObjectTable<KCond> lwconds{0x97};
  ObjectTable<KSemaphore> semaphores{0x96};
  ObjectTable<KRwLock> rwlocks{0x88};
  ObjectTable<KEventQueue> queues{0x8D};
  // Queues created with a non-zero key (sys_event_queue_create); a library that is given only the key (cellAudioSetNotifyEventQueue) finds
  // its queue here.
  void register_queue_key(u64 key, u32 id);
  void unregister_queue(u32 id);
  std::shared_ptr<KEventQueue> queue_by_key(u64 key) const;
  ObjectTable<KEventFlag> flags{0x98};
  ObjectTable<KEventPort> ports{0x4E};
  ObjectTable<KTimer> timers{0x11};
  ObjectTable<KSharedMemory> shm{0x08};

 private:
  mutable std::mutex queue_keys_m_;
  std::map<u64, u32> queue_keys_;

 public:

  // ---- memory ----
  RangeAllocator user_mem;   // sys_memory_allocate
  RangeAllocator mmapper;    // sys_mmapper_allocate_address, sys_vm_memory_map
  RangeAllocator stacks;     // thread stacks
  RangeAllocator libc_heap_range;

  // ---- threads ----
  // Creates the thread object (not started). The stack is allocated from the stack area.
  std::shared_ptr<PpuThread> create_thread(ea_t entry_opd, u64 arg0, u64 arg1, s32 prio, u32 stack_size, ea_t tls, const std::string& name,
                                          u32* err);
  s32 start_thread(u64 id);
  std::shared_ptr<PpuThread> thread(u64 id) const;
  // join: waits for the thread and fills the exit code; the thread is then released.
  s32 join_thread(u64 id, u64* exit_code);
  s32 detach_thread(u64 id);
  // The calling guest thread (null on a host thread that is not a guest thread).
  static PpuThread* current_thread();
  // Called with a finished thread before its stack is released (used to free the TLS block).
  std::function<void(PpuThread&)> thread_exit_hook;
  size_t thread_count() const;
  // Racy debug sample: (thread id, current lr) of every started guest thread (--sample finds what a stuck game is looping on).
  void sample_lrs(std::vector<std::pair<u32, u32>>& out) const;
  // Makes every guest thread exit at its next scheduling point (ps3rt_poll_slow) and blocked waits keep waiting; used on exit.
  void request_shutdown();
  bool shutting_down() const { return shutdown_.load(); }

  // Calls the function with descriptor `opd` on `ctx` (r2 loaded from the descriptor) and returns r3.
  u64 run_guest(PPCContext& ctx, ea_t opd, u64 a0, u64 a1);

 private:
  void thread_body(std::shared_ptr<PpuThread> t);
  mutable std::mutex tm_;
  std::map<u64, std::shared_ptr<PpuThread>> threads_;
  u64 next_tid_ = 0x01000000;
  std::atomic<bool> shutdown_{false};
};

}  // namespace ps3rt
