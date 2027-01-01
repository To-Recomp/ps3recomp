# ps3recomp

PlayStation 3 (Cell PPU/SPU, RSX) static recompilation toolkit

Front end (SELF-derived ELF/PRX loader, PPC64 + VMX recompiler, SPU), run-time (lv2 kernel, cell* library HLE, RSX to host GPU).

Bring your own game: nothing derived from a game is stored in this repository, and no decryption code or key is either. The player supplies an already decrypted game (see `docs/INPUT.md`).

Regions: Tales of Symphonia Chronicles USA and Europe (also the Europe + Graces f bundle) the Japanese Unisonant Pack's Symphonia, and Tales of Xillia Europe (plays its opening movie and answers the "Play as Jude?" choice of a new game and plays the first event with its subtitled dialogue, `scripts/routes/tox-eur-new-game-character.txt`; the other regions are untried); how to prepare each is in `docs/INPUT.md`, what was run in `docs/WINDOWS.md`.

Status: loader, PPU front end and run-time in progress. See `CONTEXT.md` for the vocabulary and rules.

## Front end (`ppu/`, `src/`, `tools/`)

`ps3-gen <PS3_GAME dir> <out dir>` reads a plain game (`USRDIR/EBOOT.elf`, `USRDIR/MODULE/*.prx`), analyses every module and writes C++ for the run-time
(see `docs/DESIGN.md`): per module a header, `<MOD>_<n>.cpp` files of 150 functions, a function table and a `PS3ModuleDesc`, plus `modules.cpp`
(`ps3gen_modules[]`), `layout.toml` and a `CMakeLists.txt` defining `ps3game_generated` (compile with `-O1`; the code needs C++ exceptions).
Options: `--module NAME` (repeatable), `--analyse-only`, `--no-comments`, `--imports`, `--nids`, `--layout`.

| Tool | What it does |
|---|---|
| `ps3-info <elf/prx> [--relocs] [--analyse [--gaps]]` | segments, process/prx parameters, exports and imports by library with NIDs and SDK names, relocation counts by type, function discovery statistics |
| `ps3-info nid <name>...` | NID of function names (first 4 bytes of SHA-1(name + 16-byte suffix), little endian) |
| `ppu-dis <module> [--at <addr> [n]]`, `ppu-dis --fuzz <n>` | assembler text of every decoded word / a listing / random encodings of every table entry (for the LLVM round trip) |
| `tools/gen_nids.py <rpcs3 checkout>` | regenerates `config/nids.txt` (public SDK names; every name that comes with a NID in the RPCS3 tables is checked against the algorithm) |

