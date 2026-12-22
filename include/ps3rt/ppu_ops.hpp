// Semantics of PPU instruction families used by generated code (included by abi.hpp). Everything here is host-portable
// (GCC, Clang, MSVC) and tested against hand-computed vectors in tests/test_ppu_ops.cpp.
#pragma once

#include <cfenv>
#include <cmath>
#include <limits>

#if defined(_MSC_VER)
#include <intrin.h>
#endif

// ---- integer ---------------------------------------------------------------------------------------------------------

PS3RT_INLINE uint64_t ppc_rotl64(uint64_t x, unsigned n) { n &= 63; return n ? (x << n) | (x >> (64 - n)) : x; }
PS3RT_INLINE uint32_t ppc_rotl32(uint32_t x, unsigned n) { n &= 31; return n ? (x << n) | (x >> (32 - n)) : x; }
// ROTL32 of the low word as the 64-bit instructions define it: the word is replicated in both halves, then rotated.
PS3RT_INLINE uint64_t ppc_rotl32x2(uint64_t x, unsigned n)
{
    uint64_t w = uint32_t(x);
    return ppc_rotl64((w << 32) | w, n);
}
// MASK(mb, me) of the ISA: bit 0 is the most significant bit; wraps when mb > me.
constexpr uint64_t ppc_mask(unsigned mb, unsigned me)
{
    return mb <= me ? ((~0ull >> mb) & (~0ull << (63 - me))) : ((~0ull >> mb) | (~0ull << (63 - me)));
}

PS3RT_INLINE uint32_t ppc_cntlzd(uint64_t x)
{
#if defined(_MSC_VER)
    unsigned long i;
    return _BitScanReverse64(&i, x) ? uint32_t(63 - i) : 64u;
#else
    return x ? uint32_t(__builtin_clzll(x)) : 64u;
#endif
}
PS3RT_INLINE uint32_t ppc_cntlzw(uint32_t x) { return ppc_cntlzd(x) - 32; }

PS3RT_INLINE uint64_t ppc_mulhdu(uint64_t a, uint64_t b)
{
    uint64_t a0 = uint32_t(a), a1 = a >> 32, b0 = uint32_t(b), b1 = b >> 32;
    uint64_t p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
    uint64_t mid = (p00 >> 32) + uint32_t(p01) + uint32_t(p10);
    return p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
}
PS3RT_INLINE int64_t ppc_mulhd(int64_t a, int64_t b)
{
    uint64_t r = ppc_mulhdu(uint64_t(a), uint64_t(b));
    if (a < 0) r -= uint64_t(b);
    if (b < 0) r -= uint64_t(a);
    return int64_t(r);
}
PS3RT_INLINE int64_t ppc_mulhw(int32_t a, int32_t b) { return int64_t(int32_t((int64_t(a) * int64_t(b)) >> 32)); }
PS3RT_INLINE uint64_t ppc_mulhwu(uint32_t a, uint32_t b) { return uint32_t((uint64_t(a) * uint64_t(b)) >> 32); }

// Division by zero and signed overflow leave the result undefined in the ISA; the hardware gives 0 for the cases below and
// so do these helpers. `ov` receives the overflow condition.
PS3RT_INLINE int64_t ppc_divw(int32_t a, int32_t b, bool& ov)
{
    ov = b == 0 || (a == std::numeric_limits<int32_t>::min() && b == -1);
    return ov ? 0 : int64_t(a / b);
}
PS3RT_INLINE uint64_t ppc_divwu(uint32_t a, uint32_t b, bool& ov)
{
    ov = b == 0;
    return ov ? 0 : uint64_t(a / b);
}
PS3RT_INLINE int64_t ppc_divd(int64_t a, int64_t b, bool& ov)
{
    ov = b == 0 || (a == std::numeric_limits<int64_t>::min() && b == -1);
    return ov ? 0 : a / b;
}
PS3RT_INLINE uint64_t ppc_divdu(uint64_t a, uint64_t b, bool& ov)
{
    ov = b == 0;
    return ov ? 0 : a / b;
}

