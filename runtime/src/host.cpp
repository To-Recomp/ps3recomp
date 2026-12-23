#include "ps3rt/host.hpp"

#include <atomic>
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
std::function<std::string()> g_fatal_ctx;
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

void set_fatal_context(std::function<std::string()> p) {
  std::lock_guard<std::mutex> lk(g_log_mutex);
  g_fatal_ctx = std::move(p);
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
  std::function<std::string()> ctxp;
  {
    std::lock_guard<std::mutex> lk(g_log_mutex);
    ctxp = g_fatal_ctx;
  }
  if (ctxp) {
    const std::string c = ctxp();
    if (!c.empty()) std::fprintf(stderr, "%s", c.c_str());
  }
  if (h) h(s);
  std::fflush(stderr);
  std::abort();
}

struct HostThread::Impl {
  std::function<void()> fn;
  std::atomic<int> refs{2};  // the running thread and its owner; the last one out deletes
  void release() {
    if (refs.fetch_sub(1) == 1) delete this;
  }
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
  impl->fn = nullptr;  // release what the closure holds before the owner may have gone
  impl->release();
  return 0;
}
#else
void* thread_main(void* p) {
  auto* impl = static_cast<HostThread::Impl*>(p);
  impl->fn();
  impl->fn = nullptr;
  impl->release();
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

void HostThread::join() {
  if (!started_) return;
#if defined(_WIN32)
  WaitForSingleObject(impl_->h, INFINITE);
  CloseHandle(impl_->h);
#else
  pthread_join(impl_->t, nullptr);
#endif
  impl_->release();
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
  impl_->release();
  impl_ = nullptr;
  started_ = false;
}

HostThread::~HostThread() {
  if (started_) detach();
}

namespace {
std::atomic<double> g_time_scale{1.0};
}
void set_time_scale(double scale) { g_time_scale.store(scale > 0 ? scale : 1.0); }
double time_scale() { return g_time_scale.load(); }
u64 scaled_host_us(u64 guest_us) {
  const double k = g_time_scale.load();
  return k == 1.0 ? guest_us : static_cast<u64>(static_cast<double>(guest_us) / k) + 1;
}

// Guest time = accumulated (host delta * scale), so changing the scale never makes time jump.
u64 monotonic_us() {
  static std::mutex m;
  static auto last = std::chrono::steady_clock::now();
  static double acc = 0;
  std::lock_guard<std::mutex> lk(m);
  const auto now = std::chrono::steady_clock::now();
  acc += std::chrono::duration<double, std::micro>(now - last).count() * g_time_scale.load();
  last = now;
  return static_cast<u64>(acc);
}

u64 system_time_us() { return monotonic_us() + 1000000; }

u64 timebase_ticks() {
  const u64 n = monotonic_us() * 1000ull;
  return n / 1000000000ull * kTimebaseFrequency + n % 1000000000ull * 798ull / 10000ull;
}

}  // namespace ps3rt
