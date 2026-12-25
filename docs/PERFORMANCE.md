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
| title -> Load Game | 29.1 | 28.6 | 22.7 | 23.2 |
| loading | 27.5 | 26.8 | 22.5 | 23.7 |
| field | 31.2 | 31.0 | 28.6 | 28.7 |
| field standing | 31.0 | (field) 31.0 | 28.6 | 28.7 |

Findings: the game flips at ~30 per second in the field; the write-back of a 1280x720 target for a 1280x256 texture sampled at its base cost 7 ms (Linux) / 11 ms (Windows)
per frame and is now a GPU copy (texture time 242 -> 12 ms/s on Linux, 368 -> 12 on Windows), but this did not change the frame rate: the frame is paced by the guest, not by the host GPU
(GPU thread < 15 % busy). The timeline shows the render thread queues a flip, the RSX command thread executes it one vblank later (35.8 ms after 19.1 ms), so a flip completes every
second vblank. Cause of that extra vblank not yet found (suspect a semaphore/label wait of the command stream). On Windows the SPURS worker threads use 4.9 cores in the field (Linux 0.2).
60 fps is NOT reached on either host.
