#include "ps3rt/host.hpp"

#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <process.h>
#include <windows.h>
#else
#include <pthread.h>
#endif

namespace ps3rt {

namespace {
std::mutex g_log_mutex;
std::function<void(LogLevel, const std::string&)> g_sink;
std::function<void(const std::string&)> g_fatal;
LogLevel g_min = LogLevel::Info;
}  // namespace

std::string vformat(const char* fmt, va_list ap) {
  va_list ap2;
  va_copy(ap2, ap);
  const int n = std::vsnprintf(nullptr, 0, fmt, ap2);
  va_end(ap2);
  if (n <= 0) return {};
  std::string s(static_cast<std::size_t>(n) + 1, '\0');
  std::vsnprintf(&s[0], s.size(), fmt, ap);
  s.resize(static_cast<std::size_t>(n));
  return s;
}

std::string format(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  std::string s = vformat(fmt, ap);
  va_end(ap);
  return s;
}

void set_log_sink(std::function<void(LogLevel, const std::string&)> sink) {
  std::lock_guard<std::mutex> lk(g_log_mutex);
  g_sink = std::move(sink);
}
void set_log_min_level(LogLevel level) { g_min = level; }

void log(LogLevel level, const char* fmt, ...) {
  if (level < g_min) return;
  va_list ap;
  va_start(ap, fmt);
  std::string s = vformat(fmt, ap);
  va_end(ap);
  std::lock_guard<std::mutex> lk(g_log_mutex);
  if (g_sink) {
    g_sink(level, s);
    return;
  }
  static const char* const names[] = {"T", "I", "W", "E"};
  std::fprintf(stderr, "[ps3rt %s] %s\n", names[static_cast<int>(level)], s.c_str());
}

void set_fatal_handler(std::function<void(const std::string&)> handler) {
  std::lock_guard<std::mutex> lk(g_log_mutex);
  g_fatal = std::move(handler);
}

void fatal(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  std::string s = vformat(fmt, ap);
  va_end(ap);
  std::function<void(const std::string&)> h;
  {
    std::lock_guard<std::mutex> lk(g_log_mutex);
    h = g_fatal;
    if (!g_sink) std::fprintf(stderr, "[ps3rt FATAL] %s\n", s.c_str());
    else g_sink(LogLevel::Error, "FATAL: " + s);
  }
  if (h) h(s);
  std::fflush(stderr);
  std::abort();
}

struct HostThread::Impl {
  std::function<void()> fn;
#if defined(_WIN32)
  HANDLE h = nullptr;
#else
  pthread_t t{};
#endif
};

namespace {
#if defined(_WIN32)
unsigned __stdcall thread_main(void* p) {
  auto* impl = static_cast<HostThread::Impl*>(p);
  impl->fn();
  return 0;
}
#else
void* thread_main(void* p) {
  auto* impl = static_cast<HostThread::Impl*>(p);
  impl->fn();
  return nullptr;
}
#endif
}  // namespace

bool HostThread::start(std::function<void()> fn, std::size_t stack_size) {
  impl_ = new Impl;
  impl_->fn = std::move(fn);
#if defined(_WIN32)
  impl_->h = reinterpret_cast<HANDLE>(_beginthreadex(nullptr, static_cast<unsigned>(stack_size), thread_main, impl_,
                                                     STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr));
  started_ = impl_->h != nullptr;
#else
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, stack_size);
  started_ = pthread_create(&impl_->t, &attr, thread_main, impl_) == 0;
  pthread_attr_destroy(&attr);
#endif
  if (!started_) {
    delete impl_;
    impl_ = nullptr;
  }
  return started_;
}

// The Impl is leaked on purpose when the thread is detached (it runs the closure that owns it); it is small.
void HostThread::join() {
  if (!started_) return;
#if defined(_WIN32)
  WaitForSingleObject(impl_->h, INFINITE);
  CloseHandle(impl_->h);
#else
  pthread_join(impl_->t, nullptr);
#endif
  delete impl_;
  impl_ = nullptr;
  started_ = false;
}

void HostThread::detach() {
  if (!started_) return;
#if defined(_WIN32)
  CloseHandle(impl_->h);
#else
  pthread_detach(impl_->t);
#endif
  impl_ = nullptr;
  started_ = false;
}

HostThread::~HostThread() {
  if (started_) detach();
}

u64 monotonic_us() {
  static const auto t0 = std::chrono::steady_clock::now();
  return static_cast<u64>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count());
}

u64 timebase_ticks() {
  static const auto t0 = std::chrono::steady_clock::now();
  const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
  // ticks = ns * 79.8e6 / 1e9 computed without overflow for runs of years.
  return static_cast<u64>(ns) / 1000 * 79 + static_cast<u64>(ns) / 1000 * 8 / 10 + (static_cast<u64>(ns) % 1000) * 798 / 10000;
}

}  // namespace ps3rt
