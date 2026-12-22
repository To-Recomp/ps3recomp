// AltiVec/VMX semantics (included by abi.hpp). Operands are PPCVRegister values (128-bit little-endian host image of the guest
// value, see abi.hpp section 6); `PPC_VB(k)` etc. map guest element index k (0 = most significant) to the host array index.
// Saturating operations take `vscr` and set VSCR[SAT] (bit 0). Estimates (vrefp, vrsqrtefp, vexptefp, vlogefp) are computed
// exactly in single precision instead of with the hardware's 12-bit tables.
#pragma once

#include <algorithm>

typedef PPCVRegister PPCV;

namespace ppc_vdetail
{
PS3RT_INLINE int64_t sat_s(int64_t v, int64_t lo, int64_t hi, uint32_t& vscr)
{
    if (v < lo) { vscr |= 1; return lo; }
    if (v > hi) { vscr |= 1; return hi; }
    return v;
}
PS3RT_INLINE uint64_t sat_u(int64_t v, uint64_t hi, uint32_t& vscr)
{
    if (v < 0) { vscr |= 1; return 0; }
    if (uint64_t(v) > hi) { vscr |= 1; return hi; }
    return uint64_t(v);
}
PS3RT_INLINE uint64_t sat_uu(uint64_t v, uint64_t hi, uint32_t& vscr)
{
    if (v > hi) { vscr |= 1; return hi; }
    return v;
}
// Non-Java mode (VSCR[NJ]) flushes denormal inputs and results to a signed zero; Java mode keeps them. Generated code runs with
// the host default (denormals kept): programs that set NJ rely on exact denormal flushing only in rare corner cases.
// Round to nearest, ties to even, independent of the host rounding mode
PS3RT_INLINE float rnd_ties_even(float x)
{
    if (!(std::fabs(x) < 8388608.0f)) return x; // already integral (or NaN/inf)
    float f = std::floor(x), d = x - f;
    float r = d < 0.5f ? f : d > 0.5f ? f + 1.0f : (std::fmod(f, 2.0f) == 0.0f ? f : f + 1.0f);
    return r == 0.0f ? std::copysign(0.0f, x) : r;
}
} // namespace ppc_vdetail

#define PPC_V_LANES(T, field, n, expr)                      \
    do {                                                    \
        for (int i_ = 0; i_ < (n); i_++) { T x_ = a.field[i_]; T y_ = b.field[i_]; (void)x_; (void)y_; r.field[i_] = (expr); } \
    } while (0)

#define PPC_V_BIN(name, T, field, n, expr) \
    PS3RT_INLINE PPCV ppc_##name(const PPCV& a, const PPCV& b) { PPCV r; PPC_V_LANES(T, field, n, expr); return r; }
#define PPC_V_BIN_SAT(name, T, field, n, expr) \
    PS3RT_INLINE PPCV ppc_##name(const PPCV& a, const PPCV& b, uint32_t& vscr) { PPCV r; PPC_V_LANES(T, field, n, expr); return r; }

using namespace ppc_vdetail;

// ---- integer add / subtract / min / max / average
PPC_V_BIN(vaddubm, uint8_t, u8, 16, uint8_t(x_ + y_))
PPC_V_BIN(vadduhm, uint16_t, u16, 8, uint16_t(x_ + y_))
PPC_V_BIN(vadduwm, uint32_t, u32, 4, uint32_t(x_ + y_))
PPC_V_BIN(vsububm, uint8_t, u8, 16, uint8_t(x_ - y_))
PPC_V_BIN(vsubuhm, uint16_t, u16, 8, uint16_t(x_ - y_))
PPC_V_BIN(vsubuwm, uint32_t, u32, 4, uint32_t(x_ - y_))
PPC_V_BIN_SAT(vaddubs, uint8_t, u8, 16, uint8_t(sat_uu(uint64_t(x_) + y_, 0xFF, vscr)))
PPC_V_BIN_SAT(vadduhs, uint16_t, u16, 8, uint16_t(sat_uu(uint64_t(x_) + y_, 0xFFFF, vscr)))
PPC_V_BIN_SAT(vadduws, uint32_t, u32, 4, uint32_t(sat_uu(uint64_t(x_) + y_, 0xFFFFFFFFu, vscr)))
PPC_V_BIN_SAT(vaddsbs, int8_t, s8, 16, int8_t(sat_s(int64_t(x_) + y_, -128, 127, vscr)))
PPC_V_BIN_SAT(vaddshs, int16_t, s16, 8, int16_t(sat_s(int64_t(x_) + y_, -32768, 32767, vscr)))
PPC_V_BIN_SAT(vaddsws, int32_t, s32, 4, int32_t(sat_s(int64_t(x_) + y_, INT32_MIN, INT32_MAX, vscr)))
PPC_V_BIN_SAT(vsububs, uint8_t, u8, 16, uint8_t(sat_u(int64_t(x_) - y_, 0xFF, vscr)))
PPC_V_BIN_SAT(vsubuhs, uint16_t, u16, 8, uint16_t(sat_u(int64_t(x_) - y_, 0xFFFF, vscr)))
PPC_V_BIN_SAT(vsubuws, uint32_t, u32, 4, uint32_t(sat_u(int64_t(x_) - y_, 0xFFFFFFFFu, vscr)))
PPC_V_BIN_SAT(vsubsbs, int8_t, s8, 16, int8_t(sat_s(int64_t(x_) - y_, -128, 127, vscr)))
PPC_V_BIN_SAT(vsubshs, int16_t, s16, 8, int16_t(sat_s(int64_t(x_) - y_, -32768, 32767, vscr)))
PPC_V_BIN_SAT(vsubsws, int32_t, s32, 4, int32_t(sat_s(int64_t(x_) - y_, INT32_MIN, INT32_MAX, vscr)))
PPC_V_BIN(vaddcuw, uint32_t, u32, 4, uint32_t((uint64_t(x_) + y_) >> 32))
PPC_V_BIN(vsubcuw, uint32_t, u32, 4, uint32_t(x_ >= y_))
PPC_V_BIN(vmaxub, uint8_t, u8, 16, std::max(x_, y_))
PPC_V_BIN(vmaxuh, uint16_t, u16, 8, std::max(x_, y_))
PPC_V_BIN(vmaxuw, uint32_t, u32, 4, std::max(x_, y_))
PPC_V_BIN(vmaxsb, int8_t, s8, 16, std::max(x_, y_))
PPC_V_BIN(vmaxsh, int16_t, s16, 8, std::max(x_, y_))
PPC_V_BIN(vmaxsw, int32_t, s32, 4, std::max(x_, y_))
PPC_V_BIN(vminub, uint8_t, u8, 16, std::min(x_, y_))
PPC_V_BIN(vminuh, uint16_t, u16, 8, std::min(x_, y_))
PPC_V_BIN(vminuw, uint32_t, u32, 4, std::min(x_, y_))
PPC_V_BIN(vminsb, int8_t, s8, 16, std::min(x_, y_))
PPC_V_BIN(vminsh, int16_t, s16, 8, std::min(x_, y_))
PPC_V_BIN(vminsw, int32_t, s32, 4, std::min(x_, y_))
PPC_V_BIN(vavgub, uint8_t, u8, 16, uint8_t((uint32_t(x_) + y_ + 1) >> 1))
PPC_V_BIN(vavguh, uint16_t, u16, 8, uint16_t((uint32_t(x_) + y_ + 1) >> 1))
PPC_V_BIN(vavguw, uint32_t, u32, 4, uint32_t((uint64_t(x_) + y_ + 1) >> 1))
PPC_V_BIN(vavgsb, int8_t, s8, 16, int8_t((int32_t(x_) + y_ + 1) >> 1))
PPC_V_BIN(vavgsh, int16_t, s16, 8, int16_t((int32_t(x_) + y_ + 1) >> 1))
PPC_V_BIN(vavgsw, int32_t, s32, 4, int32_t((int64_t(x_) + y_ + 1) >> 1))

