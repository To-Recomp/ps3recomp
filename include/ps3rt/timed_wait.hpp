// Timed condition variable waits that work the same on every host.
#pragma once
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace ps3rt {

// The wait time to hand to condition_variable::wait_for. libc++ on Windows (the Zig build) passes whole milliseconds to the OS, rounded down: a wait of
// 500 us becomes a wait of 0 and returns at once, so a thread that waits in a loop for something with a short timeout spins a core instead of sleeping. Windows waits
// are therefore rounded up to a whole millisecond (the timer tick is a millisecond there anyway); other hosts keep the microseconds asked.
inline std::chrono::microseconds host_wait_time(std::chrono::microseconds d) {
#if defined(_WIN32)
  return d.count() <= 0 ? d : std::chrono::microseconds(((d.count() + 999) / 1000) * 1000);
#else
  return d;
#endif
}

// std::this_thread::sleep_for with the same rule: libc++ on Windows truncates to whole milliseconds, so a sleep of 30 us is Sleep(0), a busy yield loop.
inline void host_sleep(std::chrono::microseconds d) { std::this_thread::sleep_for(host_wait_time(d)); }

template <class Pred>
bool timed_wait(std::condition_variable& cv, std::unique_lock<std::mutex>& lk, std::chrono::microseconds d, Pred pred) {
  return cv.wait_for(lk, host_wait_time(d), pred);
}
inline std::cv_status timed_wait(std::condition_variable& cv, std::unique_lock<std::mutex>& lk, std::chrono::microseconds d) {
  return cv.wait_for(lk, host_wait_time(d));
}

}  // namespace ps3rt
