// ps3recomp generated-code ABI.
//
// This header is the contract between the code `ps3-gen` emits (Cell PPU functions translated to C++) and the run-time
// (`runtime/`, lv2 kernel, cell* HLE, RSX). Generated code includes only this header. The run-time implements everything
// declared `extern` below. Additions are made additively; nothing that is here is renamed.
//
// Terms (see CONTEXT.md): function descriptor (OPD) = { u32 entry, u32 toc }; guest address = 32-bit effective address;
// `base` = host pointer to a 4 GiB reservation, guest address `ea` lives at `base + ea` (big-endian bytes).
//
// ---------------------------------------------------------------------------------------------------------------------
// 1. Translated function
//
//     PPC_FUNC(name)  ==  void name(PPCContext& ctx, uint8_t* base)
//
//   * One host function per guest function (entry address in `PS3FuncMapping`). The function reads its arguments from
//     `ctx` (r3..r10, f1..f13, v2..v13), runs, and `return`s where the guest executes `blr`; results are in r3 / f1 / v2.
//   * Guest registers are NOT cached in host locals across calls: `ctx` is the only state. A callee-saved register is
//     therefore preserved exactly as the guest program preserves it (the guest prologue/epilogue does it).
//   * `bl target` is emitted `ctx.lr = <address after the bl>; target(ctx, base);` (a direct host call, only inside one module:
//     calls between modules always go through the import stubs, i.e. through `ps3rt_call_indirect`).
//   * `b target` leaving the function (tail call) is `target(ctx, base); return;`.
//   * Branches inside one function are `goto loc_<address>` labels. A branch that goes backwards (and every function entry)
//     is preceded by `PS3RT_POLL()` so that a cooperative scheduler can interleave guest threads.
//   * `blr` is `return;`. A `blr` is never conditional on `lr`: the host call stack models the guest call stack, the value of
//     `ctx.lr` is only data (saved with `mflr`). Code that rewrites its return address (setjmp/longjmp, coroutines, exception
//     unwinders) is not supported by this ABI and is reported by the generator, not translated silently.
//   * The host stack is the guest call stack: guest threads must run on host threads with a large stack (>= 16 MiB).
//
// 2. Indirect calls, function descriptors, imports
//
//   * `bctrl` / `bctr` (not a resolved jump table) is `ps3rt_call_indirect(ctx, base, ctx.ctr.u32)` (+ `return;` for `bctr`).
//     The argument is the ENTRY address (what `lwz r0,0(descriptor)` loaded into ctr); the TOC (r2) was already loaded by
//     the guest sequence `lwz r2,4(descriptor)`. `ps3rt_call_indirect` finds the host function registered for that
//     entry address (the module function tables, plus the HLE entries below) and calls it. An address with no function
//     is fatal: the run-time logs "no function at 0x........" and aborts (never a silent return).
//   * An import is a 4-byte slot of the module's stub table (libstub `stub address array`) that the loader fills at load
//     time with the guest address of a descriptor. The guest import thunk (`lwz r12,slot; lwz r0,0(r12); lwz r2,4(r12);
//     mtctr r0; bctr`) is translated like any other code. The run-time resolves each import (library name, NID):
//       - exported by another loaded game module -> the descriptor address of that export;
//       - otherwise an HLE function: the run-time allocates a descriptor {entry = H, toc = 0} in a reserved guest region
//         (e.g. 0x0F000000+, outside any module range) and registers a PPCFunc for entry address H. An HLE PPCFunc reads
//         its arguments from `ctx.r[3..10]` / `ctx.f[1..13]`, writes the result to `ctx.r[3]` and returns (`blr`).
//     The run-time API for that is `ps3rt_register_hle` below.
//   * `ps3rt_hle(ctx, base, id)` is the escape hatch for generated code that must call a run-time service by a stable small
//     id (used for `td`/`tw` traps with a custom vector, not for imports).
//   * Variable imports (NID of a data symbol) are 4-byte slots holding the guest address of the variable; the loader fills
//     them from the exporting module or from an HLE variable allocated by the run-time.
//
// 3. lv2 system calls
//
//   * `sc` is `ps3rt_syscall(ctx, base);` : syscall number in `ctx.r[11]`, arguments `ctx.r[3..10]`, result in `ctx.r[3]`
//     (negative = CELL_E* error code, as lv2). `sc` with LEV=1 (hypervisor call) is a fatal "unsupported hvcall".
//
// 4. Dispatch table / module tables
//
//   * Each translated module exports one `PS3ModuleDesc` (see below). The generated `modules.cpp` defines
//         extern const PS3ModuleDesc* const ps3gen_modules[]; extern const size_t ps3gen_module_count;
//     The run-time maps each module's plain ELF/PRX from the player's PS3_GAME directory at `desc->base` (same loader the
//     generator used: `ps3rec::Module::map`, which applies the PRX relocations), registers every `PS3FuncMapping` of
//     every module into its dispatch table (guest entry address -> host function) and starts the first module at
//     `desc->entry`. Load addresses are fixed and equal at translation and at run time (`config/modules.toml`).
//
// 5. Memory model
//
//   * All guest accesses are `PPC_LOAD_*` / `PPC_STORE_*` with a 32-bit address expression; big-endian bytes at `base + ea`.
//   * Plain loads and stores are not atomic as a pair but each is a single host access (no tearing on aligned data).
//   * `sync`, `lwsync`, `eieio` -> `ps3rt_fence()` (full fence), `isync` -> compiler barrier.
//   * `lwarx/ldarx` record {ea, value} in `ctx.reserve_*`; `stwcx./stdcx.` succeed iff the reservation is for that address
//     and a host compare-and-swap from the recorded value succeeds (the usual emulation; ABA is accepted).
//   * `dcbz` zeroes the 128-byte Cell cache line containing the address. `dcbt/dcbf/dcbst/icbi/dcbtst` are no-ops.
//
// 6. Vectors (VMX/AltiVec, 32 registers)
//
//   * A vector register holds the 128-bit guest value as a little-endian host integer: `u8[15 - k]` is guest byte k,
//     `u32[3 - k]` is guest word k (k = 0 is the most significant element, the one at the lowest memory address).
//     Lane-parallel operations (vaddfp, vand ...) therefore index the arrays directly; position-dependent ones use the
//     PPC_VB/PPC_VH/PPC_VW/PPC_VD index macros. `lvx/stvx` load/store the 16 bytes reversed.
//
// 7. Unimplemented / invalid
//
//   * `ps3rt_unimplemented(ctx, address, what)` logs and aborts. The generator emits it for any instruction or analysis
//     result it cannot translate, so a run shows exactly what is missing. It never returns.
// ---------------------------------------------------------------------------------------------------------------------
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#if defined(_MSC_VER)
#include <stdlib.h>
#define PS3RT_RESTRICT __restrict
#define PS3RT_INLINE __forceinline
#define PS3RT_NOINLINE __declspec(noinline)
#define PS3RT_UNREACHABLE() __assume(0)
#define PS3RT_BSWAP16(x) _byteswap_ushort(x)
#define PS3RT_BSWAP32(x) _byteswap_ulong(x)
#define PS3RT_BSWAP64(x) _byteswap_uint64(x)
#define PS3RT_LIKELY(x) (x)
#define PS3RT_UNLIKELY(x) (x)
#else
#define PS3RT_RESTRICT __restrict__
#define PS3RT_INLINE inline __attribute__((always_inline))
#define PS3RT_NOINLINE __attribute__((noinline))
#define PS3RT_UNREACHABLE() __builtin_unreachable()
#define PS3RT_BSWAP16(x) __builtin_bswap16(x)
#define PS3RT_BSWAP32(x) __builtin_bswap32(x)
#define PS3RT_BSWAP64(x) __builtin_bswap64(x)
#define PS3RT_LIKELY(x) __builtin_expect(!!(x), 1)
#define PS3RT_UNLIKELY(x) __builtin_expect(!!(x), 0)
#endif

