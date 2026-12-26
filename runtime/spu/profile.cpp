#include "ps3rt/profile.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#include <tlhelp32.h>
#else
#include <dirent.h>
#include <sys/prctl.h>
#include <unistd.h>
#endif

namespace ps3rt {

namespace {

// Thread class: the name without its trailing digits ("ppu-12" -> "ppu-", "spu0" -> "spu").
std::string class_of(std::string name) {
  if (name.compare(0, 3, "ppu") == 0 || name.compare(0, 5, "spurs") == 0) return name;  // every guest PPU thread and every SPURS SPU on its own line
  while (!name.empty() && (name.back() >= '0' && name.back() <= '9')) name.pop_back();
  while (!name.empty() && (name.back() == '-' || name.back() == '_')) name.pop_back();
  return name.empty() ? "other" : name;
}

std::atomic<bool> g_enabled{false};

// Call tallies: one table per thread (locked by its owner for every call and by the reporter once per interval, so uncontended in practice).
struct CallKey {
  const char* name;
  unsigned lr;
  bool operator<(const CallKey& o) const { return name != o.name ? name < o.name : lr < o.lr; }
};
struct CallAcc {
  unsigned long long calls = 0, ns = 0, longest = 0, arg0 = 0;
};
struct ThreadTally {
  std::mutex m;
  std::string thread;
  std::map<CallKey, CallAcc> calls;
};
// ---- timeline window (PS3RT_TIMELINE) ----
struct TlEvent {
  long long t_ns;     // end of the call / moment of the event, since the process started recording
  long long dur_ns;
  const char* name;
  unsigned lr;
  unsigned long long a, b;
  char thread[12];
};
std::atomic<bool> g_timeline_on{false};
std::atomic<size_t> g_tl_n{0};
std::vector<TlEvent> g_tl;  // sized once before the window opens
std::chrono::steady_clock::time_point g_tl_t0;
thread_local char t_name[16] = {};

void timeline_add(const char* name, unsigned lr, long long dur_ns, unsigned long long a, unsigned long long b) {
  const size_t i = g_tl_n.fetch_add(1, std::memory_order_relaxed);
  if (i >= g_tl.size()) return;
  TlEvent& e = g_tl[i];
  e.t_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - g_tl_t0).count();
  e.dur_ns = dur_ns;
  e.name = name;
  e.lr = lr;
  e.a = a;
  e.b = b;
  std::memcpy(e.thread, t_name, 11);
  e.thread[11] = 0;
}

std::mutex g_tallies_m;
std::vector<ThreadTally*> g_tallies;  // never freed: threads come and go, a table costs a few hundred bytes
thread_local ThreadTally* t_tally = nullptr;
struct Sample {
  std::string name;
  double cpu_ms = 0;  // accumulated CPU time of one thread (user + kernel)
};

#if defined(_WIN32)
using SetDesc = HRESULT(WINAPI*)(HANDLE, PCWSTR);
using GetDesc = HRESULT(WINAPI*)(HANDLE, PWSTR*);

double filetime_ms(const FILETIME& f) { return static_cast<double>((static_cast<ULONGLONG>(f.dwHighDateTime) << 32) | f.dwLowDateTime) / 1e4; }

std::map<unsigned long, Sample> sample_threads() {
  std::map<unsigned long, Sample> out;
  static const GetDesc get_desc = reinterpret_cast<GetDesc>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleA("kernel32.dll"), "GetThreadDescription")));
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
  if (snap == INVALID_HANDLE_VALUE) return out;
  THREADENTRY32 te;
  te.dwSize = sizeof te;
  const DWORD pid = GetCurrentProcessId();
  for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
    if (te.th32OwnerProcessID != pid) continue;
    HANDLE h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, te.th32ThreadID);
    if (!h) continue;
    FILETIME c, e, k, u;
    Sample s;
    if (GetThreadTimes(h, &c, &e, &k, &u)) s.cpu_ms = filetime_ms(k) + filetime_ms(u);
    if (get_desc) {
      PWSTR w = nullptr;
      if (SUCCEEDED(get_desc(h, &w)) && w) {
        for (const wchar_t* p = w; *p; ++p) s.name.push_back(*p < 128 ? static_cast<char>(*p) : '?');
        LocalFree(w);
      }
    }
    CloseHandle(h);
    out[te.th32ThreadID] = std::move(s);
  }
  CloseHandle(snap);
  return out;
}
#else
std::map<unsigned long, Sample> sample_threads() {
  std::map<unsigned long, Sample> out;
  DIR* d = opendir("/proc/self/task");
  if (!d) return out;
  while (dirent* e = readdir(d)) {
    if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
    Sample s;
    char path[96];
    std::snprintf(path, sizeof path, "/proc/self/task/%s/schedstat", e->d_name);
    if (FILE* f = std::fopen(path, "r")) {  // first field: nanoseconds on a CPU
      unsigned long long ns = 0;
      if (std::fscanf(f, "%llu", &ns) == 1) s.cpu_ms = static_cast<double>(ns) / 1e6;
      std::fclose(f);
    }
    std::snprintf(path, sizeof path, "/proc/self/task/%s/comm", e->d_name);
    if (FILE* f = std::fopen(path, "r")) {
      char buf[32] = {};
      if (std::fgets(buf, sizeof buf, f)) s.name = buf;
      std::fclose(f);
      while (!s.name.empty() && (s.name.back() == '\n' || s.name.back() == ' ')) s.name.pop_back();
    }
    out[std::strtoul(e->d_name, nullptr, 10)] = std::move(s);
  }
  closedir(d);
  return out;
}
#endif

}  // namespace

