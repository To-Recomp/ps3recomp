# SPU and SPURS

Library `ps3rt_spu` (`runtime/spu/`, headers `include/ps3rt/spu.hpp`, `include/ps3rt/spurs.hpp`), lv2 glue and the cellSpurs HLE in `runtime/src/syscalls_spu.cpp`,
`runtime/src/libs_spurs.cpp`. No game bytes are in this repository: everything below describes structure, not content.

## 1. What the game does with SPUs (investigation)

Method: PPU imports of every module (`ps3-info` import tables, NIDs resolved by name), PPU disassembly around the call sites, and a disassembly of the embedded
SPU images with this repository's SPU disassembler.

* No module imports a `sys_spu_*` function. Only the system library (`TLSYSTEM`) issues a raw `sc` for `sys_spu_initialize`. Everything else goes through `cellSpurs`.
* `TLSYSTEM` imports 25 `cellSpurs*` functions. `MOVIESOUND` imports 16 `cellSpurs*`, 9 `cellSpursJq*` and 7 `cellSync*` functions. `TLGRAPHIC` imports none and
  reaches SPURS through the `TLSystem` library.
* Four SPU ELF32-BE images (machine 0x17) are embedded in PRX files (the PRXs are the decrypted ones in the plain input tree):
  | module | content | entry | notes |
  |---|---|---|---|
  | MOVIESOUND | Sofdec movie decoders (CRI DCT / MPV / MPVPS3SPU) | 0x3050 | text 0x21fa0 bytes, data 0x9d80 bytes |
  | TLSYSTEM | Edge LZMA inflate task | 0x3090 | text 0x4ac0 bytes, data 0x30480 bytes |
  | TLGRAPHIC (2 images) | graphics helpers (matrix / depth helpers by name) | 0x3050 | channels 24 and 27 only, no mailboxes |
* All four link at LS 0x3000 (`CELL_SPURS_TASK_TOP`), begin with a 16-byte GUID, take their arguments in r3..r6 and decode completely
  (only strings and data tails do not). Evidence that they are **SPURS tasks** and not SPU threads: they load the quadword at LS 0x2fb0, take word 2 (the
  taskset policy module context at 0x2700), add 0xC4 (`syscallAddr` at 0x27C4) and `bisl` to it with the syscall number in r3; exit codes go to LS 0x2fd0; they read LS 0x80..0x1e0 (the SPURS kernel
  context and the copy of the CellSpurs line); they use `getllar`/`putllc` loops (commands 0xD0, 0xB4).
* There is no other SPU program in the game (no SPURS kernel image either: it lives in the firmware, which is absent).

### cellSpurs calls at start-up, in order

`MOVIESOUND` (movie player start): `_cellSpursAttributeInitialize(attr, rev 2, sdk 0x330000, nSpus, spuPrio 100, ppuPrio 400, exitIfNoWork 0)`,
`cellSpursAttributeSetNamePrefix`, `cellSpursInitializeWithAttribute`, `cellSyncQueueInitialize`, `cellSpursJobQueueAttributeInitialize`,
`_cellSpursCreateJobQueueWithJobDescriptorPool`, `cellSpursJobQueuePort2Create`; later `_cellSpursJobQueuePort2PushJobBody` / `...CopyPushJobBody` + `cellSpursJobQueuePort2Sync`;
a taskset: `_cellSpursTasksetAttributeInitialize`, `cellSpursTasksetAttributeSetName`, `cellSpursCreateTasksetWithAttribute`, `_cellSpursEventFlagInitialize`,
`cellSpursEventFlagAttachLv2EventQueue`, `_cellSpursTaskAttributeInitialize`, `cellSpursCreateTaskWithAttribute`; at run time `cellSpursEventFlagWait/Set`, `cellSyncMutex*`;
teardown: `cellSpursShutdownTaskset`, `cellSpursJoinTaskset`, `cellSpursJobQueuePort2Destroy`, `cellSpursShutdownJobQueue`, `cellSpursJoinJobQueue`, `cellSyncQueueClear`, `cellSpursFinalize`.

`TLSYSTEM` (system library start): `_cellSpursAttributeInitialize`, `cellSpursAttributeSetNamePrefix`, `cellSpursAttributeEnableSpuPrintfIfAvailable`,
`cellSpursAttributeSetSpuThreadGroupType`, `cellSpursInitializeWithAttribute`, (`cellSpursFinalize` on its error path), `_cellSpursTasksetAttribute2Initialize`,
`cellSpursCreateTaskset2`, `_cellSpursQueueInitialize`, `cellSpursQueueAttachLv2EventQueue`, `_cellSpursEventFlagInitialize`, `cellSpursEventFlagAttachLv2EventQueue`,
`cellSpursTaskGetContextSaveAreaSize`, then five times `_cellSpursTaskAttribute2Initialize` + `cellSpursCreateTask2(taskset, id*, elf, argument*, attr2*)`,
then `cellSpursQueuePushBody` (feeding the LZMA task), `cellSpursEventFlagWait`; `cellSpursLFQueue*` and `cellSpursCreateTask` appear in other code paths.

