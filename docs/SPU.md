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

## 5. Open issues, in order of importance

1. **`CellSpursQueue` / `CellSpursLFQueue`**: init and attach succeed, `cellSpursQueuePushBody` / `_cellSpursLFQueuePushBody` abort with a message. The layout is shared with the SPU side queue code inside the
   task images; it can be recovered by reading the pop code in the TLSYSTEM image (the `lqd`/`getllar` sequences on the queue line). TLSYSTEM's first task feed hits this.
2. **cellSpursJq job queues** (used by MOVIESOUND for the movie decoder): create/destroy/sync succeed, pushes abort with a dump of the first 64 bytes of the job descriptor. The job descriptor, the job
   binary format (raw SPU code or these ELFs) and the SPU-side job queue kernel must be reverse engineered from that dump and from the PPU wrapper at the push call sites.
3. **Performance**: the interpreter executes the Sofdec image (MPEG decode) at roughly interpreter speed; if movies stutter the next step is a block translator or SIMD fast paths for the hot loops.
4. `sys_spu_initialize` is PsRuntime's; its numbers (6 usable SPUs) match the slot count used here.
5. SPURS kernel threads poll the taskset with a 1 ms timed wait in addition to `wake()`; a task signalled from an SPU (task library code) can take up to 1 ms to be seen.