// ---- logical
PS3RT_INLINE PPCV ppc_vand(const PPCV& a, const PPCV& b) { PPCV r; r.u64[0] = a.u64[0] & b.u64[0]; r.u64[1] = a.u64[1] & b.u64[1]; return r; }
PS3RT_INLINE PPCV ppc_vandc(const PPCV& a, const PPCV& b) { PPCV r; r.u64[0] = a.u64[0] & ~b.u64[0]; r.u64[1] = a.u64[1] & ~b.u64[1]; return r; }
PS3RT_INLINE PPCV ppc_vor(const PPCV& a, const PPCV& b) { PPCV r; r.u64[0] = a.u64[0] | b.u64[0]; r.u64[1] = a.u64[1] | b.u64[1]; return r; }
PS3RT_INLINE PPCV ppc_vxor(const PPCV& a, const PPCV& b) { PPCV r; r.u64[0] = a.u64[0] ^ b.u64[0]; r.u64[1] = a.u64[1] ^ b.u64[1]; return r; }
PS3RT_INLINE PPCV ppc_vnor(const PPCV& a, const PPCV& b) { PPCV r; r.u64[0] = ~(a.u64[0] | b.u64[0]); r.u64[1] = ~(a.u64[1] | b.u64[1]); return r; }
// vsel vD,vA,vB,vC : bits of vB where vC is 1, else of vA
PS3RT_INLINE PPCV ppc_vsel(const PPCV& a, const PPCV& b, const PPCV& c)
{
    PPCV r;
    r.u64[0] = (a.u64[0] & ~c.u64[0]) | (b.u64[0] & c.u64[0]);
    r.u64[1] = (a.u64[1] & ~c.u64[1]) | (b.u64[1] & c.u64[1]);
    return r;
}

// ---- shifts and rotates
PS3RT_INLINE uint8_t ppc_rotl8(uint8_t x, unsigned n) { n &= 7; return n ? uint8_t((x << n) | (x >> (8 - n))) : x; }
PS3RT_INLINE uint16_t ppc_rotl16(uint16_t x, unsigned n) { n &= 15; return n ? uint16_t((x << n) | (x >> (16 - n))) : x; }
PPC_V_BIN(vrlb, uint8_t, u8, 16, ppc_rotl8(x_, y_))
PPC_V_BIN(vrlh, uint16_t, u16, 8, ppc_rotl16(x_, y_))
PPC_V_BIN(vrlw, uint32_t, u32, 4, ppc_rotl32(x_, y_))
PPC_V_BIN(vslb, uint8_t, u8, 16, uint8_t(x_ << (y_ & 7)))
PPC_V_BIN(vslh, uint16_t, u16, 8, uint16_t(x_ << (y_ & 15)))
PPC_V_BIN(vslw, uint32_t, u32, 4, uint32_t(x_ << (y_ & 31)))
PPC_V_BIN(vsrb, uint8_t, u8, 16, uint8_t(x_ >> (y_ & 7)))
PPC_V_BIN(vsrh, uint16_t, u16, 8, uint16_t(x_ >> (y_ & 15)))
PPC_V_BIN(vsrw, uint32_t, u32, 4, uint32_t(x_ >> (y_ & 31)))
PPC_V_BIN(vsrab, int8_t, s8, 16, int8_t(x_ >> (y_ & 7)))
PPC_V_BIN(vsrah, int16_t, s16, 8, int16_t(x_ >> (y_ & 15)))
PPC_V_BIN(vsraw, int32_t, s32, 4, int32_t(x_ >> (y_ & 31)))