// PS3RT_TIMELINE=<from s>:<ms> opens the window that many seconds into the run; PS3RT_TIMELINE=@<mark>[+<s>]:<ms> opens it <s> seconds after
// the route's `mark <mark>` step (a moment the clock cannot name: the first battle of a patrol).
namespace {
std::string g_tl_mark;
double g_tl_delay = -1, g_tl_ms = 0;
std::atomic<bool> g_tl_started{false};

void parse_timeline_env() {
  const char* e = std::getenv("PS3RT_TIMELINE");
  if (!e) return;
  if (*e == '@') {
    const char* colon = std::strchr(e, ':');
    if (!colon || std::sscanf(colon + 1, "%lf", &g_tl_ms) != 1) return;
    std::string spec(e + 1, colon);
    g_tl_delay = 0;
    const size_t plus = spec.find('+');
    if (plus != std::string::npos) g_tl_delay = std::atof(spec.c_str() + plus + 1), spec.resize(plus);
    g_tl_mark = spec;
  } else {
    std::sscanf(e, "%lf:%lf", &g_tl_delay, &g_tl_ms);
  }
}

// Records the window and prints it, in time order, in one write (a write per line costs about a millisecond on Windows with a redirected stderr).
void run_timeline(double delay_s, double ms) {
  if (g_tl_started.exchange(true)) return;
  set_thread_name("timeline");
  std::this_thread::sleep_for(std::chrono::duration<double>(delay_s));
  g_tl.assign(1u << 20, TlEvent{});
  g_tl_n = 0;
  g_tl_t0 = std::chrono::steady_clock::now();
  g_timeline_on = true;
  std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(ms));
  g_timeline_on = false;
  const size_t n = std::min(g_tl_n.load(), g_tl.size());
  std::sort(g_tl.begin(), g_tl.begin() + n, [](const TlEvent& x, const TlEvent& y) { return x.t_ns - x.dur_ns < y.t_ns - y.dur_ns; });
  std::string text;
  char line[192];
  std::snprintf(line, sizeof line, "[timeline] %zu events in %.0f ms (start of call, thread, what, duration, call site, first argument, result)\n", n, ms);
  text += line;
  for (size_t i = 0; i < n; ++i) {
    const TlEvent& e = g_tl[i];
    std::snprintf(line, sizeof line, "[timeline] %10.3f ms %-8s %-28s %8.3f ms lr 0x%08x a 0x%llx b 0x%llx\n", (e.t_ns - e.dur_ns) / 1e6, e.thread, e.name, e.dur_ns / 1e6, e.lr, e.a, e.b);
    text += line;
  }
  std::fwrite(text.data(), 1, text.size(), stderr);
  std::fflush(stderr);
}
}  // namespace


void set_thread_name(const char* name) {
  std::strncpy(t_name, name, 15);
#if defined(_WIN32)
  static const SetDesc set_desc = reinterpret_cast<SetDesc>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleA("kernel32.dll"), "SetThreadDescription")));
  if (!set_desc) return;
  wchar_t w[16] = {};
  for (int i = 0; i < 15 && name[i]; ++i) w[i] = static_cast<unsigned char>(name[i]);
  set_desc(GetCurrentThread(), w);
#else
  char buf[16] = {};
  std::strncpy(buf, name, 15);
  prctl(PR_SET_NAME, buf, 0, 0, 0);
#endif
}

void profile_event(const char* what, unsigned long long a, unsigned long long b) {
  if (g_timeline_on.load(std::memory_order_relaxed)) timeline_add(what, 0, 0, a, b);
}

std::atomic<unsigned long long> g_counts[2];
void profile_count(int which) { g_counts[which].fetch_add(1, std::memory_order_relaxed); }

bool profile_enabled() { return g_enabled.load(std::memory_order_relaxed); }

