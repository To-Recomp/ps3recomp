// Timed waits must wait: a wait for a fraction of a millisecond may not return at once (libc++ on Windows truncates it to 0 ms and the caller spins).
#include <chrono>
#include <condition_variable>
#include <mutex>

#include "check.hpp"
#include "ps3rt/timed_wait.hpp"

using namespace ps3rt;
using std::chrono::microseconds;

int main() {
  // the time handed to the OS: a whole number of milliseconds, one more than needed, on Windows, as asked elsewhere; never less than asked, zero stays zero
  CHECK_EQ(host_wait_time(microseconds(0)).count(), 0);
#if defined(_WIN32)
  CHECK_EQ(host_wait_time(microseconds(1)).count(), 2000);
  CHECK_EQ(host_wait_time(microseconds(500)).count(), 2000);
  CHECK_EQ(host_wait_time(microseconds(1000)).count(), 2000);  // exactly 1 ms is not safe either
  CHECK_EQ(host_wait_time(microseconds(1001)).count(), 3000);
  CHECK_EQ(host_wait_time(microseconds(2500)).count(), 4000);
#else
  CHECK_EQ(host_wait_time(microseconds(500)).count(), 500);
  CHECK_EQ(host_wait_time(microseconds(1001)).count(), 1001);
#endif

  // behaviour: nobody signals, so the wait times out, after at least the time asked, and each of many short waits takes time (a spinning wait would finish them in microseconds)
  std::mutex m;
  std::condition_variable cv;
  std::unique_lock<std::mutex> lk(m);
  const auto t0 = std::chrono::steady_clock::now();
  const int rounds = 20;
  for (int i = 0; i < rounds; ++i) CHECK(!timed_wait(cv, lk, microseconds(500), [] { return false; }));
  const auto elapsed = std::chrono::duration_cast<microseconds>(std::chrono::steady_clock::now() - t0).count();
  CHECK(elapsed >= rounds * 400);  // 20 waits of 0.5 ms: at least 8 ms (the timer may overshoot, never undershoot by this much)
  CHECK(timed_wait(cv, lk, microseconds(300), [] { return true; }));  // a true predicate returns at once
  return TEST_RESULT();
}
