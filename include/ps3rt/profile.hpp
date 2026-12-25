// Profiling aid: names host threads and, when enabled, reports the CPU time of every thread once per interval.
#pragma once

namespace ps3rt {

// Names the calling host thread (OS thread name, shown by top/perf/debuggers and used by the report). At most 15 characters are kept.
void set_thread_name(const char* name);

// ps3-run --profile / PS3RT_PROFILE=1: a reporter thread prints one `[profile]` line per `interval_s` seconds with the CPU time
// (ms per second of wall time) of every thread class: guest PPU threads (`ppu-N`), SPU/SPURS workers, the RSX command thread,
// the RSX clock/vblank threads, audio and the rest. A class is the thread name without trailing digits. Safe to call once.
void start_profile_report(double interval_s);

// True once start_profile_report() ran (cheap: one relaxed load). Library calls and syscalls are then timed with profile_call().
bool profile_enabled();

// Adds one call of the library function or syscall `name` made from guest address `caller_lr` that took `ns` nanoseconds to the calling thread's
// tally; the report prints the entries that kept a thread busy or blocked for more than 2 % of the interval (`calls` of the interval, total ms,
// longest call), so a game thread that spends its frame in sys_timer_usleep, an event wait or a semaphore shows up with its call site.
void profile_call(const char* name, unsigned caller_lr, long long ns);

}  // namespace ps3rt
