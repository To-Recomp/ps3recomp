// Order of the two guest callbacks one vblank raises. A flip waiting for the vblank completes at it and its flip handler runs first; the vblank handler follows.
// (The game's command stream waits for a label its vblank handler sets after its flip handler cleared it: the other order delays the stream a whole frame.)
#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>

#include "ps3rt/timed_wait.hpp"

namespace ps3rt::rsx {

class VblankOrder {
 public:
  // GPU thread: a flip starts waiting for the next vblank / its flip handler has run.
  void flip_waiting() { waiting_ = true; }
  void flip_reported() {
    waiting_ = false;
    std::lock_guard<std::mutex> lk(m_);  // the gate re-checks under this lock
    cv_.notify_all();
  }
  // Vblank thread: returns once no flip waits for the vblank (at most `limit`: the GPU thread may be busy elsewhere). True when it did not time out.
  bool gate(std::chrono::microseconds limit) {
    std::unique_lock<std::mutex> lk(m_);
    return timed_wait(cv_, lk, limit, [&] { return !waiting_.load(); });
  }
  void wake() {
    std::lock_guard<std::mutex> lk(m_);
    cv_.notify_all();
  }

 private:
  std::atomic<bool> waiting_{false};
  std::mutex m_;
  std::condition_variable cv_;
};

}  // namespace ps3rt::rsx