// The context layout, the vector representation and the byte swaps assume a little-endian host (x86-64, AArch64).
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "ps3rt requires a little-endian host"
#endif

#define PPC_JOIN(x, y) x##y
#define PPC_FUNC(x) void x(PPCContext& PS3RT_RESTRICT ctx, uint8_t* base)
#define PPC_EXTERN_FUNC(x) extern PPC_FUNC(x)
#define PPC_FUNC_IMPL(x) extern "C" PPC_FUNC(x)

// ---- registers -------------------------------------------------------------------------------------------------------

union PPCRegister
{
    int8_t s8;
    uint8_t u8;
    int16_t s16;
    uint16_t u16;
    int32_t s32;
    uint32_t u32;
    int64_t s64;
    uint64_t u64;
    float f32;
    double f64;
};

struct PPCXERRegister
{
    uint8_t so;
    uint8_t ov;
    uint8_t ca;
    uint8_t bytecount; // XER[57:63], the string-instruction byte count (lswx/stswx)
};

// One 4-bit CR field. `un` aliases `so` (floating point compares set "unordered" in the 4th bit).
struct PPCCRRegister
{
    uint8_t lt;
    uint8_t gt;
    uint8_t eq;
    union
    {
        uint8_t so;
        uint8_t un;
    };

    template<typename T>
    PS3RT_INLINE void compare(T left, T right, const PPCXERRegister& xer) noexcept
    {
        lt = left < right;
        gt = left > right;
        eq = left == right;
        so = xer.so;
    }

