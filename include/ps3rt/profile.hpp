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
// longest call, first argument of the last call: the time asked of a sleep, the object waited on), so a game thread that spends its frame in sys_timer_usleep, an event wait or a semaphore shows up with its call site.
void profile_call(const char* name, unsigned caller_lr, long long ns, unsigned long long arg0 = 0, unsigned long long result = 0);

// Frame timeline: PS3RT_TIMELINE=<from seconds>:<length ms> (or @<route mark>[+<seconds>]:<length ms>) records, for that window of the run, every library call or syscall that lasted 20 us or more
// (thread, name, call site, duration, first argument, result) and the events the RSX and the flip commands raise (`vblank`, `flip queued`, `flip executed`, `flip done`),
// and prints them in time order when the window ends: who waits for whom in one frame. One event costs a few tens of nanoseconds; nothing is recorded outside the window.
// Counters printed (events per second) by the profile report: 0 = SPU channel count polls that found nothing, 1 = of those, the ones that slept.
void profile_count(int which);

// A route `mark NAME` step ran: opens the timeline window when PS3RT_TIMELINE=@NAME[+delay s]:<ms> asked for it.
void profile_timeline_mark(const char* name);

void profile_event(const char* what, unsigned long long a = 0, unsigned long long b = 0);

}  // namespace ps3rt