// Record the OV and SO bits (OE forms).
PS3RT_INLINE void ppc_set_ov(PPCXERRegister& xer, bool ov) { xer.ov = ov; xer.so |= ov; }
PS3RT_INLINE bool ppc_add_ov64(uint64_t a, uint64_t b, uint64_t r) { return int64_t((a ^ r) & (b ^ r)) < 0; }
PS3RT_INLINE bool ppc_sub_ov64(uint64_t a, uint64_t b, uint64_t r) { return int64_t((a ^ b) & (a ^ r)) < 0; } // r = a - b
PS3RT_INLINE bool ppc_add_ov32(uint32_t a, uint32_t b, uint32_t r) { return int32_t((a ^ r) & (b ^ r)) < 0; }

// a + b + carry-in with 64-bit carry-out (XER[CA] of the 64-bit mode).
PS3RT_INLINE uint64_t ppc_adc64(uint64_t a, uint64_t b, uint8_t cin, uint8_t& cout)
{
    uint64_t s = a + b;
    uint8_t c = s < a;
    uint64_t t = s + cin;
    c |= t < s;
    cout = c;
    return t;
}

// srw/slw/sraw/srawi (32-bit, results as the 64-bit instructions: zero- or sign-extended)
PS3RT_INLINE uint64_t ppc_slw(uint64_t s, uint64_t n) { n &= 0x3F; return n > 31 ? 0 : uint64_t(uint32_t(s) << n); }
PS3RT_INLINE uint64_t ppc_srw(uint64_t s, uint64_t n) { n &= 0x3F; return n > 31 ? 0 : uint64_t(uint32_t(s) >> n); }
PS3RT_INLINE int64_t ppc_sraw(uint64_t s, uint64_t n, uint8_t& ca)
{
    int32_t x = int32_t(uint32_t(s));
    n &= 0x3F;
    if (n > 31)
    {
        ca = x < 0;
        return x < 0 ? -1 : 0;
    }
    ca = x < 0 && n && (uint32_t(x) & ((1u << n) - 1)) != 0;
    return int64_t(x >> n);
}
PS3RT_INLINE uint64_t ppc_sld(uint64_t s, uint64_t n) { n &= 0x7F; return n > 63 ? 0 : s << n; }
PS3RT_INLINE uint64_t ppc_srd(uint64_t s, uint64_t n) { n &= 0x7F; return n > 63 ? 0 : s >> n; }
PS3RT_INLINE int64_t ppc_srad(uint64_t s, uint64_t n, uint8_t& ca)
{
    int64_t x = int64_t(s);
    n &= 0x7F;
    if (n > 63)
    {
        ca = x < 0;
        return x < 0 ? -1 : 0;
    }
    ca = x < 0 && n && (s & ((1ull << n) - 1)) != 0;
    return x >> n;
}

PS3RT_INLINE uint64_t ppc_bswap64(uint64_t x) { return PS3RT_BSWAP64(x); }
PS3RT_INLINE uint32_t ppc_bswap32(uint32_t x) { return PS3RT_BSWAP32(x); }
PS3RT_INLINE uint16_t ppc_bswap16(uint16_t x) { return PS3RT_BSWAP16(x); }

PS3RT_INLINE uint64_t ppc_popcntb(uint64_t x)
{
    uint64_t r = 0;
    for (int i = 0; i < 8; i++)
    {
        uint64_t b = (x >> (8 * i)) & 0xFF;
        unsigned c = 0;
        while (b) { c += unsigned(b & 1); b >>= 1; }
        r |= uint64_t(c) << (8 * i);
    }
    return r;
}

// mfcr / mtcrf
PS3RT_INLINE uint32_t ppc_mfcr(const PPCContext& ctx)
{
    uint32_t v = 0;
    for (int i = 0; i < 8; i++) v |= ctx.cr[i].pack() << (28 - 4 * i);
    return v;
}
PS3RT_INLINE void ppc_mtcrf(PPCContext& ctx, uint32_t fxm, uint32_t value)
{
    for (int i = 0; i < 8; i++)
        if (fxm & (0x80u >> i)) ctx.cr[i].unpack((value >> (28 - 4 * i)) & 0xF);
}
PS3RT_INLINE uint32_t ppc_mfxer(const PPCContext& ctx)
{
    return (uint32_t(ctx.xer.so) << 31) | (uint32_t(ctx.xer.ov) << 30) | (uint32_t(ctx.xer.ca) << 29) | (ctx.xer.bytecount & 0x7F);
}
PS3RT_INLINE void ppc_mtxer(PPCContext& ctx, uint32_t v)
{
    ctx.xer.so = (v >> 31) & 1;
    ctx.xer.ov = (v >> 30) & 1;
    ctx.xer.ca = (v >> 29) & 1;
    ctx.xer.bytecount = v & 0x7F;
}

