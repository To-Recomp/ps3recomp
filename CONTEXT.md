# ps3recomp

Static recompiler and run-time for PlayStation 3 games (Cell PPU, SPU, RSX). Game-agnostic: per-game facts live in the game repository (`tos-recomp` for Tales of Symphonia Chronicles).

## Language

- **Plain input**: the player supplies a *decrypted* `PS3_GAME` tree: `EBOOT.elf` and the `*.prx` modules as plain ELF64 (type `ET_EXEC` 2 or PRX 0xFFA4), data files as on the disc. The repository never reads SELF, EBOOT.BIN, SPRX, PKG or an encrypted ISO.
- **Module**: one ELF/PRX. A PRX is position independent and carries relocations in a `PT_PROC_SPECIFIC` segment (type `0x700000a4`); at prepare time each PRX gets a fixed load address and the translated code is specific to it. The run-time maps modules at those addresses.
- **Function descriptor (OPD)**: PS3's PPC64 ABI with 32-bit pointers: a descriptor is `{u32 entry, u32 toc}`; a call through a pointer loads both and sets r2. Indirect calls resolve the entry address in the dispatch table.
- **NID**: 32-bit id of an exported/imported function or variable: first 4 bytes (little endian) of SHA-1(name + fixed 16-byte suffix). Imports are resolved by NID to a host (HLE) function.
- **lv2 syscall**: `sc` with the number in r11 and arguments in r3..r10.
- **HLE function**: a host implementation of a `cell*` or `sys_*` library function, called with the guest context.
- **RSX**: the GPU. The game writes commands into a FIFO in main memory (`cellGcm`); the run-time interprets the NV4097/NV3089/NV0039 methods and renders on the host GPU.
- **Origin**: how the analysis found a function (entry, export, descriptor in data, `bl` target, tail call, sweep, import stub). A function can have several.
- **Import thunk**: the `li/oris/lwz/lwz/lwz/mtctr/bctr` sequence of a libstub entry; it loads a descriptor from the import slot and jumps to it.
- **Jump table**: the table a `bctr` indexes; resolved by the analysis, it becomes a `switch` over the target addresses.
- **Layout**: the fixed base address of every module (`config/modules.toml`), shared by the translation and the run-time.
- **SPU**: the Cell's synergistic processors. Programs (SPU ELF) embedded in the modules are run by an SPU interpreter, scheduled through `sys_spu_*` and `cellSpurs` HLE.

## Rules

- Nothing derived from a game is committed. Public SDK knowledge (library function names, NID derivation, syscall numbers, RSX method numbers) may be.
- No decryption code, no keys.
- Differential tests against an independent reference are the correctness bar for the instruction sets.
- Heavy jobs one at a time (`flock /var/tmp/heavy.lock nice -n 19 ...`), builds `-j4`, build trees under `/var/tmp`.
- Base for the PPU front end: the MIT-licensed XenonRecomp already vendored in `tov-recomp/xenon` (PPC64 + VMX recompiler); keep its license file and attribution when importing it.
- **Guest thread**: a PPU thread of the program, run on its own host thread with a large stack (the host call stack is the guest call stack). `ThreadExit` is the C++ exception that unwinds it.
- **HLE entry**: the run-time record of a library function (library, NID, host function, descriptor address). Imports nobody implements resolve to a trap entry that aborts with library and NID when called.
- **Gpu**: the interface between `cellGcmSys` and the RSX implementation (`include/ps3rt/gpu.hpp`); `AbortingGpu` by default, `NullGpu` for bring-up.
- **Front end**: the host side of cellPad, cellAudio and cellSysutil events (`include/ps3rt/frontend.hpp`); SDL2 implements it.