    PS3RT_INLINE void compareF(double left, double right) noexcept
    {
        un = left != left || right != right;
        lt = !un && (left < right);
        gt = !un && (left > right);
        eq = !un && (left == right);
    }

    PS3RT_INLINE uint32_t pack() const noexcept { return (uint32_t(lt) << 3) | (uint32_t(gt) << 2) | (uint32_t(eq) << 1) | uint32_t(so); }
    PS3RT_INLINE void unpack(uint32_t nibble) noexcept
    {
        lt = (nibble >> 3) & 1;
        gt = (nibble >> 2) & 1;
        eq = (nibble >> 1) & 1;
        so = nibble & 1;
    }
};

// The 128-bit guest value as a little-endian host integer (see section 6 of the header comment).
union alignas(16) PPCVRegister
{
    int8_t s8[16];
    uint8_t u8[16];
    int16_t s16[8];
    uint16_t u16[8];
    int32_t s32[4];
    uint32_t u32[4];
    int64_t s64[2];
    uint64_t u64[2];
    float f32[4];
    double f64[2];
};

// Guest element index -> host array index.
#define PPC_VB(k) (15 - (k))
#define PPC_VH(k) (7 - (k))
#define PPC_VW(k) (3 - (k))
#define PPC_VD(k) (1 - (k))

// FPSCR as the guest sees it (bit 0 = MSB). The rounding mode (RN, bits 30-31) is mirrored to the host FPU by the run-time
// helpers in `ppu_ops.hpp` whenever the guest writes it; exception flags are kept as written/sticky-set by the helpers
// that raise them, but FP exceptions never trap (all enable bits are treated as disabled).
struct PPCFPSCRRegister
{
    uint32_t value = 0;
};

// ---- context ---------------------------------------------------------------------------------------------------------

struct alignas(64) PPCContext
{
    PPCRegister r[32];          // r1 = stack pointer, r2 = TOC, r13 = thread pointer, r3..r10 arguments, r3 result
    PPCRegister f[32];          // f64 view; f32 values are held converted to double as the hardware does
    PPCVRegister v[32];         // VMX; v0..v31
    PPCCRRegister cr[8];
    PPCXERRegister xer;
    uint64_t lr;
    PPCRegister ctr;
    PPCFPSCRRegister fpscr;
    uint32_t vscr;              // bit 16 NJ, bit 0 SAT
    uint32_t vrsave;
    uint64_t msr;
    // lwarx/ldarx reservation
    uint32_t reserve_valid;     // 0 or 1
    uint32_t reserve_ea;
    uint64_t reserve_val;       // value read by the reserving load, host order
    uint32_t reserve_size;      // 4 or 8
    // Cooperative scheduler: decremented by PS3RT_POLL(), the run-time refills it (e.g. 4096) in ps3rt_poll_slow.
    int32_t poll;
    uint32_t thread_id;         // run-time owned (lv2 thread id); generated code never touches it
    uint64_t user[4];           // run-time owned scratch (e.g. pointer to the thread object)
};

typedef void PPCFunc(PPCContext& PS3RT_RESTRICT ctx, uint8_t* base);

// ---- memory accessors ------------------------------------------------------------------------------------------------

PS3RT_INLINE uint16_t ps3rt_ld16(const uint8_t* p) { uint16_t v; std::memcpy(&v, p, 2); return PS3RT_BSWAP16(v); }
PS3RT_INLINE uint32_t ps3rt_ld32(const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return PS3RT_BSWAP32(v); }
PS3RT_INLINE uint64_t ps3rt_ld64(const uint8_t* p) { uint64_t v; std::memcpy(&v, p, 8); return PS3RT_BSWAP64(v); }
PS3RT_INLINE void ps3rt_st16(uint8_t* p, uint16_t v) { v = PS3RT_BSWAP16(v); std::memcpy(p, &v, 2); }
PS3RT_INLINE void ps3rt_st32(uint8_t* p, uint32_t v) { v = PS3RT_BSWAP32(v); std::memcpy(p, &v, 4); }
PS3RT_INLINE void ps3rt_st64(uint8_t* p, uint64_t v) { v = PS3RT_BSWAP64(v); std::memcpy(p, &v, 8); }