// Bit `bi` of the CR (0 = CR0.LT) as a boolean, and its setter (crand ... mcrf use them).
PS3RT_INLINE bool ppc_crbit(const PPCContext& ctx, unsigned bi)
{
    const PPCCRRegister& f = ctx.cr[bi >> 2];
    switch (bi & 3) { case 0: return f.lt; case 1: return f.gt; case 2: return f.eq; default: return f.so; }
}
PS3RT_INLINE void ppc_set_crbit(PPCContext& ctx, unsigned bi, bool v)
{
    PPCCRRegister& f = ctx.cr[bi >> 2];
    switch (bi & 3) { case 0: f.lt = v; break; case 1: f.gt = v; break; case 2: f.eq = v; break; default: f.so = v; break; }
}

// ---- reservations (lwarx/stwcx./ldarx/stdcx.) ------------------------------------------------------------------------

PS3RT_INLINE bool ppc_cas32(uint8_t* p, uint32_t expected_host, uint32_t desired_host)
{
    uint32_t e = PS3RT_BSWAP32(expected_host), d = PS3RT_BSWAP32(desired_host);
#if defined(_MSC_VER)
    return _InterlockedCompareExchange(reinterpret_cast<volatile long*>(p), long(d), long(e)) == long(e);
#else
    return __atomic_compare_exchange_n(reinterpret_cast<uint32_t*>(p), &e, d, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
#endif
}
PS3RT_INLINE bool ppc_cas64(uint8_t* p, uint64_t expected_host, uint64_t desired_host)
{
    uint64_t e = PS3RT_BSWAP64(expected_host), d = PS3RT_BSWAP64(desired_host);
#if defined(_MSC_VER)
    return _InterlockedCompareExchange64(reinterpret_cast<volatile long long*>(p), static_cast<long long>(d), static_cast<long long>(e)) == static_cast<long long>(e);
#else
    return __atomic_compare_exchange_n(reinterpret_cast<uint64_t*>(p), &e, d, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
#endif
}

PS3RT_INLINE uint32_t ppc_lwarx(PPCContext& ctx, uint8_t* base, uint32_t ea)
{
    uint32_t v = ps3rt_ld32(base + ea);
    ctx.reserve_valid = 1; ctx.reserve_ea = ea; ctx.reserve_val = v; ctx.reserve_size = 4;
    return v;
}
PS3RT_INLINE uint64_t ppc_ldarx(PPCContext& ctx, uint8_t* base, uint32_t ea)
{
    uint64_t v = ps3rt_ld64(base + ea);
    ctx.reserve_valid = 1; ctx.reserve_ea = ea; ctx.reserve_val = v; ctx.reserve_size = 8;
    return v;
}
// Returns the value for CR0.EQ (store done). The reservation is consumed either way.
PS3RT_INLINE bool ppc_stwcx(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t value)
{
    bool ok = ctx.reserve_valid && ctx.reserve_ea == ea && ctx.reserve_size == 4 &&
              ppc_cas32(base + ea, uint32_t(ctx.reserve_val), value);
    ctx.reserve_valid = 0;
    return ok;
}
PS3RT_INLINE bool ppc_stdcx(PPCContext& ctx, uint8_t* base, uint32_t ea, uint64_t value)
{
    bool ok = ctx.reserve_valid && ctx.reserve_ea == ea && ctx.reserve_size == 8 &&
              ppc_cas64(base + ea, ctx.reserve_val, value);
    ctx.reserve_valid = 0;
    return ok;
}

// dcbz: the Cell PPU cache line is 128 bytes.
PS3RT_INLINE void ppc_dcbz(uint8_t* base, uint32_t ea) { std::memset(base + (ea & ~127u), 0, 128); }

// ---- floating point --------------------------------------------------------------------------------------------------

// FPSCR.RN (bits 30..31) -> host rounding mode.
PS3RT_INLINE void ppc_apply_rounding(uint32_t fpscr)
{
    static const int modes[4] = { FE_TONEAREST, FE_TOWARDZERO, FE_UPWARD, FE_DOWNWARD };
    std::fesetround(modes[fpscr & 3]);
}
PS3RT_INLINE void ppc_set_fpscr(PPCContext& ctx, uint32_t v) { ctx.fpscr.value = v; ppc_apply_rounding(v); }

PS3RT_INLINE double ppc_f32(double x) { return double(float(x)); }

// Conversion to integer with the rounding mode `rn` (0 nearest-even, 1 toward zero, 2 +inf, 3 -inf); out of range saturates
// and NaN gives the most negative value, as the hardware does.
PS3RT_INLINE int64_t ppc_fcti(double x, unsigned rn, int64_t lo, int64_t hi)
{
    if (x != x) return lo;
    double r;
    switch (rn & 3)
    {
    case 0: { double f = std::floor(x), d = x - f; r = d < 0.5 ? f : d > 0.5 ? f + 1 : (std::fmod(f, 2.0) == 0 ? f : f + 1); break; }
    case 1: r = std::trunc(x); break;
    case 2: r = std::ceil(x); break;
    default: r = std::floor(x); break;
    }
    if (r >= double(hi)) return hi;
    if (r <= double(lo)) return lo;
    return int64_t(r);
}
PS3RT_INLINE uint64_t ppc_fctiw(double x, unsigned rn)
{
    return uint64_t(uint32_t(int32_t(ppc_fcti(x, rn, std::numeric_limits<int32_t>::min(), std::numeric_limits<int32_t>::max()))));
}
PS3RT_INLINE uint64_t ppc_fctid(double x, unsigned rn)
{
    return uint64_t(ppc_fcti(x, rn, std::numeric_limits<int64_t>::min(), std::numeric_limits<int64_t>::max()));
}
PS3RT_INLINE double ppc_fsel(double a, double b, double c) { return a >= 0.0 ? c : b; }
PS3RT_INLINE double ppc_fres(double x) { return ppc_f32(1.0 / x); }
PS3RT_INLINE double ppc_frsqrte(double x) { return 1.0 / std::sqrt(x); }

PS3RT_INLINE double ppc_lfs(uint32_t bits) { float f; std::memcpy(&f, &bits, 4); return double(f); }
PS3RT_INLINE uint32_t ppc_stfs(double x) { float f = float(x); uint32_t b; std::memcpy(&b, &f, 4); return b; }
PS3RT_INLINE double ppc_fmadd(double a, double c, double b) { return std::fma(a, c, b); }
PS3RT_INLINE double ppc_fmadds(double a, double c, double b) { return double(std::fmaf(float(a), float(c), float(b))); }
PS3RT_INLINE bool ppc_mulld_ov(int64_t a, int64_t b)
{
    uint64_t lo = uint64_t(a) * uint64_t(b);
    return uint64_t(ppc_mulhd(a, b)) != (int64_t(lo) < 0 ? ~0ull : 0ull);
}
// tw/td trap conditions (TO field, IBM bit order: 16 lt, 8 gt, 4 eq, 2 ltu, 1 gtu)
PS3RT_INLINE bool ppc_trap_cond(unsigned to, int64_t a, int64_t b)
{
    return ((to & 16) && a < b) || ((to & 8) && a > b) || ((to & 4) && a == b) || ((to & 2) && uint64_t(a) < uint64_t(b)) ||
           ((to & 1) && uint64_t(a) > uint64_t(b));
}

// lswi/lswx/stswi/stswx: n bytes from/to consecutive registers starting at rt (wrapping r31 -> r0), high byte first; each register
// written by a load has its upper word cleared and the unused low bytes of the last register are zero.
PS3RT_INLINE void ppc_lsw(PPCContext& ctx, const uint8_t* base, uint32_t ea, unsigned n, unsigned rt)
{
    unsigned r = (rt - 1) & 31, i = 32;
    for (; n > 0; n--, ea++)
    {
        if (i == 32)
        {
            r = (r + 1) & 31;
            ctx.r[r].u64 = 0;
        }
        ctx.r[r].u64 |= uint64_t(base[ea]) << (56 - i);
        i += 8;
        if (i == 64)
            i = 32;
    }
}
PS3RT_INLINE void ppc_stsw(const PPCContext& ctx, uint8_t* base, uint32_t ea, unsigned n, unsigned rs)
{
    unsigned r = (rs - 1) & 31, i = 32;
    for (; n > 0; n--, ea++)
    {
        if (i == 32)
            r = (r + 1) & 31;
        base[ea] = uint8_t(ctx.r[r].u64 >> (56 - i));
        i += 8;
        if (i == 64)
            i = 32;
    }
}
