// lv2 synchronisation primitives as host objects. All methods are thread safe and return CELL_* codes. Time-outs are in
// microseconds, 0 = wait forever (lv2 convention). Waiters are woken in arrival order where the primitive has a queue.
#pragma once
#include <chrono>
#include <condition_variable>
#include <deque>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "ps3rt/host.hpp"
#include "ps3rt/timed_wait.hpp"
#include "ps3rt/types.hpp"

namespace ps3rt {

// Identifier of the calling guest thread (the lv2 thread id), or a unique host id for a thread that is not a guest thread.
u64 current_thread_id();
// Used by the thread layer to name the calling guest thread; 0 clears it.
void set_current_thread_id(u64 id);

// Mutex and lwmutex (a lwmutex is the same object with the user-space fast path done by the PPU library).
class KMutex {
 public:
  explicit KMutex(bool recursive) : recursive_(recursive) {}
  s32 lock(u64 owner, u64 timeout_us);
  s32 trylock(u64 owner);
  s32 unlock(u64 owner);
  // Releases the mutex completely for a condition wait (the recursion count is returned) and relocks it afterwards.
  bool owned_by(u64 owner);
  u32 release_all(u64 owner);
  void reacquire(u64 owner, u32 count);
  bool busy();  // locked or has waiters
  void kill();  // wake all waiters with ECANCELED
  u64 owner();
  u32 count();

 private:
  std::mutex m_;
  std::condition_variable cv_;
  u64 owner_ = 0;
  u32 count_ = 0;
  u32 waiters_ = 0;
  bool recursive_;
  bool dead_ = false;
};

// Condition variable bound to a mutex (cond) or lwmutex (lwcond).
class KCond {
 public:
  explicit KCond(std::shared_ptr<KMutex> mutex) : mutex_(std::move(mutex)) {}
  s32 wait(u64 self, u64 timeout_us);
  s32 signal();
  s32 signal_all();
  s32 signal_to(u64 thread_id);
  bool busy();
  void kill();
  KMutex& mutex() { return *mutex_; }

 private:
  struct Waiter {
    u64 tid;
    bool signaled = false;
  };
  std::shared_ptr<KMutex> mutex_;
  std::mutex m_;
  std::condition_variable cv_;
  std::list<Waiter*> waiters_;
  bool dead_ = false;
};

class KSemaphore {
 public:
  KSemaphore(s32 initial, s32 max) : count_(initial), max_(max) {}
  s32 wait(u64 timeout_us);
  s32 trywait();
  s32 post(s32 n);
  s32 value();
  bool busy();
  void kill();

 private:
  std::mutex m_;
  std::condition_variable cv_;
  s32 count_, max_;
  u32 waiters_ = 0;
  bool dead_ = false;
};

class KRwLock {
 public:
  s32 rlock(u64 timeout_us);
  s32 tryrlock();
  s32 runlock();
  s32 wlock(u64 self, u64 timeout_us);
  s32 trywlock(u64 self);
  s32 wunlock(u64 self);
  bool busy();
  void kill();

 private:
  std::mutex m_;
  std::condition_variable cv_;
  u32 readers_ = 0;
  u64 writer_ = 0;
  u32 writers_waiting_ = 0;
  u32 waiters_ = 0;
  bool dead_ = false;
};

struct KEvent {
  u64 source = 0, data1 = 0, data2 = 0, data3 = 0;
};

class KEventQueue {
 public:
  explicit KEventQueue(u32 size) : size_(size) {}
  s32 send(const KEvent& e);  // EBUSY when full
  s32 receive(KEvent& out, u64 timeout_us);
  // Takes up to `max` queued events without waiting.
  std::vector<KEvent> try_receive(u32 max);
  void drain();
  u32 queued();
  void kill();  // waiters get ECANCELED

 private:
  std::mutex m_;
  std::condition_variable cv_;
  std::deque<KEvent> q_;
  u32 size_;
  u32 waiters_ = 0;
  bool dead_ = false;
};

enum : u32 {
  EVF_WAIT_AND = 0x01,
  EVF_WAIT_OR = 0x02,
  EVF_WAIT_CLEAR = 0x10,
  EVF_WAIT_CLEAR_ALL = 0x20,
};

class KEventFlag {
 public:
  explicit KEventFlag(u64 init) : bits_(init) {}
  // `mode` = AND/OR with optional CLEAR / CLEAR_ALL. `result` receives the pattern at the time the wait was satisfied
  // (before clearing) and, on time-out, the current pattern.
  s32 wait(u64 pattern, u32 mode, u64* result, u64 timeout_us);
  s32 trywait(u64 pattern, u32 mode, u64* result);
  s32 set(u64 pattern);
  s32 clear(u64 mask);  // bits &= mask
  u64 get();
  u32 cancel(u64 new_pattern);  // wakes every waiter with ECANCELED, returns how many
  bool busy();
  void kill();

 private:
  bool match(u64 pattern, u32 mode) const;
  std::mutex m_;
  std::condition_variable cv_;
  u64 bits_;
  u32 waiters_ = 0;
  u64 cancel_epoch_ = 0;
  bool dead_ = false;
};

// Waits on `cv` until `pred` or the timeout (0 = forever). Returns pred().
template <class Pred>
bool wait_for_us(std::condition_variable& cv, std::unique_lock<std::mutex>& lk, u64 timeout_us, Pred pred) {
  if (timeout_us == 0) {
    cv.wait(lk, pred);
    return true;
  }
  return timed_wait(cv, lk, std::chrono::microseconds(scaled_host_us(timeout_us)), pred);
}

}  // namespace ps3rt