// `x` is a 32-bit effective address expression (the generator always casts the sum to uint32_t).
#define PPC_LOAD_U8(x) (*(base + uint32_t(x)))
#define PPC_LOAD_U16(x) ps3rt_ld16(base + uint32_t(x))
#define PPC_LOAD_U32(x) ps3rt_ld32(base + uint32_t(x))
#define PPC_LOAD_U64(x) ps3rt_ld64(base + uint32_t(x))
#define PPC_STORE_U8(x, y) (*(base + uint32_t(x)) = uint8_t(y))
#define PPC_STORE_U16(x, y) ps3rt_st16(base + uint32_t(x), uint16_t(y))
#define PPC_STORE_U32(x, y) ps3rt_st32(base + uint32_t(x), uint32_t(y))
#define PPC_STORE_U64(x, y) ps3rt_st64(base + uint32_t(x), uint64_t(y))

// ---- calls -----------------------------------------------------------------------------------------------------------

#define PPC_CALL_FUNC(x) x(ctx, base)

struct PS3FuncMapping
{
    uint32_t guest;    // entry address
    PPCFunc* host;
};

enum PS3ModuleKind : uint32_t
{
    PS3_MODULE_EXEC = 0, // ET_EXEC executable (EBOOT.elf)
    PS3_MODULE_PRX = 1   // relocatable PRX
};

// Everything the run-time needs to know about one translated module that is not read from the player's files at run time.
struct PS3ModuleDesc
{
    const char* name;            // module name, e.g. "SYMPHONIA"
    const char* file;            // path relative to PS3_GAME, e.g. "USRDIR/MODULE/SYMPHONIA.prx"
    uint32_t kind;               // PS3ModuleKind
    uint32_t base;               // load address: the link address of an ET_EXEC, the chosen base of a PRX
    uint32_t size;               // address range occupied (up to the end of the last segment's memsz), page rounded
    uint32_t entry;              // guest address of the entry function (OPD entry of the module start / ELF entry), 0 if none
    uint32_t toc;                // r2 value the module's functions assume
    uint64_t file_size;          // size of the translated file, checked by the run-time before it maps the file
    uint64_t file_hash;          // FNV-1a 64 of the translated file, same check
    const PS3FuncMapping* funcs; // sorted by guest address
    size_t func_count;
    uint32_t entry_opd;          // guest address of the descriptor of the entry (ELF e_entry / module_start export), 0 if none
};

extern "C"
{
    extern const PS3ModuleDesc* const ps3gen_modules[];
    extern const size_t ps3gen_module_count;
}

// Provided by the run-time -------------------------------------------------------------------------------------------

// Call the function whose entry address is `ea`. Fatal when there is none.
extern void ps3rt_call_indirect(PPCContext& ctx, uint8_t* base, uint32_t ea);
// lv2 system call, number in r11 (section 3).
extern void ps3rt_syscall(PPCContext& ctx, uint8_t* base);
// Run-time service by id (section 2).
extern void ps3rt_hle(PPCContext& ctx, uint8_t* base, uint32_t id);
// Trap instructions (tw/td/twi/tdi whose condition holds): `address` is the guest address of the instruction.
extern void ps3rt_trap(PPCContext& ctx, uint8_t* base, uint32_t address);
// Fatal, never returns: instruction or construct not translated.
[[noreturn]] extern void ps3rt_unimplemented(PPCContext& ctx, uint32_t address, const char* what);
// Called by PS3RT_POLL() when ctx.poll reaches zero; must refill ctx.poll.
extern void ps3rt_poll_slow(PPCContext& ctx, uint8_t* base);
// Full memory fence (sync, lwsync, eieio).
extern void ps3rt_fence();
// Time base (mftb/mftbu), 79.8 MHz on the real console; the run-time chooses the source.
extern uint64_t ps3rt_timebase();

// Register an HLE function for a library function NID. The run-time creates the descriptor and the entry address when
// some module imports (library, nid); `fn` receives the guest context as for any translated function.
extern void ps3rt_register_hle(const char* library, uint32_t nid, PPCFunc* fn);

#define PS3RT_POLL() do { if (PS3RT_UNLIKELY(--ctx.poll <= 0)) ps3rt_poll_slow(ctx, base); } while (0)

#include "ppu_ops.hpp"
#include "ppu_vec.hpp"