## 2. Design decision

* **A. Emulate the SPURS kernel image**: impossible, the image is firmware.
* **B. (chosen) HLE the cellSpurs API and run the game's own SPU task images on the interpreter.** The PPU side library (create taskset/task/event flag, join, signal) is
  implemented on the guest memory structures; the SPURS kernel and the taskset policy module (what runs on the SPUs and the `syscallAddr` trampoline the tasks call) are
  implemented on the host (`SpursKernel`, one host thread per SPURS SPU, each owning a plain `Spu`). Their ABI (LS kernel context at 0x100, policy module context at 0x2700,
  `syscallAddr` = 0xA70, `stop`-trampolines at 0xA70 / 0x290 / 0x808 detected in `on_stop` by `pc-4`, syscalls 0 EXIT, 1 YIELD, 2 WAIT_SIGNAL, 3 POLL, 4 RECV_WKL_FLAG) follows the
  public RPCS3 documentation and was checked against the instruction sequences of the four shipped images (section 1).
* **C. Rewrite each SPU task for the host (like a PPU function)**: not needed for correctness; it is the performance follow-up for the Sofdec image (section 5).

## 3. Implementation

* `Spu` (`spu_interp.cpp`, `spu_float.hpp`, `spu_tables.cpp`, `spu_channels.cpp`): full ISA (199 opcode forms, table cross-checked by script against RPCS3's opcode table),
  exact non-IEEE single precision (denormal inputs read as zero, underflow gives +0, overflow clamps to 0x7FFFFFFF, exponent 255 is a normal number), `frest/frsqest` tables, `fi`,
  conversions; double precision with default NaN and no flag tracking. Channels: mailboxes (in 4 deep, out 1, out-interrupt), signal notification 1/2 in overwrite or OR mode,
  events, decrementer at 79.8 MHz, MFC (synchronous execution; tag status; DMA lists with stall-and-notify; getllar/putllc/putlluc/putqlluc; sndsig).
  Atomics use a global reservation mutex and a per-word CAS so they interoperate with the PPU's `lwarx/stwcx` emulation (`ppc_cas32`).
* lv2 (`spu_system.cpp`, `syscalls_spu.cpp`): thread groups, 6 SPU slots with a ready queue by priority, `sys_spu_thread_*`, image import/open, stop codes (0x001, 0x002, 0x100..0x102,
  0x110, 0x111), out-interrupt-mailbox events (send/throw event, event flag set bit), the LS window at EA 0xF0000000 + 0x100000 * slot, event queue connections, suspend/resume.
  `sys_raw_spu_*` and isolated SPU calls stay unregistered: the syscall dispatcher aborts naming number and function.
* SPURS (`spurs.cpp`, `libs_spurs.cpp`): workloads (16), taskset policy module with the set semantics below, context save and restore (`ls_pattern`), event flags, attach/detach of
  lv2 event queues to SPURS ports (SPU-side `sys_spu_thread_send_event` is routed to them), shutdown/join, priorities.
  Task set semantics (my own definition; RPCS3's write-back is commented out): `ready` = runnable (running included); `pending_ready` = started by the PPU (merged into `ready` on the
  next PM request); select = first task after `last_scheduled` in `(ready | signalled) & ~running & ~wkl_flag_task`, which becomes running, loses waiting and the consumed signal;
  WAIT_SIGNAL blocking: running -> waiting and not ready; YIELD: running -> waiting but still ready; EXIT: all bits cleared.
  A task blocks only when its context fits (`ls_pattern` covers the stack, enough saved blocks); otherwise the syscall returns `CELL_SPURS_TASK_ERROR_STAT`.

## 4. Verified vs not verified

Verified by tests with hand-computed expectations (`spu_test_isa` 3258 checks, `spu_test_mfc` 522, `spu_test_system` 255, `spu_test_spurs` 256; all pass): every opcode form, FP corner cases listed
in the file, channels, DMA/list/atomics, thread groups and syscalls, start/exit, wait-for-signal with context save and restore, yield-driven task switching on one SPU, two tasksets,
error codes of the taskset operations, SPU thread events from tasks, loud failures. Opcode table: 199/199 identical to RPCS3's.

Not verified against hardware or a real SPURS (inferred): FP edge cases (underflow/overflow/extended range), `frest/frsqest` tables (copied from published tables), list-DMA elements under 16 bytes
(low LS address bits taken from the EA), DP flush behaviour, list stall semantics, the exact bit layout of the taskset (RPCS3 documentation, checked only against the instruction patterns of the
shipped images), the `_cellSpursTaskAttributeInitialize` argument list (inferred from the game's call site: attr, revision, sdk, elf, lsPattern*, argument*), the event flag races between PPU host code
(one mutex) and SPU `putllc` (a PPU write landing between the SPU's compare and write is possible).
Not implemented (fails loudly, naming the item): `dftsv`, non-default DP rounding in `fscrwr`, exit-code containers of tasks, `cellSpursGetSpuGuid`, raw SPUs, isolated SPUs.

## 5. Real run (11 module program, `ps3-run --headless`, RSX GPU)

SPURS start-up, the TLSYSTEM LZMA taskset and its LFQueue now work end to end: the game creates the SPURS instance (5 SPUs), three tasksets (`SpursTasksetLZMA`, `SubTaskSkin`,
`SubTaskAnimation`, 5 tasks each), pushes two jobs through `_cellSpursLFQueuePushBody` (the PPU side implements the cellSync LFQueue algorithm; the queue is ANY2ANY, whose list of waiting
poppers lives in halfword 3 of the first quadword, derived from the pop code of the task image), the tasks wake, decompress and `cellSpursEventFlagWait` returns. The output of the first job
was checked against an independent LZMA decoder (Python `lzma`, raw LZMA1 lc3 lp0 pb2): byte exact (64 KiB of font description data); the second job is 37944 zero bytes (68 byte stream), also exact.
Facts that were needed to get there (all from the task images and RPCS3's documented structures): workload priority 1 is the highest (kernel uses 16 - priority); a task that polls must be
preempted by a higher priority workload (POLL returns bit 1, the task then yields, context saved in `ls_pattern` block order, one block after the other); `CellSpursTaskAttribute2.eaContext` is a 64 bit field;
`_cellSpursLFQueueInitialize` receives the SPURS instance with bit 0 set; `_cellSpursQueueInitialize` is `(spurs, taskset, queue, buffer, size, depth, direction)`.
The run no longer stops: it stays up for 150 s (see job queues below) with all SPURS use served; `CellSpursQueue` pushes were not reached in that time.
`PS3RT_SPU_TRACE=1` prints every MFC command, putllc result, task syscall, dispatch and LFQueue push (very verbose).

SPU interpreter throughput (synthetic integer/load/store loop, Release, one host thread): about 310 million SPU instructions per second. Not measured on the Sofdec image (the movie path is not reached).

### Job queues (cellSpursJq), as implemented

Used by MOVIESOUND (CRI audio, the movie player's decoder jobs use the same runtime). `_cellSpursCreateJobQueueWithJobDescriptorPool(rev, sdk, spurs, jobQueue, attr, pool, ...)` takes the
game's own second SPURS instance (`cellSpursInitializeWithAttribute` on 0x316d0080 in the observed run), `Port2Create(port, jobQueue)`, pushes `(port, descriptor, size)`; `Port2Sync` waits for the
jobs of the port. A job queue is a workload of the SPURS kernel (priority 1, one SPU at a time so jobs run in push order); its SPU threads pop host side descriptors (`SpursJobQueue`).
The PPU visible memory of the queue and port is opaque to the game and is not written; what the game observes are the effects of the jobs (DMA, atomics, completion records in cellSync queues).
Descriptor layout, derived from the observed descriptors and the job binaries: `+0 u64 eaBinary`, `+8 u16 size of the binary in 16 byte units`, `+0x18 u32 size of the scratch buffer` (128 KiB in the
CRI jobs), user data from `+0x30` (CRI: the cellSync queue for completion records, input/output EAs, sizes).
Job binary ("JOBCRT Ver14", position independent, `bi $0` returns): +0x00 16 byte header, entries at +0x10 and +0x18 (branches into the C runtime), `JOBCRT` tag and sizes at +0x30..+0x5F (memory size at
+0x3C). Run state used by the game's runtime, found by running the binaries and reading their code: binary at LS 0x3000, r1 = 0x3FFF0, r0 = a `stop` trampoline of the SPURS kernel, r3 = job context,
r4 = copy of the descriptor in LS; context word +0x14 = LS address of the descriptor, +0x1C = LS address of the scratch buffer (the runtime carves it into 2 KiB blocks), +0x24 = DMA tag; the SPURS kernel
context (spurs EA at LS 0x1C0, spu number 0x1C8, trace buffer 0x210) must exist; the runtime sets `wklSignal` bits in the CellSpurs line through it. Other context words are not read by these jobs.
`cellSyncQueue` is used for completion records: the PPU HLE uses the real CellSyncQueue layout (24 bit positions, in-progress bytes, u64 buffer) under the SPU reservation mutex.
Verification: all CRI jobs of the first 150 s of the real game run to completion (about 160 jobs per second, 33 thousand SPU instructions each, 214 MIPS measured per SPU thread, about 5 percent of one host core);
the mixed audio output (`cellAudio` ring) is real signal, RMS 0.05..0.08, peak 0.2..0.3, no NaN. An unloadable binary, a descriptor outside memory or a job that stops abnormally ends the run with a message.
Tasks: `_cellSpursTaskAttributeInitialize(attr, rev, sdk, elf, ctx*, argument*, ...)` takes a pointer to `{eaContext, sizeContext, lsPattern*, ...}` (read off the MOVIESOUND call site); the task library of the game refuses to block (`cellSpursEventFlagWait` with block) unless `TaskInfo.context_save_storage` (LS 0x2798) is set, which made its decoder tasks exit at once and stalled the movie start.
Debugging: `PS3RT_SPU_TASKWATCH=taskset-hex:lo-hex-hi-hex` (same as LSWATCH for the tasks of one taskset, plus a pc ring and LS dump at task exit), `PS3RT_SPU_LSWATCH=lo-hex-hi-hex` (LS access trace and the last 48 pcs of a failing job), `PS3RT_SPU_STATS=1` (job throughput), `PS3RT_SPU_TRACE=1`.

### Translated blocks
`ps3-gen` finds the SPU ELF images inside the game's modules and writes `SPU_<n>.cpp`: one function per basic block (at most 64
instructions), each instruction being `Spu::exec<OP>` with constant operands (`spu_exec.hpp`, the single definition of the semantics
the interpreter also runs). Blocks end at branches, `stop`, channel accesses and `sync`, and before branch targets (also the ones found
in data words and `ila`). `Spu::run()` enters a block only while the local store holds exactly the words it was translated from
(`spu_recomp.cpp`), so overlays, the game's loaders and unknown code run on the interpreter. LS watches and instruction budgets use the
interpreter; `PS3RT_SPU_INTERP=1` turns the translation off.

Blocks with single precision arithmetic run with MXCSR rounding toward zero (denormals zero) and compute on the host unit: the product
of two floats is exact in double and truncating twice equals truncating once. A lane at or above the host's overflow range falls back to
the scalar SPU arithmetic (`spu_test_float_host` compares the two).

Why: the Sofdec movies are decoded by these images. Interpreted, the opening narration ran at about a third of real time: two thirds
of the audio blocks were silent (chopped sound). Translated, on the same Linux run at real speed, 1 to 7 % are: it plays at full speed.

A movie needs more than translation on an older processor. On an i7-6700K under Windows the first translation still played it at under
half speed (26 frame waits of the game per second instead of 58). What brought it to real time, each measured on that run:
the SPU blocks compiled for AVX2 (`PS3RT_SPU_AVX2`, on by default in the generated project; configure with `-DPS3RT_SPU_AVX2=OFF` for a
processor older than Haswell, which otherwise drops the blocks and interprets); `shufb` and the float conversions forced inline and no
`std::ldexp` call (clang left them as library calls); a lock free page table for the mapping check of every DMA transfer; game threads
that poll with a short sleep no longer spinning a whole processor on Windows.

## 6. Open issues, in order of importance

1. **cellSpursJq beyond the CRI jobs**: only jobs with a plain descriptor were seen; job lists, sync/flush pushes, job semaphores and `eaHigherPriorityJob` style dependencies are not implemented (those functions are not imported by the game).
2. **`CellSpursQueue`** (SubTaskSkin / SubTaskAnimation work queues): the PPU push is implemented against the layout the SPU pop code reads (found by running the game's pop functions on hand built queues; field list in `libs_spurs.cpp`, `+0` pop counter, `+4` push counter, `+8` size, `+0xC` depth, `+0x10` buffer, `+0x18` event port, `+0x1C` direction, `+0x20` waiting popper list, `+0x60` taskset). Not done: PPU pop, TryPush as separate entry, waking SPU tasks waiting for space (only the PPU-side blocking push polls), and the SPU side push (the images contain none). A blocked SPU popper is woken from the first id of its list; the lists are verified only by the SPU code that registers there.
3. **Performance**: see "Translated blocks". Looking up a block (word comparison) is about 16 % of the SPU threads' time; chaining blocks, or tracking writes to the local store instead of comparing, is the next step if a scene needs it.
4. The font-loading abort of the previous run no longer occurs (fixed in the front end); the run now stays up for 150 s with about 60 frames per second of flips.
5. `sys_spu_initialize` is PsRuntime's. SPURS kernel threads poll with a 1 ms wait besides `wake()`.