**PPU decoder and emitter** (`ppu/ops.def`, `ppu/ppu.cpp`, `ppu/emit.cpp`, semantics in `include/ps3rt/ppu_ops.hpp` and `ppu_vec.hpp`): the full user-mode
PowerPC 64 integer, branch, load/store (incl. byte-reversed, update, multiple, `lwarx/ldarx`, `dcbz` of a 128-byte line), floating point (single and double, `fcti*`,
`fcfid`, FPSCR rounding mode) and AltiVec (all of VMX plus the Cell `lvlx/lvrx/stvlx/stvrx`) instructions. One table (`ops.def`) drives the decoder, the text
formatter and the emitter. The design (a C++ function per guest function, a context struct, big-endian accessors, vectors as little-endian images) follows
the MIT-licensed [XenonRecomp](https://github.com/hedge-dev/XenonRecomp); see `ppu/LICENSE-XenonRecomp.md`. The decoder and the emitter are written for the Cell
(PPC64, 32-bit effective addresses, VMX, no VMX128).

**Verification.**
- `ppu_roundtrip_fuzz` (ctest, needs `llvm-mc`): every instruction of the table with random operands is printed as text, assembled by LLVM and must give the same word
  (the fuzz covers every table entry; a manual run with `tests/ppu_roundtrip.py --module` over the 11 real modules gave 556k round-tripped words, the only differences being data words
  in code segments with set reserved bits). Not covered by LLVM, checked by hand-computed cases only: the Cell-only instructions, `mftb` (LLVM turns it into `mfspr`), cache hints, string instructions.
- `ppu_cases` (ctest): 146 hand-computed cases (`tests/ppu_cases.txt`) cover the integer/logical/shift/rotate/compare families, loads and stores of every size and form,
  reservations, branches (loops, conditional returns, indirect calls, resolved jump tables), CR and SPR moves, FP arithmetic/fused/convert/compare/rounding mode and
  loads/stores, and the AltiVec families (add/sub with saturation, min/max/avg, logic, shifts, rotates, perm, merge, pack/unpack, splat, multiply, multiply-sum,
  sum-across, compares with CR6, float arithmetic, estimates, conversions, rounding, `lvx/stvx/lvlx/lvrx/stvlx/stvrx/lvsl/lvsr/lve*x/stve*x`, VSCR). The generator turns the
  cases into C++ with the same emitter that translates the game, compiles and runs them. Expected values are computed by hand from the ISA. The words are
  assembled once by `tests/mkcases.py` (LLVM) and committed.
- `front_end` (ctest): a synthetic PRX built in memory (relocations, exports/imports, descriptor scan, import thunk, relative jump table, emitted switch).
- `ppu_difftest` (ctest, only with `-DPS3_UNICORN_PYTHON=<python>`): `tools/ppu_difftest.py` generates thousands of random programs per instruction (random registers,
  edge-value pools, every BO/BI form, reservations, `lmw/stmw/lswi/lswx/stswi/stswx`, FP and AltiVec), translates them with the real emitter (`tests/ppu_difftest_gen.cpp`),
  runs the same programs in Unicorn/QEMU and compares r0-r31, CR, XER (SO/OV/CA), LR, CTR, a memory window, and for FP/VMX the FPRs, VRs, FPSCR[RN] and VSCR[SAT].
  Unicorn 2.1.4 only models a 64-bit PPC when patched (its `ctl_set_cpu_model` picks a 32-bit CPU for PPC64: `ppu_difftest.py --patch-unicorn <src>` applies the one-line fix; build
  Unicorn with `-DUNICORN_ARCH=ppc` and replace `libunicorn.so.2` of a venv). Last runs: about 0.9 M integer cases, 30 k FP cases, 205 k AltiVec cases, 0 mismatches.
  Not compared: results the ISA leaves undefined (`div*` by zero/overflow, high word of `divw`/`mulhw`), Cell-only instructions (kept as hand vectors).
  Where QEMU is known to deviate from the ISA the harness skips the field and `ppu_cases.txt` has a hand vector instead: positive overflow of `fcti*` (QEMU returns the NaN pattern),
  NaN source of `vctsxs/vctuxs` (SAT), `stfs` rounding (QEMU truncates), `fmadds` double rounding, `fnm*` in directed rounding modes (QEMU negates before rounding),
  `vexptefp/vlogefp` (QEMU's polynomial is inaccurate; compared with libm to a tolerance), AltiVec float with FPSCR[RN] != nearest (the generated code follows the host mode).

**Result on the Tales of Symphonia Chronicles disc** (BLUS31172, plain files): 11 modules, 27 452 functions, 2.33 M instructions translated, 1 instruction not translated
(a `bcla` in data at the tail of a RATATOSK function), all jump tables resolved (24 + 6..7 per module, none unresolved), 210 MB of C++ (with comments), generated in about 3 s;
EBOOT + SYMPHONIA compile with `-O1`. 1 056 distinct imports: all named by an SDK name or exported by another game module.

**Not verified / limits:** see the end of `docs/DESIGN.md`. No generated program has run yet on a real game from this front end alone: the instruction semantics are tested by
hand vectors, not by a reference interpreter.

## Run-time (`runtime/`, library `ps3rt_runtime`, runner `tools/ps3-run`)

What a translated program links against: guest memory, the lv2 kernel, the library HLE (`cell*`, `sys*`) and the host front end. Generated code
talks to it through `include/ps3rt/abi.hpp` (`ps3rt_call_indirect`, `ps3rt_syscall`, `ps3rt_register_hle`...).

```
ps3-run <PS3_GAME dir> [--bdvd <dir>] [--user-dir <dir>] [--headless] [--virtual-pad] [--gpu rsx|null] [--null-gpu] [--screenshot <s> <file.png>] [--log-hle] [--trace-syscalls] [--trace-fs] [--trace-sync] [--watch ADDR[:LEN]] [--stats] [--exit-after <s>]


Scripted input and inspection: `--press BTN SEC HOLD` (repeatable; CROSS CIRCLE SQUARE TRIANGLE START SELECT L1 L2 R1 R2 L3 R3 UP DOWN LEFT RIGHT) and `--stick LX LY SEC HOLD` hold buttons / the left stick (0..255) from SEC seconds after process start; the script is applied inside `cellPadGetData` on top of whatever a front end publishes, so it also works headless and cannot be overwritten. `--screenshot S FILE` is repeatable. `--sample SEC` prints what every guest thread is looping on (lr histogram and call stacks) and `--trace-hle NAME[,NAME]` logs the named library functions with arguments and result.

Test accelerators and test states (for automated drives, never for normal play): `--time-scale N` makes guest time run N times faster (system time, time base, sleeps, sync timeouts and the vblank clock), `--vblank-hz N` sets the guest flip clock, `--script FILE` runs a commented script (`at`/`wait`/`press`/`stick`/`poke`/`shot`, times in flip-seconds with `--pad-clock flips`; `sig`/`waitfor`/`tap`/`walk`/`patrol`/`mark`/`autoshot`/`quit` follow what the screen shows, see `runtime/include/ps3rt/route_script.hpp` and `scripts/routes/`) and `--poke ADDR VAL AT` writes a guest word at a given time, which edits the game state (reports must say so). Measured here: `--time-scale 4` gives about 1.7x the wall speed during movies and menus (the SPU movie decode is the limit).

Call/branch tracing (opt-in, no change to the generator): `tools/ps3_instrument.py <gen dir> <out dir> MODULE[:LO-HI] ... [--branches]` writes a copy of the generated code in which every function entry (and with `--branches` every conditional branch, with CR0..CR7) of the named modules is logged into a per-thread ring buffer; build that copy instead of the original. The last entries (`PS3RT_TRACE_DUMP=<n>`, default 300) are printed with the guest call stack on a fatal error, a guest fault or a non-zero exit.
Debugging: `--trace-fs` logs every file operation (path, arguments, result). `--watch ADDR[:LEN]` (repeatable) reports every guest read and write of a range with the guest call stack; it uses page protection (a fault handler on Linux, a vectored handler on Windows), single-steps each faulting instruction on x86-64 (Linux SIGTRAP, Windows EXCEPTION_SINGLE_STEP) so no access is missed and a write also prints the new value; other CPUs re-arm a page about 0.5 ms after a hit and miss accesses in that window, and arms ranges that are not mapped yet once the guest maps them. A fatal error, a fault and `sys_process_exit` with a non-zero status print the guest call stack of the thread (return addresses from the r1 back chain).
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
features listed under "Fails loudly" in the RSX section. `--gpu null` (or `--null-gpu`) replaces the RSX by the bring-up GPU that only executes semaphores and flips.

**Libraries implemented** (HLE by NID; the NID of a name is `ps3rt::nid_of`): `sysPrxForUser` (lwmutex, lwcond, TLS, thread create/exit/once/atexit,
process exit, prx load/start/stop, forwarding of the syscall wrappers), `cellSysutil` (callbacks and `cellSysutilCheckCallback`, system parameters,
video out, audio out, message dialog auto-answered, screenshot), `cellSysmodule`, `cellGame` (boot check, data check, content permit, create/delete game data,
PARAM.SFO parameters), `cellSaveData` (list/fixed/auto load and save with the SDK callback protocol; saves are directories under
`/dev_hdd0/home/00000001/savedata/<dir>` with a `PARAM.SFO` and the game's files; the choice in the list stage is automatic: the focused or newest entry;
`cellSaveDataDelete2` deletes the title's newest save without a dialog (RPCS3 semantics, auto-confirmed)), `cellGcmSys` (context and control register in guest memory, command buffer segments with jump words, io mapping,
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

## SPU and SPURS (`runtime/spu/`, library `ps3rt_spu`)

An SPU interpreter (full ISA, channels, MFC with DMA lists and atomics), the lv2 SPU thread group layer (`sys_spu_*`) and a SPURS implementation: the cellSpurs library is HLE'd on guest memory and
the game's own SPU task images run (translated ahead of time by `ps3-gen`, interpreter for everything else) under a host implementation of the SPURS kernel and taskset policy module. Findings, design and open issues (job queues and `CellSpursQueue`
contents are not modelled and stop with a message) are in `docs/SPU.md`. Tests: `spu_test_isa`, `spu_test_mfc`, `spu_test_system`, `spu_test_spurs` (`ctest -R spu_test`).

## RSX (`runtime/rsx/`, library `ps3rt_rsx`)

`RsxGpu` implements the `Gpu` interface: a GPU thread consumes the FIFO in guest memory (`put`/`get` in the control register, old/new jumps, call/return,
non-increment methods), executes the NV406E/NV4097/NV0039/NV3062/NV309E/NV308A/NV3089 methods, and renders with OpenGL 4.3 core. A second thread
paces a 60 Hz vblank; the flip command (method 0xFEAC from `cellGcmSetFlip*`) waits for the next vblank, presents the display buffer, and reports the flip
to the HLE. `ps3-run` uses it by default (`--gpu rsx`); a window gets the GL context from SDL, `--headless` uses a hidden window or, on Linux, a
surfaceless EGL context. No GL header or loader library is needed: functions are fetched through `SDL_GL_GetProcAddress` / `eglGetProcAddress`.

`ps3-run <game> --screenshot <seconds> <file.png>` writes the display buffer of the first flip after that time as a PNG (uncompressed deflate, no zlib) and continues.

**Implemented**
- Surfaces: 1..4 colour targets (A8R8G8B8, X8R8G8B8, R5G6B5, F16/F32 x4, B8, G8B8, X32F, ...), Z16 / Z24S8, pitch and swizzled
  layouts, location local/main, clips, scissor, MRT masks. Surfaces live in GL textures; they are written back to guest memory lazily (before a transfer, a texture upload of an
  overlapping range, or a flip of memory that no surface owns) and re-uploaded after a transfer into them.
- Vertex programs (NV40 microcode, 512 instructions) and fragment programs (fp32/fp16, condition codes, KIL, TEX/TXP/TXD/TXB/TXL, IFE/LOOP/REP, derivatives, texture
  remap masks) are translated to GLSL 430 and cached by content. VP branches BRI/BRB are supported.
- Textures: swizzled, linear, DXT1/3/5, all uncompressed integer and float formats, remap, sRGB, wrap modes, border/clamp modes, filters, LOD bias/clamp, cube maps,
  mip chains, depth formats, unnormalised coordinates. Vertex textures.
- Vertex arrays (all 7 types, CMP, any stride, location local/main), inline arrays, immediate mode (`SET_VERTEX_DATA*`), indexed draws (16/32 bit), primitive restart,
  all primitives (quads and quad strips are split into triangles), blending (separate equations/factors, blend colour), colour logic op, depth/stencil (two-sided),
  alpha test, polygon offset, face culling, clip planes, depth clamp, colour masks, clear (with write masks and scissor), semaphores, `GET_REPORT` / zcull reports.
- Transfers: NV0039 (buffer-to-buffer), NV3089 (scaled/converted image blit with swizzle), NV308A (inline image upload).

**Fails loudly** (log + `abort()`, with the method, value or opcode named): unsupported surface or texture formats, VP CAL/RET/PSH/POP/BRA, unknown FP/VP opcodes, bad guest addresses,
unknown primitive types, invalid FIFO words (reported and skipped), method numbers outside the NV tables. Known methods with a non-default value that are accepted but not
emulated are logged once: multisampled surfaces (rendered as two samples side by side), surface clip origin and window offset (not applied), depth bounds, polygon stipple, signed blend
equations and convolution texture filters (nearest neighbours rendered), different front/back polygon modes, every method listed in the name table that has no implementation. Tiling and zcull regions are accepted and ignored.
Occlusion queries return "visible"; zcull statistics return 0.

**Design notes.** Vertex data are converted on the CPU to float4 per draw. The texture cache validates a checksum (full up to 64 KiB, 8192 strided samples above) once per frame
and after each GPU transfer, because the memory model has no write hook: a CPU write to a texture between two draws of the same frame is not seen. The 1:1 mapping of row 0
to the guest top row means the VP epilogue applies the viewport transform and no surface is flipped on upload/download. RSX CW maps to GL_CCW (the image is mirrored on the host).

**Debugging aids** (environment, off by default): `PS3RT_RSX_LOG=draw,flip,shader` logs every draw (primitive, count, render targets, viewport, blend, masks, program hashes,
bound textures), every flip, and the GLSL of each translated program; `PS3RT_RSX_TRACE=<n>` prints the first n FIFO methods; `PS3RT_RSX_DUMP=<dir>` (+ `PS3RT_RSX_DUMP_MAX`,
`PS3RT_RSX_DUMP_EVERY`) writes the presented frame and every colour surface as PNG at each flip. The frame the RSX hands to the screenshot / PNG dump is opaque (scan-out ignores alpha).

`PS3RT_RSX_STATS=1` prints one line per second: flips/s, draws/s, draw time, vblank wait, texture uploads, shader compiles, surface creations and write-backs, and the per-section cost of `draw()`; `PS3RT_RSX_NOVSYNC=1` makes flips complete without waiting for the 60 Hz clock (measurement only).

**Tests** (`ctest -R rsx`): `rsx_fifo` (decoder), `rsx_formats` (hand-computed pixel/vertex/texture decoding, Morton layout, DXT, half floats), `rsx_program` (microcode
assembler -> GLSL structure), `rsx_ops` (71 shader operations executed on the GPU and compared with values computed by hand), `rsx_textures`, `rsx_gl` (clear, triangle,
blend, depth, indexed, immediate, render-to-texture, write-back, semaphores, flip) and `rsx_sdl_present` (window orientation). The GL tests need an OpenGL 4.3 context
(SDL window or EGL): they exit with code 77 (CTest "skipped") when none can be created. Inputs are hand-built command streams and hand-written microcode words.

**Windows** (cross-built with Zig, `docs/WINDOWS.md`; the CI job "Windows (MSVC)" builds the same sources with MSVC). Run on Windows 11, i7-6700K, GTX 980, headless (hidden window), `--time-scale 1`: launcher, title, Load Game of a save made on Linux (Lloyd on the Memory Circle), field, first field battle, System > Save from the field menu (`NPEB01389_000`: `PARAM.SFO` 2705 bytes, `SAVEDATA.BIN` 10240, `ICON0.PNG` 123389), a new process that loads it again (same party HP, 576 gald), screenshots read by hand; the save written on Windows also loads on Linux. Routes: `scripts/routes/symphonia-chronicles-load-battle-save.txt` and `symphonia-chronicles-reload-check.txt`. One run per machine, so the speeds are indicative:

| scene (between two `mark` lines of the route) | Windows (GTX 980) frames/s | Linux (RX 7800 XT) frames/s |
|---|---|---|
| launcher + opening movie, up to the title menu | 24.4 | 28.9 |
| title, Load Game, loading | 18.9 | 26.3 |
| village, walking to the exit | 29.3 | 32.2 |
| loading the field | 11.5 | 21.7 |
| field, walking to the first monster | 19.3 | 31.8 |
| battle (24 s of game time) | 22.9 | 30.6 |
| battle end, result, field (60 s) | 19.7 | 32.0 |
| field menu and save | 28.2 | 32.2 |

(frames presented per wall-clock second; the game asks for 60 per second, so 30 is half speed; Windows: Windows 11, i7-6700K; Linux: Ryzen 7 9800X3D, Mesa.) Not run on Windows: a save made at the Memory Circle, a long session, a real audio device.

**Not verified**: the SDL window path on a real display (only a hidden window), accuracy against hardware (fog constants, EXP/LOG, DP3 precision,
front-face mapping are derived from the documented behaviour), behaviour on the game's real command streams (the run stops earlier, see the status above).