// Whole-vector shifts by 0..7 bits (vsl, vsr) use the low 3 bits of the last guest byte of vB; vslo/vsro shift by octets.
PS3RT_INLINE PPCV ppc_vsl(const PPCV& a, const PPCV& b)
{
    unsigned sh = b.u8[0] & 7;
    PPCV out;
    out.u64[0] = a.u64[0] << sh;
    out.u64[1] = sh ? (a.u64[1] << sh) | (a.u64[0] >> (64 - sh)) : a.u64[1];
    return out;
}
PS3RT_INLINE PPCV ppc_vsr(const PPCV& a, const PPCV& b)
{
    unsigned sh = b.u8[0] & 7;
    PPCV out;
    out.u64[0] = sh ? (a.u64[0] >> sh) | (a.u64[1] << (64 - sh)) : a.u64[0];
    out.u64[1] = sh ? (a.u64[1] >> sh) : a.u64[1];
    return out;
}
PS3RT_INLINE PPCV ppc_vslo(const PPCV& a, const PPCV& b)
{
    unsigned n = (b.u8[0] >> 3) & 15; // octets
    PPCV r;
    for (int k = 0; k < 16; k++) // guest byte k comes from guest byte k + n
        r.u8[PPC_VB(k)] = (k + n < 16) ? a.u8[PPC_VB(k + n)] : 0;
    return r;
}
PS3RT_INLINE PPCV ppc_vsro(const PPCV& a, const PPCV& b)
{
    unsigned n = (b.u8[0] >> 3) & 15;
    PPCV r;
    for (int k = 0; k < 16; k++)
        r.u8[PPC_VB(k)] = (int(k) - int(n) >= 0) ? a.u8[PPC_VB(k - int(n))] : 0;
    return r;
}
PS3RT_INLINE PPCV ppc_vsldoi(const PPCV& a, const PPCV& b, unsigned sh)
{
    PPCV r;
    for (int k = 0; k < 16; k++)
    {
        unsigned s = k + sh;
        r.u8[PPC_VB(k)] = s < 16 ? a.u8[PPC_VB(s)] : b.u8[PPC_VB(s - 16)];
    }
    return r;
}
PS3RT_INLINE PPCV ppc_vperm(const PPCV& a, const PPCV& b, const PPCV& c)
{
    PPCV r;
    for (int k = 0; k < 16; k++)
    {
        unsigned idx = c.u8[PPC_VB(k)] & 31;
        r.u8[PPC_VB(k)] = idx < 16 ? a.u8[PPC_VB(idx)] : b.u8[PPC_VB(idx - 16)];
    }
    return r;
}

// ---- merge / pack / unpack / splat
PS3RT_INLINE PPCV ppc_vmrghb(const PPCV& a, const PPCV& b)
{
    PPCV r;
    for (int k = 0; k < 8; k++) { r.u8[PPC_VB(2 * k)] = a.u8[PPC_VB(k)]; r.u8[PPC_VB(2 * k + 1)] = b.u8[PPC_VB(k)]; }
    return r;
}
PS3RT_INLINE PPCV ppc_vmrglb(const PPCV& a, const PPCV& b)
{
    PPCV r;
    for (int k = 0; k < 8; k++) { r.u8[PPC_VB(2 * k)] = a.u8[PPC_VB(8 + k)]; r.u8[PPC_VB(2 * k + 1)] = b.u8[PPC_VB(8 + k)]; }
    return r;
}
PS3RT_INLINE PPCV ppc_vmrghh(const PPCV& a, const PPCV& b)
{
    PPCV r;
    for (int k = 0; k < 4; k++) { r.u16[PPC_VH(2 * k)] = a.u16[PPC_VH(k)]; r.u16[PPC_VH(2 * k + 1)] = b.u16[PPC_VH(k)]; }
    return r;
}
PS3RT_INLINE PPCV ppc_vmrglh(const PPCV& a, const PPCV& b)
{
    PPCV r;
    for (int k = 0; k < 4; k++) { r.u16[PPC_VH(2 * k)] = a.u16[PPC_VH(4 + k)]; r.u16[PPC_VH(2 * k + 1)] = b.u16[PPC_VH(4 + k)]; }
    return r;
}
PS3RT_INLINE PPCV ppc_vmrghw(const PPCV& a, const PPCV& b)
{
    PPCV r;
    for (int k = 0; k < 2; k++) { r.u32[PPC_VW(2 * k)] = a.u32[PPC_VW(k)]; r.u32[PPC_VW(2 * k + 1)] = b.u32[PPC_VW(k)]; }
    return r;
}
PS3RT_INLINE PPCV ppc_vmrglw(const PPCV& a, const PPCV& b)
{
    PPCV r;
    for (int k = 0; k < 2; k++) { r.u32[PPC_VW(2 * k)] = a.u32[PPC_VW(2 + k)]; r.u32[PPC_VW(2 * k + 1)] = b.u32[PPC_VW(2 + k)]; }
    return r;
}

