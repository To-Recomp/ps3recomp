# ps3recomp

PlayStation 3 (Cell PPU/SPU, RSX) static recompilation toolkit

Front end (SELF-derived ELF/PRX loader, PPC64 + VMX recompiler, SPU), run-time (lv2 kernel, cell* library HLE, RSX to host GPU).

Bring your own game: nothing derived from a game is stored in this repository, and no decryption code or key is either. The player supplies an already decrypted game (see `docs/INPUT.md`).

Status: loader, PPU front end and run-time in progress. See `CONTEXT.md` for the vocabulary and rules.

## Run-time (`runtime/`, library `ps3rt_runtime`, runner `tools/ps3-run`)

What a translated program links against: guest memory, the lv2 kernel, the library HLE (`cell*`, `sys*`) and the host front end. Generated code
talks to it through `include/ps3rt/abi.hpp` (`ps3rt_call_indirect`, `ps3rt_syscall`, `ps3rt_register_hle`...).

```
ps3-run <PS3_GAME dir> [--bdvd <dir>] [--user-dir <dir>] [--headless] [--null-gpu] [--log-hle] [--trace-syscalls] [--stats] [--exit-after <s>]
```

`ps3-run` is linked with the program `ps3-gen` produced (`-DPS3RT_GAME_LIB=<library defining ps3gen_modules>`, or a generated project that links the
`ps3rt_runner` library). SDL2 (window, game controller, audio) is used when found, or downloaded with `-DPS3RT_FETCH_SDL=ON`; `--headless` runs
without a window or audio device (the guest still sees one idle, connected pad).

**Memory** (`ps3rt::Memory`): one 4 GiB reservation (`mmap` / `VirtualAlloc`), pages committed on demand, big-endian accessors for host code.
Map: modules at their translated bases from 0x00010000, HLE descriptors 0x0F000000, libc/guest heap 0x20000000 (256 MiB), `sys_memory_allocate`
0x30000000 (213 MiB, what `sys_memory_get_user_memory_size` reports), `sys_mmapper`/`sys_vm` 0x40000000, RSX local memory 0xC0000000, thread stacks
(main thread first, size from `sys_process_param`) 0xD0000000. The stack, TLS (`sys_initialize_tls`: image at +0x30, r13 = block + 0x7030) and
argv/envp of the main thread are laid out as the real loader does.

**Threads**: every PPU thread is a host thread with a 64 MiB (lazily committed) stack (the host call stack is the guest call stack);
`sys_ppu_thread_exit` / `sys_process_exit` unwind it with a C++ exception, so generated code must be compiled with exceptions. All kernel objects are
thread safe; waiters are woken in arrival order (priorities are accepted and ignored).

**File system** (`ps3rt::Vfs`): `/dev_bdvd` and `/app_home` read-only on the player's files, `/dev_hdd0`, `/dev_hdd1`, `/dev_flash`, `/dev_usb000`
below `--user-dir`. Paths are normalised (`..` cannot leave a mount), looked up case-insensitively when the exact name is missing, directory listings
start with `.` and `..`. `CellFsStat` (52 bytes packed) and `CellFsDirent` (258 bytes) are the SDK layouts.

**lv2 syscalls implemented** (by name, numbers from the public lv2 table in `runtime/src/syscall_names.inc`): `sys_process_getpid/getppid/get_sdk_version/exit*`
`_sys_process_get_paramsfo`; `_sys_ppu_thread_create/exit`, `sys_ppu_thread_start/join/detach/yield/get_priority/set_priority/rename/get_stack_information/get_join_state`;
`sys_mutex_*`, `sys_cond_*` (+`signal_to`), `sys_semaphore_*`, `sys_rwlock_*`, `sys_event_queue_*` (create/destroy/receive/tryreceive/drain), `sys_event_port_*`,
`sys_event_flag_*` (create/destroy/wait/trywait/set/clear/get/cancel), `sys_timer_*` (+`_sys_timer_start`, `usleep`, `sleep`), `sys_time_*`;
`sys_memory_*` (allocate, free, containers, user memory size), `sys_mmapper_*` (address, shared memory, map/unmap), `sys_vm_*`; `sys_fs_*` (open, read, write,
close, opendir/readdir/closedir, stat/fstat, mkdir/rmdir/unlink/rename, lseek, ftruncate/truncate, fsync, access, disk_free, get_block_size);
`sys_tty_write/read`; `sys_ss_random_number_generator`; `_sys_prx_load_module/start_module/stop_module/unload_module/register_library/get_module_id_by_name...`.
The user-space lwmutex/lwcond are implemented as library functions (`sys_lwmutex_*`, `sys_lwcond_*`), keeping the `sys_lwmutex_t` fields (owner, recursion
count, sleep queue id) in guest memory consistent.

