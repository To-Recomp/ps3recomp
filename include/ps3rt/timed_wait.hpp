// Timed condition variable waits that work the same on every host.
#pragma once
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

#if defined(_WIN32)
#include <immintrin.h>
#endif

namespace ps3rt {

// The wait time to hand to condition_variable::wait_for. libc++ on Windows (the Zig build) passes whole milliseconds to the OS, rounded down: a wait of
// 500 us becomes a wait of 0 and returns at once, so a thread that waits in a loop for something with a short timeout spins a core instead of sleeping. Windows waits
// are therefore rounded up to a whole millisecond plus one: a wait of exactly 1 ms is computed against a clock that has moved on by the time the library looks
// at it, so it too is truncated to 0 (the idle SPURS threads spun on that: three cores). Other hosts keep the microseconds asked.
inline std::chrono::microseconds host_wait_time(std::chrono::microseconds d) {
#if defined(_WIN32)
  return d.count() <= 0 ? d : std::chrono::microseconds(((d.count() + 999) / 1000 + 1) * 1000);
#else
  return d;
#endif
}

// std::this_thread::sleep_for with the same rule: libc++ on Windows truncates to whole milliseconds, so a sleep of 30 us is Sleep(0), a busy yield loop.
inline void host_sleep(std::chrono::microseconds d) { std::this_thread::sleep_for(host_wait_time(d)); }

// Sleeps for about `d` without a timer tick of granularity where the host has a better timer (Windows 10+: wakes within half a millisecond of the
// request, never earlier than ~0.5 ms for a shorter one). Elsewhere the ordinary sleep.
void hires_sleep(std::chrono::microseconds d);

// A guest sleep (sys_timer_usleep): on Windows a sleep is at least a timer tick (1-2 ms) however short, which turns a game's 300 us polling loop into 2 ms steps and lengthens every
// wait of the frame. A polling sleep (under 0.7 ms) waits on the high resolution timer alone and may wake up to half a millisecond late: spinning for it cost a whole
// processor for a game thread that polls all the time, which the SPU threads decoding a movie need. A longer one is a timer wait that ends early plus a `pause`
// loop up to the time asked (`pause` and not yield: it leaves the hyperthread sibling the core). Other hosts sleep.
inline void precise_sleep(std::chrono::microseconds d) {
#if defined(_WIN32)
  if (d >= std::chrono::microseconds(100) && d <= std::chrono::microseconds(700)) {
    hires_sleep(d);
    return;
  }
  const auto until = std::chrono::steady_clock::now() + d;
  if (d > std::chrono::microseconds(700)) hires_sleep(d - std::chrono::microseconds(700));  // wakes 0..0.55 ms late, so before `until`
  while (std::chrono::steady_clock::now() < until)
    for (int i = 0; i < 32; ++i) _mm_pause();
#else
  std::this_thread::sleep_for(d);
#endif
}

template <class Pred>
bool timed_wait(std::condition_variable& cv, std::unique_lock<std::mutex>& lk, std::chrono::microseconds d, Pred pred) {
  return cv.wait_for(lk, host_wait_time(d), pred);
}
inline std::cv_status timed_wait(std::condition_variable& cv, std::unique_lock<std::mutex>& lk, std::chrono::microseconds d) {
  return cv.wait_for(lk, host_wait_time(d));
}

}  // namespace ps3rt
