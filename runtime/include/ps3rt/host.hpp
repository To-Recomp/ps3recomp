// Host services: logging, fatal errors, host threads with a chosen stack size, clocks.
#pragma once
#include <chrono>
#include <cstdarg>
#include <functional>
#include <string>

#include "ps3rt/types.hpp"

namespace ps3rt {

enum class LogLevel { Trace, Info, Warn, Error };

// printf-style logging to stderr (thread safe); a sink may replace it (tests).
void log(LogLevel level, const char* fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;
void set_log_sink(std::function<void(LogLevel, const std::string&)> sink);
void set_log_min_level(LogLevel level);

// Fatal run-time error: logs "FATAL: ..." and calls the fatal handler. The default handler flushes and aborts the process; a
// test installs a handler that throws. Never returns.
[[noreturn]] void fatal(const char* fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 1, 2)))
#endif
    ;
void set_fatal_handler(std::function<void(const std::string&)> handler);
// Text appended to every fatal() report (the run-time provides the guest call stack of the failing thread).
void set_fatal_context(std::function<std::string()> provider);

std::string vformat(const char* fmt, va_list ap);
std::string format(const char* fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 1, 2)))
#endif
    ;

// A host thread with an explicit stack size (guest call stacks are host call stacks).
class HostThread {
 public:
  HostThread() = default;
  ~HostThread();
  HostThread(const HostThread&) = delete;
  HostThread& operator=(const HostThread&) = delete;
  bool start(std::function<void()> fn, std::size_t stack_size);
  void join();
  void detach();
  bool joinable() const { return started_; }
  struct Impl;

 private:
  Impl* impl_ = nullptr;
  bool started_ = false;
};

// Test accelerator (ps3-run --time-scale N): guest time runs N times faster than host time. system time, the time base, guest sleeps,
// sync-object timeouts and the RSX vblank clock all follow it, so the game's own delta-time logic stays coherent.
void set_time_scale(double scale);
double time_scale();
// Host microseconds for a guest duration (the duration divided by the time scale).
u64 scaled_host_us(u64 guest_us);

// Microseconds on a monotonic clock since the first call (sys_time_get_system_time).
u64 monotonic_us();
// lv2 system time (sys_time_get_system_time): monotonic microseconds with a fixed non-zero origin.
u64 system_time_us();
// Time base ticks (79.8 MHz) derived from the monotonic clock.
u64 timebase_ticks();
constexpr u64 kTimebaseFrequency = 79800000;

}  // namespace ps3rt
