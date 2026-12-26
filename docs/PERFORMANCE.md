# Performance (profiling and measurements)

Profiling aids (all off by default): `ps3-run --profile` (or `PS3RT_PROFILE=1`) prints once per second the CPU time of every thread class (`ppu<N>`, `spurs`, `spu`, `rsx`, `audio`...),
the library calls and syscalls that kept a thread busy or blocked per call site (`[profile call]`, with the first argument, e.g. the time asked of `sys_timer_usleep`) and the RSX counters
(`[rsx stats]`: flips, draws, texture lookup/upload, surface write-back, GPU copies, present, time the command thread waits for the guest or for vblank).
`PS3RT_TIMELINE=<from s>:<ms>` prints, for that window, every call of 20 us or more plus vblank/flip/semaphore/FIFO events in time order (who waits for whom in one frame).
`PS3RT_RSX_LOG=flush` logs each render-target write-back with the access that needed it. `scripts/routes/symphonia-chronicles-perf.txt` is the measurement route
(needs a save made in the field) and `scripts/route-speed.py <stderr>` turns a run into a per-phase table.

## Measured (route above, `--time-scale 1`, frames presented per wall second)

| phase | Linux before | Linux after | Windows before | Windows after |
|---|---|---|---|---|
| title -> Load Game (movie, menu) | 29.1 | 49.0 | 22.7 | 37.3 |
| loading | 27.5 | 46.5 | 22.5 | 32.7 |
| field | 31.2 | 60.0 | 28.6 | 45.0 |
| field battle (24 s) | 29.7 | 55.0 | not reached | not reached |

Title/loading on Linux: the GPU is idle there; the SPU movie decode (about 1.4 cores of interpreted SPU code) is the limit.
Root cause of the 30 fps cadence: the game's command stream waits (semaphore acquire on label 192) for a label its vblank handler sets after its flip handler cleared it.
The runtime ran the vblank handler before the flip handler of the same vblank, so the label was only set one vblank later. The flip that completes at a vblank now reports first.
The write-back of a 1280x720 target for a 1280x256 texture at its base (7 ms Linux, 11 ms Windows per frame) is now a GPU copy.
Open: on Windows the SPURS worker threads still use about 4.9 cores in the field (SPU task slices of 800 ms without a syscall, Linux 0.2). Idle channel polls, repeated getllar and repeated identical DMA gets are throttled now but are not the cause (about 500 polls/s); the cause is not found. It caps Windows at about 45 fps.