**Aborts loudly** (log + `abort()` naming the missing item and the guest `lr`): every other syscall (`sys_spu_*`, `sys_rsx_*`, `sys_overlay_*`, `sys_net_*`,
`_sys_lwmutex_*`/`_sys_lwcond_*` raw kernel calls, `sys_ppu_thread_stop/restart`...); every imported library function without an implementation
(the trap entry names library, NID, name when known, arguments and caller); `cellSpurs*`/`cellSpursJq*` (SPU agent), `cellSync` barrier/rwm/lfqueue,
`cellPngDec`/`cellJpgDec`/`cellDmux`/`cellVdec`/`cellAdec`, `cellHttp`/`cellSsl`, `sys_prx_exitspawn_with_level`, `sys_game_process_exitspawn*`, the RSX
(`Gpu` interface: `AbortingGpu` by default). Without `--null-gpu` the first `cellGcmInit` ends the run with `Gpu::attach: no RSX implementation is linked`.

**Libraries implemented** (HLE by NID; the NID of a name is `ps3rt::nid_of`): `sysPrxForUser` (lwmutex, lwcond, TLS, thread create/exit/once/atexit,
process exit, prx load/start/stop, forwarding of the syscall wrappers), `cellSysutil` (callbacks and `cellSysutilCheckCallback`, system parameters,
video out, audio out, message dialog auto-answered, screenshot), `cellSysmodule`, `cellGame` (boot check, data check, content permit, create/delete game data,
PARAM.SFO parameters), `cellSaveData` (list/fixed/auto load and save with the SDK callback protocol; saves are directories under
`/dev_hdd0/home/00000001/savedata/<dir>` with a `PARAM.SFO` and the game's files; the choice in the list stage is automatic: the focused or newest entry;
`cellSaveDataDelete2` returns `NOTSUPPORTED`), `cellGcmSys` (context and control register in guest memory, command buffer segments with jump words, io mapping,
tiles, display buffers, flip commands, vblank/flip handlers through the `Gpu` hooks), `sys_io` (`cellPad` with controller state from the front end,
`cellKb`/`cellMouse` report no device), `cellAudio` (ports, read index, `cellAudioAddData`, a 48 kHz mixer thread delivering stereo blocks to the
front end), `sceNp` (offline), `sceNpTrophy` (unlock state kept in a ps3rt file; the disc's trophy pack is not read), `cellNetCtl` (disconnected), `cellRtc`,
`cellL10n` (UTF-8/16/32, UCS-2/4, ISO-8859, Shift-JIS, EUC-JP and the other code pages through iconv / `MultiByteToWideChar`).

**Tests** (`ctest`): NID vectors (known SDK NIDs computed with `sha1sum`), allocators and big-endian memory, kernel objects with real threads
(mutex contention, lwmutex, cond, semaphore, rwlock, event queue/port/flag, timer, memory, mmapper, tty), file system, printf formatting, l10n conversions,
save data layout and round trip, cellGcm command buffer and flips with the bring-up GPU, pad/audio/sync/rtc, and a fake guest program run through
`Runtime::run_main` (module mapper, import resolution game-first-then-HLE, PRX load/start, thread join, process exit status, aborts of unknown imports).

**Not verified** (no game window, no real program yet): SDL front end behaviour (compiled, not run with a display), the exact layout of the structures
for libraries not exercised by a test (they follow the public SDK headers), behaviour against the real game binaries.
