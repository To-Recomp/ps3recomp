#include "ps3rt/profile.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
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
  if (name.compare(0, 3, "ppu") == 0) return name;  // every guest PPU thread on its own line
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
  unsigned long long calls = 0, ns = 0, longest = 0;
};
struct ThreadTally {
  std::mutex m;
  std::string thread;
  std::map<CallKey, CallAcc> calls;
};
std::mutex g_tallies_m;
std::vector<ThreadTally*> g_tallies;  // never freed: threads come and go, a table costs a few hundred bytes
thread_local ThreadTally* t_tally = nullptr;
thread_local char t_name[16] = {};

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

bool profile_enabled() { return g_enabled.load(std::memory_order_relaxed); }

void profile_call(const char* name, unsigned caller_lr, long long ns) {
  if (!t_tally) {
    t_tally = new ThreadTally;
    std::lock_guard<std::mutex> lk(g_tallies_m);
    g_tallies.push_back(t_tally);
  }
  std::lock_guard<std::mutex> lk(t_tally->m);
  t_tally->thread = t_name;
  CallAcc& a = t_tally->calls[CallKey{name, caller_lr}];
  ++a.calls;
  a.ns += static_cast<unsigned long long>(ns);
  a.longest = std::max<unsigned long long>(a.longest, static_cast<unsigned long long>(ns));
}

void start_profile_report(double interval_s) {
  static std::atomic<bool> started{false};
  if (started.exchange(true)) return;
  g_enabled = true;
  if (!(interval_s > 0)) interval_s = 1.0;
  std::thread([interval_s] {
    set_thread_name("profile");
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
          std::fprintf(stderr, "[profile call] %-7s %-34s lr 0x%08x: %6.0f ms/s in %llu calls (longest %.2f ms)\n", rows[i].thread.c_str(), rows[i].name.c_str(), rows[i].lr,
                       rows[i].a.ns / 1e6 * 1000.0 / wall_ms, rows[i].a.calls, rows[i].a.longest / 1e6);
      }
      prev = std::move(cur);
      t0 = now;
    }
  }).detach();
}

}  // namespace ps3rt
