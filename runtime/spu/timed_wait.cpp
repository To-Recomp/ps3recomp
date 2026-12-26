#include "ps3rt/timed_wait.hpp"

#if defined(_WIN32)
#include <windows.h>
#endif

namespace ps3rt {

void hires_sleep(std::chrono::microseconds d) {
#if defined(_WIN32)
  // A high resolution waitable timer wakes within about half a millisecond; Sleep() and sleep_for take a whole timer tick (2 ms measured with
  // timeBeginPeriod(1) on Windows 11). Not available before Windows 10 1803: then the sleep is the ordinary one.
  static thread_local HANDLE timer = [] { return CreateWaitableTimerExW(nullptr, nullptr, 0x2 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS); }();
  if (timer) {
    LARGE_INTEGER due;
    due.QuadPart = -static_cast<LONGLONG>(d.count()) * 10;  // 100 ns units, negative: relative
    if (SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
      WaitForSingleObject(timer, INFINITE);
      return;
    }
  }
#endif
  std::this_thread::sleep_for(host_wait_time(d));
}

}  // namespace ps3rt
