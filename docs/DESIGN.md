# Design of the front end

`ps3-gen <PS3_GAME> <out>` turns a plain (decrypted) PS3 game into C++ for the run-time. Nothing it reads or writes is stored in this
repository.

## Pipeline

1. **Load** (`src/elf.cpp`): `EBOOT.elf` (ET_EXEC) and every `USRDIR/MODULE/*.prx` (e_type 0xFFA4). Read: program headers, the process
   parameter segment (`0x60000001`: SDK version, primary priority, stack size, malloc page size), the PRX parameter segment (`0x60000002`:
   libent/libstub ranges of an ET_EXEC), the TLS segment, the module info of a PRX (its file offset is `p_paddr` of the first segment) and the
   relocation segment `0x700000a4` (24-byte entries: offset, value segment index, address segment index, type, addend).
   Export entries (libent: management `0x8000` and library `0x1`) and import entries (libstub, 0x2c bytes: NIDs, descriptor slots) are decoded;
   variables follow the functions in the export arrays.
2. **Place** (`Module::build_image(base)`, `config/modules.toml`): segment *i* is mapped at `base + p_vaddr` (a PRX is linked at 0 with its
   segments contiguous), then the relocations are applied (`R_PPC64_ADDR32`, `ADDR16_LO/HI/HA`, `REL24`, `REL14`, `ADDR64`, `REL64`,
   `ADDR16_LO_DS`; an unknown type is an error). The run-time calls the same function, so the translated code and the mapped memory agree.
3. **Analyse** (`src/analysis.cpp`): see below.
4. **Emit** (`ppu/emit.cpp`, driven by `src/codegen.cpp`): one C++ function per guest function, files of 150 functions, a header per module with all
   declarations, a function table and a `PS3ModuleDesc` per module (`include/ps3rt/abi.hpp`), `modules.cpp`, a `CMakeLists.txt`.

## Module layout

The EBOOT sits at its link address (`0x10000`). PRX modules get fixed bases so that generated code can embed absolute addresses (relocated
function pointers, `lis/ori` constants): `config/modules.toml` gives `first_base` (`0x01000000`), `align` and `gap` (`0x10000`) and an `order`;
each module takes its extent (end of its last segment, rounded to 64 KiB) plus the gap; `[bases]` pins a module. Overlaps are an error. The
placement used is written to `<out>/layout.toml` and into each `PS3ModuleDesc`; at run time the runner maps every module at `desc.base`.

## Analysis

Discovery is recursive descent over decoded code, seeded by:

- the module entry (OPD at `e_entry`, or the `module_start` management export) and every exported function (descriptor -> entry);
- **function descriptors found in data**: pairs `{entry, toc}` in non-executable segments where `entry` is a code word and `toc` is the module TOC
  (the TOC is the one the export descriptors agree on);
- import call thunks named by the libstub tables, and the targets of `bl` (and of `b`/`bc` that leave a function).

A function ends at its first unconditional terminator (`blr`, `bctr`, `b`, `tw 31`) that no earlier forward branch jumps beyond; a branch
is a tail call when it crosses another known entry or goes before the function. Unreferenced code that starts with `stdu r1`, `mflr r0`
or `std rX,-N(r1)` right after a function (or 16-aligned) is added by a sweep.

**Jump tables.** For each `bctr` the instructions before it are traced backwards (constants from `li/lis/ori/addi/addis`, TOC loads `lwz rX,d(r2)`):
`mtctr` fed by `lwzx` (absolute entries) or by `add` of an `lwzx` (+ optional `extsw`) and a constant (entries relative to a base) gives the
table address; the entry count comes from the preceding `cmplwi N` + conditional branch (`bgt/bge/ble`); the entries must decode as code. The `bctr`
becomes `switch (ctx.ctr.u32) { case <target>: goto loc_<target>; ... }`. A `bctr` after `lwz r0,0(rX)` (descriptor load) is an
indirect tail call and goes through `ps3rt_call_indirect`; anything else would be reported as unresolved (none in the translated game).
Tables stored inside the code are skipped by the walker and by the emitter.

**Import thunks.** `li r12,0; oris r12,r12,hi; lwz r12,lo(r12); std r2,40(r1); lwz r0,0(r12); lwz r2,4(r12); mtctr r0; bctr` is recognised; the
slot (`hi:lo`) is the libstub slot the loader fills with a descriptor address. The thunk is translated like any function.

**TOC.** All functions of a module use the module TOC; descriptors with another TOC would be reported (`distinct TOC values`).

## Emitter conventions

See `include/ps3rt/abi.hpp`. Highlights: guest registers live in `PPCContext` (no host caching across instructions), 64-bit semantics throughout
(record forms compare the full 64-bit result with 0), 32-bit effective addresses (`uint32_t(ra + d)`), `PS3RT_POLL()` at function entry and backward
branches, `bl` = `ctx.lr = next; callee(ctx, base);`, `blr` = `return;`, `sc` = `ps3rt_syscall`, vectors as little-endian images with
`PPC_VB/VH/VW` element mapping.

## Limits

- Code that rewrites its return address, `setjmp/longjmp`, computed returns, self-modifying code and `lswx/lswi/stswx/stswi` are not translated
  (they become a `ps3rt_unimplemented` call naming the address).
- FPSCR exception flags and FP exception enables are not modelled (only the rounding mode, mirrored to the host FPU with `fesetround`); the
  reciprocal/square-root/exp/log estimates (`fres`, `frsqrte`, `vrefp`, `vrsqrtefp`, `vexptefp`, `vlogefp`) are exact instead of table based.
  AltiVec float arithmetic follows the scalar RN setting of the host FPU instead of always rounding to nearest; VSCR[NJ] (denormal flushing) is ignored.
- `lwarx/stwcx.` are emulated with a compare-and-swap on the value read (ABA is accepted); `eieio/sync/lwsync` are full fences.
- The decoder covers the user-mode PowerPC 64 instruction set with AltiVec and the Cell additions (`lvlx/lvrx/stvlx/stvrx`, `ldbrx/stdbrx`);
  hypervisor/supervisor instructions are rejected as illegal.