// pack: result elements 0..n-1 come from a, n..2n-1 from b
#define PPC_V_PACK(name, SRC, sfield, DST, dfield, n, expr)                                              \
    PS3RT_INLINE PPCV ppc_##name(const PPCV& a, const PPCV& b, uint32_t& vscr)                            \
    {                                                                                                     \
        PPCV r; (void)vscr;                                                                               \
        for (int k = 0; k < (n); k++)                                                                     \
        {                                                                                                 \
            SRC x_ = a.sfield[PPC_V##SRC##_IDX(k)];                                                       \
            r.dfield[PPC_V##DST##_IDX(k)] = (expr);                                                       \
        }                                                                                                 \
        for (int k = 0; k < (n); k++)                                                                     \
        {                                                                                                 \
            SRC x_ = b.sfield[PPC_V##SRC##_IDX(k)];                                                       \
            r.dfield[PPC_V##DST##_IDX((n) + k)] = (expr);                                                 \
        }                                                                                                 \
        return r;                                                                                         \
    }
// index helpers named after the element type so the macro above can pick them
#define PPC_Vuint16_t_IDX(k) PPC_VH(k)
#define PPC_Vint16_t_IDX(k) PPC_VH(k)
#define PPC_Vuint32_t_IDX(k) PPC_VW(k)
#define PPC_Vint32_t_IDX(k) PPC_VW(k)
#define PPC_Vuint8_t_IDX(k) PPC_VB(k)
#define PPC_Vint8_t_IDX(k) PPC_VB(k)
PPC_V_PACK(vpkuhum, uint16_t, u16, uint8_t, u8, 8, uint8_t(x_))
PPC_V_PACK(vpkuwum, uint32_t, u32, uint16_t, u16, 4, uint16_t(x_))
PPC_V_PACK(vpkuhus, uint16_t, u16, uint8_t, u8, 8, uint8_t(sat_uu(x_, 0xFF, vscr)))
PPC_V_PACK(vpkuwus, uint32_t, u32, uint16_t, u16, 4, uint16_t(sat_uu(x_, 0xFFFF, vscr)))
PPC_V_PACK(vpkshus, int16_t, s16, uint8_t, u8, 8, uint8_t(sat_u(x_, 0xFF, vscr)))
PPC_V_PACK(vpkswus, int32_t, s32, uint16_t, u16, 4, uint16_t(sat_u(x_, 0xFFFF, vscr)))
PPC_V_PACK(vpkshss, int16_t, s16, int8_t, s8, 8, int8_t(sat_s(x_, -128, 127, vscr)))
PPC_V_PACK(vpkswss, int32_t, s32, int16_t, s16, 4, int16_t(sat_s(x_, -32768, 32767, vscr)))
PS3RT_INLINE PPCV ppc_vpkuhum(const PPCV& a, const PPCV& b) { uint32_t unused = 0; return ppc_vpkuhum(a, b, unused); }
PS3RT_INLINE PPCV ppc_vpkuwum(const PPCV& a, const PPCV& b) { uint32_t unused = 0; return ppc_vpkuwum(a, b, unused); }
PS3RT_INLINE PPCV ppc_vpkpx(const PPCV& a, const PPCV& b)
{
    PPCV r;
    for (int k = 0; k < 8; k++)
    {
        uint32_t w = (k < 4 ? a : b).u32[PPC_VW(k & 3)];
        // 8:8:8:8 -> 1:5:5:5: the low bit of the first byte, then the top 5 bits of each of the other three
        r.u16[PPC_VH(k)] = uint16_t(((w >> 9) & 0x8000) | ((w >> 9) & 0x7C00) | ((w >> 6) & 0x03E0) | ((w >> 3) & 0x001F));
    }
    return r;
}
PS3RT_INLINE PPCV ppc_vupkhsb(const PPCV& b) { PPCV r; for (int k = 0; k < 8; k++) r.s16[PPC_VH(k)] = b.s8[PPC_VB(k)]; return r; }
PS3RT_INLINE PPCV ppc_vupklsb(const PPCV& b) { PPCV r; for (int k = 0; k < 8; k++) r.s16[PPC_VH(k)] = b.s8[PPC_VB(8 + k)]; return r; }
PS3RT_INLINE PPCV ppc_vupkhsh(const PPCV& b) { PPCV r; for (int k = 0; k < 4; k++) r.s32[PPC_VW(k)] = b.s16[PPC_VH(k)]; return r; }
PS3RT_INLINE PPCV ppc_vupklsh(const PPCV& b) { PPCV r; for (int k = 0; k < 4; k++) r.s32[PPC_VW(k)] = b.s16[PPC_VH(4 + k)]; return r; }
PS3RT_INLINE uint32_t ppc_unpack_px(uint16_t h)
{
    return (h & 0x8000 ? 0xFF000000u : 0u) | (uint32_t((h >> 10) & 0x1F) << 16) | (uint32_t((h >> 5) & 0x1F) << 8) | uint32_t(h & 0x1F);
}
PS3RT_INLINE PPCV ppc_vupkhpx(const PPCV& b) { PPCV r; for (int k = 0; k < 4; k++) r.u32[PPC_VW(k)] = ppc_unpack_px(b.u16[PPC_VH(k)]); return r; }
PS3RT_INLINE PPCV ppc_vupklpx(const PPCV& b) { PPCV r; for (int k = 0; k < 4; k++) r.u32[PPC_VW(k)] = ppc_unpack_px(b.u16[PPC_VH(4 + k)]); return r; }
PS3RT_INLINE PPCV ppc_vspltb(const PPCV& b, unsigned imm) { PPCV r; uint8_t x = b.u8[PPC_VB(imm & 15)]; for (int i = 0; i < 16; i++) r.u8[i] = x; return r; }
PS3RT_INLINE PPCV ppc_vsplth(const PPCV& b, unsigned imm) { PPCV r; uint16_t x = b.u16[PPC_VH(imm & 7)]; for (int i = 0; i < 8; i++) r.u16[i] = x; return r; }
PS3RT_INLINE PPCV ppc_vspltw(const PPCV& b, unsigned imm) { PPCV r; uint32_t x = b.u32[PPC_VW(imm & 3)]; for (int i = 0; i < 4; i++) r.u32[i] = x; return r; }
PS3RT_INLINE PPCV ppc_vspltisb(int imm) { PPCV r; for (int i = 0; i < 16; i++) r.s8[i] = int8_t(imm); return r; }
PS3RT_INLINE PPCV ppc_vspltish(int imm) { PPCV r; for (int i = 0; i < 8; i++) r.s16[i] = int16_t(imm); return r; }
PS3RT_INLINE PPCV ppc_vspltisw(int imm) { PPCV r; for (int i = 0; i < 4; i++) r.s32[i] = imm; return r; }

// ---- multiply
PS3RT_INLINE PPCV ppc_vmuloub(const PPCV& a, const PPCV& b) { PPCV r; for (int k = 0; k < 8; k++) r.u16[PPC_VH(k)] = uint16_t(a.u8[PPC_VB(2 * k + 1)] * b.u8[PPC_VB(2 * k + 1)]); return r; }
PS3RT_INLINE PPCV ppc_vmuleub(const PPCV& a, const PPCV& b) { PPCV r; for (int k = 0; k < 8; k++) r.u16[PPC_VH(k)] = uint16_t(a.u8[PPC_VB(2 * k)] * b.u8[PPC_VB(2 * k)]); return r; }
PS3RT_INLINE PPCV ppc_vmulosb(const PPCV& a, const PPCV& b) { PPCV r; for (int k = 0; k < 8; k++) r.s16[PPC_VH(k)] = int16_t(a.s8[PPC_VB(2 * k + 1)] * b.s8[PPC_VB(2 * k + 1)]); return r; }
PS3RT_INLINE PPCV ppc_vmulesb(const PPCV& a, const PPCV& b) { PPCV r; for (int k = 0; k < 8; k++) r.s16[PPC_VH(k)] = int16_t(a.s8[PPC_VB(2 * k)] * b.s8[PPC_VB(2 * k)]); return r; }
PS3RT_INLINE PPCV ppc_vmulouh(const PPCV& a, const PPCV& b) { PPCV r; for (int k = 0; k < 4; k++) r.u32[PPC_VW(k)] = uint32_t(a.u16[PPC_VH(2 * k + 1)]) * b.u16[PPC_VH(2 * k + 1)]; return r; }
PS3RT_INLINE PPCV ppc_vmuleuh(const PPCV& a, const PPCV& b) { PPCV r; for (int k = 0; k < 4; k++) r.u32[PPC_VW(k)] = uint32_t(a.u16[PPC_VH(2 * k)]) * b.u16[PPC_VH(2 * k)]; return r; }
PS3RT_INLINE PPCV ppc_vmulosh(const PPCV& a, const PPCV& b) { PPCV r; for (int k = 0; k < 4; k++) r.s32[PPC_VW(k)] = int32_t(a.s16[PPC_VH(2 * k + 1)]) * b.s16[PPC_VH(2 * k + 1)]; return r; }
PS3RT_INLINE PPCV ppc_vmulesh(const PPCV& a, const PPCV& b) { PPCV r; for (int k = 0; k < 4; k++) r.s32[PPC_VW(k)] = int32_t(a.s16[PPC_VH(2 * k)]) * b.s16[PPC_VH(2 * k)]; return r; }

PS3RT_INLINE PPCV ppc_vmhaddshs(const PPCV& a, const PPCV& b, const PPCV& c, uint32_t& vscr)
{
    PPCV r;
    for (int i = 0; i < 8; i++)
        r.s16[i] = int16_t(sat_s(((int32_t(a.s16[i]) * b.s16[i]) >> 15) + int32_t(c.s16[i]), -32768, 32767, vscr));
    return r;
}
PS3RT_INLINE PPCV ppc_vmhraddshs(const PPCV& a, const PPCV& b, const PPCV& c, uint32_t& vscr)
{
    PPCV r;
    for (int i = 0; i < 8; i++)
        r.s16[i] = int16_t(sat_s(((int32_t(a.s16[i]) * b.s16[i] + 0x4000) >> 15) + int32_t(c.s16[i]), -32768, 32767, vscr));
    return r;
}
PS3RT_INLINE PPCV ppc_vmladduhm(const PPCV& a, const PPCV& b, const PPCV& c)
{
    PPCV r;
    for (int i = 0; i < 8; i++) r.u16[i] = uint16_t(uint32_t(a.u16[i]) * b.u16[i] + c.u16[i]);
    return r;
}
PS3RT_INLINE PPCV ppc_vmsumubm(const PPCV& a, const PPCV& b, const PPCV& c)
{
    PPCV r;
    for (int k = 0; k < 4; k++)
    {
        uint32_t s = c.u32[PPC_VW(k)];
        for (int j = 0; j < 4; j++) s += uint32_t(a.u8[PPC_VB(4 * k + j)]) * b.u8[PPC_VB(4 * k + j)];
        r.u32[PPC_VW(k)] = s;
    }
    return r;
}
PS3RT_INLINE PPCV ppc_vmsummbm(const PPCV& a, const PPCV& b, const PPCV& c)
{
    PPCV r;
    for (int k = 0; k < 4; k++)
    {
        int32_t s = c.s32[PPC_VW(k)];
        for (int j = 0; j < 4; j++) s += int32_t(a.s8[PPC_VB(4 * k + j)]) * int32_t(b.u8[PPC_VB(4 * k + j)]);
        r.s32[PPC_VW(k)] = s;
    }
    return r;
}
PS3RT_INLINE PPCV ppc_vmsumuhm(const PPCV& a, const PPCV& b, const PPCV& c)
{
    PPCV r;
    for (int k = 0; k < 4; k++)
    {
        uint32_t s = c.u32[PPC_VW(k)];
        for (int j = 0; j < 2; j++) s += uint32_t(a.u16[PPC_VH(2 * k + j)]) * b.u16[PPC_VH(2 * k + j)];
        r.u32[PPC_VW(k)] = s;
    }
    return r;
}
PS3RT_INLINE PPCV ppc_vmsumuhs(const PPCV& a, const PPCV& b, const PPCV& c, uint32_t& vscr)
{
    PPCV r;
    for (int k = 0; k < 4; k++)
    {
        uint64_t s = c.u32[PPC_VW(k)];
        for (int j = 0; j < 2; j++) s += uint64_t(a.u16[PPC_VH(2 * k + j)]) * b.u16[PPC_VH(2 * k + j)];
        r.u32[PPC_VW(k)] = uint32_t(sat_uu(s, 0xFFFFFFFFu, vscr));
    }
    return r;
}
PS3RT_INLINE PPCV ppc_vmsumshm(const PPCV& a, const PPCV& b, const PPCV& c)
{
    PPCV r;
    for (int k = 0; k < 4; k++)
    {
        int32_t s = c.s32[PPC_VW(k)];
        for (int j = 0; j < 2; j++) s += int32_t(a.s16[PPC_VH(2 * k + j)]) * b.s16[PPC_VH(2 * k + j)];
        r.s32[PPC_VW(k)] = s;
    }
    return r;
}
PS3RT_INLINE PPCV ppc_vmsumshs(const PPCV& a, const PPCV& b, const PPCV& c, uint32_t& vscr)
{
    PPCV r;
    for (int k = 0; k < 4; k++)
    {
        int64_t s = c.s32[PPC_VW(k)];
        for (int j = 0; j < 2; j++) s += int64_t(a.s16[PPC_VH(2 * k + j)]) * b.s16[PPC_VH(2 * k + j)];
        r.s32[PPC_VW(k)] = int32_t(sat_s(s, INT32_MIN, INT32_MAX, vscr));
    }
    return r;
}
PS3RT_INLINE PPCV ppc_vsum4ubs(const PPCV& a, const PPCV& b, uint32_t& vscr)
{
    PPCV r;
    for (int k = 0; k < 4; k++)
    {
        uint64_t s = b.u32[PPC_VW(k)];
        for (int j = 0; j < 4; j++) s += a.u8[PPC_VB(4 * k + j)];
        r.u32[PPC_VW(k)] = uint32_t(sat_uu(s, 0xFFFFFFFFu, vscr));
    }
    return r;
}
PS3RT_INLINE PPCV ppc_vsum4sbs(const PPCV& a, const PPCV& b, uint32_t& vscr)
{
    PPCV r;
    for (int k = 0; k < 4; k++)
    {
        int64_t s = b.s32[PPC_VW(k)];
        for (int j = 0; j < 4; j++) s += a.s8[PPC_VB(4 * k + j)];
        r.s32[PPC_VW(k)] = int32_t(sat_s(s, INT32_MIN, INT32_MAX, vscr));
    }
    return r;
}
PS3RT_INLINE PPCV ppc_vsum4shs(const PPCV& a, const PPCV& b, uint32_t& vscr)
{
    PPCV r;
    for (int k = 0; k < 4; k++)
    {
        int64_t s = b.s32[PPC_VW(k)];
        for (int j = 0; j < 2; j++) s += a.s16[PPC_VH(2 * k + j)];
        r.s32[PPC_VW(k)] = int32_t(sat_s(s, INT32_MIN, INT32_MAX, vscr));
    }
    return r;
}
PS3RT_INLINE PPCV ppc_vsum2sws(const PPCV& a, const PPCV& b, uint32_t& vscr)
{
    PPCV r;
    r.u64[0] = r.u64[1] = 0;
    for (int j = 0; j < 2; j++)
    {
        int64_t s = int64_t(a.s32[PPC_VW(2 * j)]) + a.s32[PPC_VW(2 * j + 1)] + b.s32[PPC_VW(2 * j + 1)];
        r.s32[PPC_VW(2 * j + 1)] = int32_t(sat_s(s, INT32_MIN, INT32_MAX, vscr));
    }
    return r;
}
PS3RT_INLINE PPCV ppc_vsumsws(const PPCV& a, const PPCV& b, uint32_t& vscr)
{
    PPCV r;
    r.u64[0] = r.u64[1] = 0;
    int64_t s = int64_t(b.s32[PPC_VW(3)]);
    for (int k = 0; k < 4; k++) s += a.s32[PPC_VW(k)];
    r.s32[PPC_VW(3)] = int32_t(sat_s(s, INT32_MIN, INT32_MAX, vscr));
    return r;
}

// ---- compare (result: all ones / all zeros per element)
#define PPC_V_CMP(name, T, field, n, expr) \
    PS3RT_INLINE PPCV ppc_##name(const PPCV& a, const PPCV& b) { PPCV r; for (int i = 0; i < (n); i++) { T x_ = a.field[i]; T y_ = b.field[i]; r.field[i] = (expr) ? T(~T(0)) : T(0); } return r; }
PPC_V_CMP(vcmpequb, uint8_t, u8, 16, x_ == y_)
PPC_V_CMP(vcmpequh, uint16_t, u16, 8, x_ == y_)
PPC_V_CMP(vcmpequw, uint32_t, u32, 4, x_ == y_)
PPC_V_CMP(vcmpgtub, uint8_t, u8, 16, x_ > y_)
PPC_V_CMP(vcmpgtuh, uint16_t, u16, 8, x_ > y_)
PPC_V_CMP(vcmpgtuw, uint32_t, u32, 4, x_ > y_)
PS3RT_INLINE PPCV ppc_vcmpgtsb(const PPCV& a, const PPCV& b) { PPCV r; for (int i = 0; i < 16; i++) r.u8[i] = a.s8[i] > b.s8[i] ? 0xFF : 0; return r; }
PS3RT_INLINE PPCV ppc_vcmpgtsh(const PPCV& a, const PPCV& b) { PPCV r; for (int i = 0; i < 8; i++) r.u16[i] = a.s16[i] > b.s16[i] ? 0xFFFF : 0; return r; }
PS3RT_INLINE PPCV ppc_vcmpgtsw(const PPCV& a, const PPCV& b) { PPCV r; for (int i = 0; i < 4; i++) r.u32[i] = a.s32[i] > b.s32[i] ? 0xFFFFFFFFu : 0; return r; }
PS3RT_INLINE PPCV ppc_vcmpeqfp(const PPCV& a, const PPCV& b) { PPCV r; for (int i = 0; i < 4; i++) r.u32[i] = a.f32[i] == b.f32[i] ? 0xFFFFFFFFu : 0; return r; }
PS3RT_INLINE PPCV ppc_vcmpgefp(const PPCV& a, const PPCV& b) { PPCV r; for (int i = 0; i < 4; i++) r.u32[i] = a.f32[i] >= b.f32[i] ? 0xFFFFFFFFu : 0; return r; }
PS3RT_INLINE PPCV ppc_vcmpgtfp(const PPCV& a, const PPCV& b) { PPCV r; for (int i = 0; i < 4; i++) r.u32[i] = a.f32[i] > b.f32[i] ? 0xFFFFFFFFu : 0; return r; }
// vcmpbfp: bit 0 set when a > b, bit 1 set when a < -b (out of bounds); a NaN operand sets both bits
PS3RT_INLINE PPCV ppc_vcmpbfp(const PPCV& a, const PPCV& b)
{
    PPCV r;
    for (int i = 0; i < 4; i++)
    {
        float x = a.f32[i], y = b.f32[i];
        bool nan = x != x || y != y;
        bool gt = nan || x > y;
        bool lt = nan || x < -y;
        r.u32[i] = (gt ? 0x80000000u : 0u) | (lt ? 0x40000000u : 0u);
    }
    return r;
}
// CR6 of the record forms: LT = all elements true, EQ = all false.
PS3RT_INLINE void ppc_vcmp_cr6(PPCCRRegister& cr6, const PPCV& r)
{
    cr6.lt = r.u64[0] == ~0ull && r.u64[1] == ~0ull;
    cr6.gt = 0;
    cr6.eq = r.u64[0] == 0 && r.u64[1] == 0;
    cr6.so = 0;
}
PS3RT_INLINE void ppc_vcmpbfp_cr6(PPCCRRegister& cr6, const PPCV& r)
{
    cr6.lt = 0;
    cr6.gt = 0;
    cr6.eq = r.u64[0] == 0 && r.u64[1] == 0; // every element within bounds
    cr6.so = 0;
}

// ---- floating point
PS3RT_INLINE PPCV ppc_vaddfp(const PPCV& a, const PPCV& b) { PPCV r; for (int i = 0; i < 4; i++) r.f32[i] = a.f32[i] + b.f32[i]; return r; }
PS3RT_INLINE PPCV ppc_vsubfp(const PPCV& a, const PPCV& b) { PPCV r; for (int i = 0; i < 4; i++) r.f32[i] = a.f32[i] - b.f32[i]; return r; }
// vmaddfp vD,vA,vC,vB = vA * vC + vB (single fused rounding)
PS3RT_INLINE PPCV ppc_vmaddfp(const PPCV& a, const PPCV& c, const PPCV& b) { PPCV r; for (int i = 0; i < 4; i++) r.f32[i] = std::fmaf(a.f32[i], c.f32[i], b.f32[i]); return r; }
// vnmsubfp vD,vA,vC,vB = -(vA * vC - vB)
PS3RT_INLINE PPCV ppc_vnmsubfp(const PPCV& a, const PPCV& c, const PPCV& b) { PPCV r; for (int i = 0; i < 4; i++) r.f32[i] = -std::fmaf(a.f32[i], c.f32[i], -b.f32[i]); return r; }
PS3RT_INLINE float ppc_fmaxf(float x, float y) { return (x != x) ? x : (y != y) ? y : (x > y ? x : (y > x ? y : (std::signbit(x) ? y : x))); }
PS3RT_INLINE float ppc_fminf(float x, float y) { return (x != x) ? x : (y != y) ? y : (x < y ? x : (y < x ? y : (std::signbit(x) ? x : y))); }
PS3RT_INLINE PPCV ppc_vmaxfp(const PPCV& a, const PPCV& b) { PPCV r; for (int i = 0; i < 4; i++) r.f32[i] = ppc_fmaxf(a.f32[i], b.f32[i]); return r; }
PS3RT_INLINE PPCV ppc_vminfp(const PPCV& a, const PPCV& b) { PPCV r; for (int i = 0; i < 4; i++) r.f32[i] = ppc_fminf(a.f32[i], b.f32[i]); return r; }
PS3RT_INLINE PPCV ppc_vrefp(const PPCV& b) { PPCV r; for (int i = 0; i < 4; i++) r.f32[i] = 1.0f / b.f32[i]; return r; }
PS3RT_INLINE PPCV ppc_vrsqrtefp(const PPCV& b) { PPCV r; for (int i = 0; i < 4; i++) r.f32[i] = 1.0f / std::sqrt(b.f32[i]); return r; }
PS3RT_INLINE PPCV ppc_vexptefp(const PPCV& b) { PPCV r; for (int i = 0; i < 4; i++) r.f32[i] = std::exp2(b.f32[i]); return r; }
PS3RT_INLINE PPCV ppc_vlogefp(const PPCV& b) { PPCV r; for (int i = 0; i < 4; i++) r.f32[i] = std::log2(b.f32[i]); return r; }
PS3RT_INLINE PPCV ppc_vrfin(const PPCV& b) { PPCV r; for (int i = 0; i < 4; i++) r.f32[i] = rnd_ties_even(b.f32[i]); return r; }
PS3RT_INLINE PPCV ppc_vrfiz(const PPCV& b) { PPCV r; for (int i = 0; i < 4; i++) r.f32[i] = std::trunc(b.f32[i]); return r; }
PS3RT_INLINE PPCV ppc_vrfip(const PPCV& b) { PPCV r; for (int i = 0; i < 4; i++) r.f32[i] = std::ceil(b.f32[i]); return r; }
PS3RT_INLINE PPCV ppc_vrfim(const PPCV& b) { PPCV r; for (int i = 0; i < 4; i++) r.f32[i] = std::floor(b.f32[i]); return r; }
PS3RT_INLINE PPCV ppc_vcfux(const PPCV& b, unsigned imm) { PPCV r; float s = std::ldexp(1.0f, -int(imm)); for (int i = 0; i < 4; i++) r.f32[i] = float(b.u32[i]) * s; return r; }
PS3RT_INLINE PPCV ppc_vcfsx(const PPCV& b, unsigned imm) { PPCV r; float s = std::ldexp(1.0f, -int(imm)); for (int i = 0; i < 4; i++) r.f32[i] = float(b.s32[i]) * s; return r; }
PS3RT_INLINE PPCV ppc_vctuxs(const PPCV& b, unsigned imm, uint32_t& vscr)
{
    PPCV r;
    double s = std::ldexp(1.0, int(imm));
    for (int i = 0; i < 4; i++)
    {
        double x = double(b.f32[i]) * s;
        if (x != x) { r.u32[i] = 0; vscr |= 1; continue; }
        x = std::trunc(x);
        if (x < 0) { r.u32[i] = 0; vscr |= 1; }
        else if (x > 4294967295.0) { r.u32[i] = 0xFFFFFFFFu; vscr |= 1; }
        else r.u32[i] = uint32_t(x);
    }
    return r;
}
PS3RT_INLINE PPCV ppc_vctsxs(const PPCV& b, unsigned imm, uint32_t& vscr)
{
    PPCV r;
    double s = std::ldexp(1.0, int(imm));
    for (int i = 0; i < 4; i++)
    {
        double x = double(b.f32[i]) * s;
        if (x != x) { r.s32[i] = 0; vscr |= 1; continue; }
        x = std::trunc(x);
        if (x < -2147483648.0) { r.s32[i] = INT32_MIN; vscr |= 1; }
        else if (x > 2147483647.0) { r.s32[i] = INT32_MAX; vscr |= 1; }
        else r.s32[i] = int32_t(x);
    }
    return r;
}

// ---- memory
PS3RT_INLINE PPCV ppc_lvx(const uint8_t* base, uint32_t ea)
{
    PPCV r;
    const uint8_t* p = base + (ea & ~15u);
    for (int i = 0; i < 16; i++) r.u8[15 - i] = p[i];
    return r;
}
PS3RT_INLINE void ppc_stvx(uint8_t* base, uint32_t ea, const PPCV& v)
{
    uint8_t* p = base + (ea & ~15u);
    for (int i = 0; i < 16; i++) p[i] = v.u8[15 - i];
}
// lvlx: bytes from EA to the end of its quadword, left justified, rest zero. lvrx: the bytes before EA in the quadword, right justified.
PS3RT_INLINE PPCV ppc_lvlx(const uint8_t* base, uint32_t ea)
{
    PPCV r;
    r.u64[0] = r.u64[1] = 0;
    unsigned eb = ea & 15;
    for (unsigned k = 0; k + eb < 16; k++) r.u8[PPC_VB(k)] = base[(ea & ~15u) + eb + k];
    return r;
}
PS3RT_INLINE PPCV ppc_lvrx(const uint8_t* base, uint32_t ea)
{
    PPCV r;
    r.u64[0] = r.u64[1] = 0;
    unsigned eb = ea & 15;
    for (unsigned k = 0; k < eb; k++) r.u8[PPC_VB(16 - eb + k)] = base[(ea & ~15u) + k];
    return r;
}
PS3RT_INLINE void ppc_stvlx(uint8_t* base, uint32_t ea, const PPCV& v)
{
    unsigned eb = ea & 15;
    for (unsigned k = 0; k + eb < 16; k++) base[(ea & ~15u) + eb + k] = v.u8[PPC_VB(k)];
}
PS3RT_INLINE void ppc_stvrx(uint8_t* base, uint32_t ea, const PPCV& v)
{
    unsigned eb = ea & 15;
    for (unsigned k = 0; k < eb; k++) base[(ea & ~15u) + k] = v.u8[PPC_VB(16 - eb + k)];
}
PS3RT_INLINE PPCV ppc_lvsl(uint32_t ea)
{
    PPCV r;
    unsigned sh = ea & 15;
    for (unsigned k = 0; k < 16; k++) r.u8[PPC_VB(k)] = uint8_t(sh + k);
    return r;
}
PS3RT_INLINE PPCV ppc_lvsr(uint32_t ea)
{
    PPCV r;
    unsigned sh = ea & 15;
    for (unsigned k = 0; k < 16; k++) r.u8[PPC_VB(k)] = uint8_t(16 - sh + k);
    return r;
}
PS3RT_INLINE void ppc_mfvscr(PPCV& d, uint32_t vscr) { d.u64[0] = d.u64[1] = 0; d.u32[PPC_VW(3)] = vscr; }
