#include "ps3rt/sync.hpp"

#include <algorithm>
#include <atomic>

namespace ps3rt {

namespace {
thread_local u64 t_tid = 0;
std::atomic<u64> g_host_ids{0x7F000000ull};
}  // namespace

u64 current_thread_id() {
  if (t_tid == 0) t_tid = g_host_ids.fetch_add(1);
  return t_tid;
}
void set_current_thread_id(u64 id) { t_tid = id; }

// ---- KMutex ----

s32 KMutex::lock(u64 owner, u64 timeout_us) {
  std::unique_lock<std::mutex> lk(m_);
  if (dead_) return static_cast<s32>(CELL_ESRCH);
  if (owner_ == owner && count_ > 0) {
    if (!recursive_) return static_cast<s32>(CELL_EDEADLK);
    if (count_ == 0xFFFFFFFFu) return static_cast<s32>(CELL_EKRESOURCE);
    ++count_;
    return 0;
  }
  ++waiters_;
  const bool ok = wait_for_us(cv_, lk, timeout_us, [&] { return count_ == 0 || dead_; });
  --waiters_;
  if (dead_) return static_cast<s32>(CELL_ECANCELED);
  if (!ok) return static_cast<s32>(CELL_ETIMEDOUT);
  owner_ = owner;
  count_ = 1;
  return 0;
}

s32 KMutex::trylock(u64 owner) {
  std::lock_guard<std::mutex> lk(m_);
  if (dead_) return static_cast<s32>(CELL_ESRCH);
  if (owner_ == owner && count_ > 0) {
    if (!recursive_) return static_cast<s32>(CELL_EDEADLK);
    ++count_;
    return 0;
  }
  if (count_ != 0) return static_cast<s32>(CELL_EBUSY);
  owner_ = owner;
  count_ = 1;
  return 0;
}

s32 KMutex::unlock(u64 owner) {
  std::lock_guard<std::mutex> lk(m_);
  if (count_ == 0 || owner_ != owner) return static_cast<s32>(CELL_EPERM);
  if (--count_ == 0) {
    owner_ = 0;
    cv_.notify_one();
  }
  return 0;
}

bool KMutex::owned_by(u64 owner) {
  std::lock_guard<std::mutex> lk(m_);
  return count_ > 0 && owner_ == owner;
}

u32 KMutex::release_all(u64 owner) {
  std::lock_guard<std::mutex> lk(m_);
  if (count_ == 0 || owner_ != owner) return 0;
  const u32 c = count_;
  count_ = 0;
  owner_ = 0;
  cv_.notify_one();
  return c;
}

void KMutex::reacquire(u64 owner, u32 count) {
  std::unique_lock<std::mutex> lk(m_);
  ++waiters_;
  cv_.wait(lk, [&] { return count_ == 0 || dead_; });
  --waiters_;
  owner_ = owner;
  count_ = count;
}

bool KMutex::busy() {
  std::lock_guard<std::mutex> lk(m_);
  return count_ != 0 || waiters_ != 0;
}
void KMutex::kill() {
  std::lock_guard<std::mutex> lk(m_);
  dead_ = true;
  cv_.notify_all();
}
u64 KMutex::owner() {
  std::lock_guard<std::mutex> lk(m_);
  return count_ ? owner_ : 0;
}
u32 KMutex::count() {
  std::lock_guard<std::mutex> lk(m_);
  return count_;
}

// ---- KCond ----

s32 KCond::wait(u64 self, u64 timeout_us) {
  Waiter w{self};
  std::unique_lock<std::mutex> lk(m_);
  if (dead_) return static_cast<s32>(CELL_ESRCH);
  if (!mutex_->owned_by(self)) return static_cast<s32>(CELL_EPERM);
  waiters_.push_back(&w);
  // Registering before the release closes the lost wake-up window: a signal that arrives from now on finds this waiter.
  const u32 saved = mutex_->release_all(self);
  const bool ok = wait_for_us(cv_, lk, timeout_us, [&] { return w.signaled || dead_; });
  if (!w.signaled) waiters_.remove(&w);
  const bool dead = dead_;
  lk.unlock();
  mutex_->reacquire(self, saved);
  if (w.signaled) return 0;
  if (dead) return static_cast<s32>(CELL_ECANCELED);
  (void)ok;
  return static_cast<s32>(CELL_ETIMEDOUT);
}

s32 KCond::signal() {
  std::lock_guard<std::mutex> lk(m_);
  for (Waiter* w : waiters_)
    if (!w->signaled) {
      w->signaled = true;
      waiters_.remove(w);
      cv_.notify_all();
      return 0;
    }
  return 0;
}

s32 KCond::signal_all() {
  std::lock_guard<std::mutex> lk(m_);
  for (Waiter* w : waiters_) w->signaled = true;
  waiters_.clear();
  cv_.notify_all();
  return 0;
}

s32 KCond::signal_to(u64 thread_id) {
  std::lock_guard<std::mutex> lk(m_);
  for (Waiter* w : waiters_)
    if (w->tid == thread_id) {
      w->signaled = true;
      waiters_.remove(w);
      cv_.notify_all();
      return 0;
    }
  return static_cast<s32>(CELL_EPERM);  // target is not waiting on this condition
}

bool KCond::busy() {
  std::lock_guard<std::mutex> lk(m_);
  return !waiters_.empty();
}
void KCond::kill() {
  std::lock_guard<std::mutex> lk(m_);
  dead_ = true;
  cv_.notify_all();
}

// ---- KSemaphore ----

s32 KSemaphore::wait(u64 timeout_us) {
  std::unique_lock<std::mutex> lk(m_);
  ++waiters_;
  const bool ok = wait_for_us(cv_, lk, timeout_us, [&] { return count_ > 0 || dead_; });
  --waiters_;
  if (dead_) return static_cast<s32>(CELL_ECANCELED);
  if (!ok) return static_cast<s32>(CELL_ETIMEDOUT);
  --count_;
  return 0;
}
s32 KSemaphore::trywait() {
  std::lock_guard<std::mutex> lk(m_);
  if (count_ <= 0) return static_cast<s32>(CELL_EBUSY);
  --count_;
  return 0;
}
s32 KSemaphore::post(s32 n) {
  std::lock_guard<std::mutex> lk(m_);
  if (n < 0 || static_cast<s64>(count_) + n > max_) return static_cast<s32>(CELL_EBUSY);
  count_ += n;
  cv_.notify_all();
  return 0;
}
s32 KSemaphore::value() {
  std::lock_guard<std::mutex> lk(m_);
  return count_;
}
bool KSemaphore::busy() {
  std::lock_guard<std::mutex> lk(m_);
  return waiters_ != 0;
}
void KSemaphore::kill() {
  std::lock_guard<std::mutex> lk(m_);
  dead_ = true;
  cv_.notify_all();
}

// ---- KRwLock ----

s32 KRwLock::rlock(u64 timeout_us) {
  std::unique_lock<std::mutex> lk(m_);
  ++waiters_;
  const bool ok = wait_for_us(cv_, lk, timeout_us, [&] { return (writer_ == 0 && writers_waiting_ == 0) || dead_; });
  --waiters_;
  if (dead_) return static_cast<s32>(CELL_ECANCELED);
  if (!ok) return static_cast<s32>(CELL_ETIMEDOUT);
  ++readers_;
  return 0;
}
s32 KRwLock::tryrlock() {
  std::lock_guard<std::mutex> lk(m_);
  if (writer_ != 0 || writers_waiting_ != 0) return static_cast<s32>(CELL_EBUSY);
  ++readers_;
  return 0;
}
s32 KRwLock::runlock() {
  std::lock_guard<std::mutex> lk(m_);
  if (readers_ == 0) return static_cast<s32>(CELL_EPERM);
  if (--readers_ == 0) cv_.notify_all();
  return 0;
}
s32 KRwLock::wlock(u64 self, u64 timeout_us) {
  std::unique_lock<std::mutex> lk(m_);
  if (writer_ == self) return static_cast<s32>(CELL_EDEADLK);
  ++waiters_;
  ++writers_waiting_;
  const bool ok = wait_for_us(cv_, lk, timeout_us, [&] { return (readers_ == 0 && writer_ == 0) || dead_; });
  --writers_waiting_;
  --waiters_;
  if (dead_) return static_cast<s32>(CELL_ECANCELED);
  if (!ok) {
    cv_.notify_all();  // readers held back by this writer may proceed
    return static_cast<s32>(CELL_ETIMEDOUT);
  }
  writer_ = self;
  return 0;
}
s32 KRwLock::trywlock(u64 self) {
  std::lock_guard<std::mutex> lk(m_);
  if (writer_ == self) return static_cast<s32>(CELL_EDEADLK);
  if (readers_ != 0 || writer_ != 0) return static_cast<s32>(CELL_EBUSY);
  writer_ = self;
  return 0;
}
s32 KRwLock::wunlock(u64 self) {
  std::lock_guard<std::mutex> lk(m_);
  if (writer_ == 0 || writer_ != self) return static_cast<s32>(CELL_EPERM);
  writer_ = 0;
  cv_.notify_all();
  return 0;
}
bool KRwLock::busy() {
  std::lock_guard<std::mutex> lk(m_);
  return readers_ != 0 || writer_ != 0 || waiters_ != 0;
}
void KRwLock::kill() {
  std::lock_guard<std::mutex> lk(m_);
  dead_ = true;
  cv_.notify_all();
}

// ---- KEventQueue ----

s32 KEventQueue::send(const KEvent& e) {
  std::lock_guard<std::mutex> lk(m_);
  if (dead_) return static_cast<s32>(CELL_ESRCH);
  if (q_.size() >= size_) return static_cast<s32>(CELL_EBUSY);
  q_.push_back(e);
  cv_.notify_one();
  return 0;
}
s32 KEventQueue::receive(KEvent& out, u64 timeout_us) {
  std::unique_lock<std::mutex> lk(m_);
  ++waiters_;
  const bool ok = wait_for_us(cv_, lk, timeout_us, [&] { return !q_.empty() || dead_; });
  --waiters_;
  if (dead_) return static_cast<s32>(CELL_ECANCELED);
  if (!ok) return static_cast<s32>(CELL_ETIMEDOUT);
  out = q_.front();
  q_.pop_front();
  return 0;
}
std::vector<KEvent> KEventQueue::try_receive(u32 max) {
  std::lock_guard<std::mutex> lk(m_);
  std::vector<KEvent> r;
  while (!q_.empty() && r.size() < max) {
    r.push_back(q_.front());
    q_.pop_front();
  }
  return r;
}
void KEventQueue::drain() {
  std::lock_guard<std::mutex> lk(m_);
  q_.clear();
}
u32 KEventQueue::queued() {
  std::lock_guard<std::mutex> lk(m_);
  return static_cast<u32>(q_.size());
}
void KEventQueue::kill() {
  std::lock_guard<std::mutex> lk(m_);
  dead_ = true;
  cv_.notify_all();
}

// ---- KEventFlag ----

bool KEventFlag::match(u64 pattern, u32 mode) const {
  if (mode & EVF_WAIT_AND) return (bits_ & pattern) == pattern;
  return (bits_ & pattern) != 0;
}

s32 KEventFlag::wait(u64 pattern, u32 mode, u64* result, u64 timeout_us) {
  std::unique_lock<std::mutex> lk(m_);
  const u64 epoch = cancel_epoch_;
  ++waiters_;
  const bool ok = wait_for_us(cv_, lk, timeout_us, [&] { return match(pattern, mode) || dead_ || cancel_epoch_ != epoch; });
  --waiters_;
  if (result) *result = bits_;
  if (dead_ || cancel_epoch_ != epoch) return static_cast<s32>(CELL_ECANCELED);
  if (!ok) return static_cast<s32>(CELL_ETIMEDOUT);
  if (mode & EVF_WAIT_CLEAR) bits_ &= ~pattern;
  else if (mode & EVF_WAIT_CLEAR_ALL) bits_ = 0;
  return 0;
}
s32 KEventFlag::trywait(u64 pattern, u32 mode, u64* result) {
  std::lock_guard<std::mutex> lk(m_);
  if (result) *result = bits_;
  if (!match(pattern, mode)) return static_cast<s32>(CELL_EBUSY);
  if (mode & EVF_WAIT_CLEAR) bits_ &= ~pattern;
  else if (mode & EVF_WAIT_CLEAR_ALL) bits_ = 0;
  return 0;
}
s32 KEventFlag::set(u64 pattern) {
  std::lock_guard<std::mutex> lk(m_);
  bits_ |= pattern;
  cv_.notify_all();
  return 0;
}
s32 KEventFlag::clear(u64 mask) {
  std::lock_guard<std::mutex> lk(m_);
  bits_ &= mask;
  return 0;
}
u64 KEventFlag::get() {
  std::lock_guard<std::mutex> lk(m_);
  return bits_;
}
u32 KEventFlag::cancel(u64 new_pattern) {
  std::lock_guard<std::mutex> lk(m_);
  const u32 n = waiters_;
  bits_ = new_pattern;
  ++cancel_epoch_;
  cv_.notify_all();
  return n;
}
bool KEventFlag::busy() {
  std::lock_guard<std::mutex> lk(m_);
  return waiters_ != 0;
}
void KEventFlag::kill() {
  std::lock_guard<std::mutex> lk(m_);
  dead_ = true;
  cv_.notify_all();
}

}  // namespace ps3rt