void profile_timeline_mark(const char* name) {
  if (g_tl_mark.empty() || g_tl_mark != name || g_tl_ms <= 0 || !g_enabled.load(std::memory_order_relaxed)) return;
  std::thread([] { run_timeline(g_tl_delay, g_tl_ms); }).detach();
}

void profile_call(const char* name, unsigned caller_lr, long long ns, unsigned long long arg0, unsigned long long result) {
  if (g_timeline_on.load(std::memory_order_relaxed) && (ns >= 20000 || std::strstr(name, "Flip") != nullptr)) timeline_add(name, caller_lr, ns, arg0, result);
  if (!t_tally) {
    t_tally = new ThreadTally;
    std::lock_guard<std::mutex> lk(g_tallies_m);
    g_tallies.push_back(t_tally);
  }
  std::lock_guard<std::mutex> lk(t_tally->m);
  t_tally->thread = t_name;
  CallAcc& a = t_tally->calls[CallKey{name, caller_lr}];
  ++a.calls;
  a.arg0 = arg0;
  a.ns += static_cast<unsigned long long>(ns);
  a.longest = std::max<unsigned long long>(a.longest, static_cast<unsigned long long>(ns));
}

void start_profile_report(double interval_s) {
  static std::atomic<bool> started{false};
  if (started.exchange(true)) return;
  g_enabled = true;
  if (!(interval_s > 0)) interval_s = 1.0;
  parse_timeline_env();
  std::thread([interval_s] {
    set_thread_name("profile");
    if (g_tl_mark.empty() && g_tl_ms > 0 && g_tl_delay >= 0) std::thread([] { run_timeline(g_tl_delay, g_tl_ms); }).detach();
    using clock = std::chrono::steady_clock;
    auto prev = sample_threads();
    auto t0 = clock::now();
    for (;;) {
      std::this_thread::sleep_for(std::chrono::duration<double>(interval_s));
      const auto now = clock::now();
      const double wall_ms = std::chrono::duration<double, std::milli>(now - t0).count();
      auto cur = sample_threads();
      std::map<std::string, double> per_class;
      double total = 0;
      for (const auto& [tid, s] : cur) {
        const auto it = prev.find(tid);
        const double used = std::max(0.0, s.cpu_ms - (it == prev.end() ? 0.0 : it->second.cpu_ms));
        per_class[class_of(s.name)] += used;
        total += used;
      }
      std::vector<std::pair<std::string, double>> v(per_class.begin(), per_class.end());
      std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
      std::string line;
      for (const auto& [n, ms] : v) {
        if (ms < 5.0 * wall_ms / 1000.0) continue;  // under 0.5 % of a core
        char b[64];
        std::snprintf(b, sizeof b, " %s %.0f", n.c_str(), ms * 1000.0 / wall_ms);
        line += b;
      }
      static unsigned long long c0 = 0, c1 = 0;
      const unsigned long long n0 = g_counts[0].load(), n1 = g_counts[1].load();
      std::fprintf(stderr, "[profile] SPU idle channel polls %.0f/s, throttled %.0f/s\n", (n0 - c0) * 1000.0 / wall_ms, (n1 - c1) * 1000.0 / wall_ms);
      c0 = n0, c1 = n1;
      std::fprintf(stderr, "[profile] CPU ms per second by thread:%s | total %.0f (%.1f cores)\n", line.c_str(), total * 1000.0 / wall_ms, total / wall_ms);
      {  // library calls and syscalls that took more than 2 % of the interval on one thread, per call site
        struct Row { std::string thread, name; unsigned lr; CallAcc a; };
        std::vector<Row> rows;
        std::vector<ThreadTally*> tallies;
        {
          std::lock_guard<std::mutex> lk(g_tallies_m);
          tallies = g_tallies;
        }
        for (ThreadTally* t : tallies) {
          std::lock_guard<std::mutex> lk(t->m);
          for (const auto& [k, a] : t->calls)
            if (a.ns / 1e6 > 0.02 * wall_ms) rows.push_back({t->thread, k.name, k.lr, a});
          t->calls.clear();
        }
        std::sort(rows.begin(), rows.end(), [](const Row& x, const Row& y) { return x.a.ns > y.a.ns; });
        for (size_t i = 0; i < rows.size() && i < 8; ++i)
          std::fprintf(stderr, "[profile call] %-7s %-34s lr 0x%08x: %6.0f ms/s in %llu calls (longest %.2f ms, r3 0x%llx)\n", rows[i].thread.c_str(), rows[i].name.c_str(), rows[i].lr,
                       rows[i].a.ns / 1e6 * 1000.0 / wall_ms, rows[i].a.calls, rows[i].a.longest / 1e6, rows[i].a.arg0);
      }
      prev = std::move(cur);
      t0 = now;
    }
  }).detach();
}

}  // namespace ps3rt
