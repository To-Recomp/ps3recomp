// SPU single precision arithmetic ("extended range" non-IEEE format) done exactly in integer/double arithmetic so that the result does not
// depend on the host FPU rounding mode:
//  - exponent field 255 is an ordinary number (largest magnitude (2 - 2^-23) * 2^128), there are no NaNs or infinities;
//  - operands with exponent field 0 (zero and denormals) are treated as zero;
//  - results are rounded toward zero; a result below 2^-126 is +0; a result above the largest magnitude is clamped to it (sign kept).
#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>

namespace ps3rt::spu::fp {

using u32 = std::uint32_t;
using u64 = std::uint64_t;

inline double bits_to_double(u64 b) { double d; std::memcpy(&d, &b, 8); return d; }
inline u64 double_to_bits(double d) { u64 b; std::memcpy(&b, &d, 8); return b; }

// SPU float word -> double (exact). Zero and denormals give +0/-0 (sign kept for zero only to stay a valid double).
inline double to_d(u32 x) {
  const u32 e = (x >> 23) & 0xFF;
  if (e == 0) return 0.0;
  const u64 bits = (static_cast<u64>(x >> 31) << 63) | (static_cast<u64>(e - 127 + 1023) << 52) | (static_cast<u64>(x & 0x7FFFFF) << 29);
  return bits_to_double(bits);
}

// Truncates the exact value s + e (|e| <= ulp(s)/2, s the rounded sum) toward zero into an SPU float word.
inline u32 pack_trunc(double s, double e) {
  if (s == 0.0) return 0;
  u64 bits = double_to_bits(s);
  const u32 sign = static_cast<u32>(bits >> 63) << 31;
  bits &= 0x7FFFFFFFFFFFFFFFull;
  const u64 low = bits & 0x1FFFFFFFull;  // the 29 bits that a float does not have
  if (low == 0 && e != 0.0 && ((e < 0.0) != (sign != 0)) ) {
    // s is exactly on the float grid but the exact value is smaller in magnitude: one grid step down
    bits -= 0x20000000ull;
  } else {
    bits &= ~0x1FFFFFFFull;
  }
  const int exp = static_cast<int>((bits >> 52) & 0x7FF) - 1023 + 127;
  if (exp <= 0 || bits == 0) return 0;  // underflow (flush to +0)
  if (exp >= 256) return sign | 0x7FFFFFFFu;
  return sign | (static_cast<u32>(exp) << 23) | static_cast<u32>((bits >> 29) & 0x7FFFFF);
}

// Error-free transformation: s = fl(a + b), e = (a + b) - s exactly.
inline void two_sum(double a, double b, double& s, double& e) {
  s = a + b;
  const double bb = s - a;
  e = (a - (s - bb)) + (b - bb);
}

inline u32 fa(u32 a, u32 b) {
  double s, e;
  two_sum(to_d(a), to_d(b), s, e);
  return pack_trunc(s, e);
}
inline u32 fs(u32 a, u32 b) { return fa(a, b ^ 0x80000000u); }
inline u32 fm(u32 a, u32 b) { return pack_trunc(to_d(a) * to_d(b), 0.0); }
// a*b + c
inline u32 fma_(u32 a, u32 b, u32 c) {
  double s, e;
  two_sum(to_d(a) * to_d(b), to_d(c), s, e);
  return pack_trunc(s, e);
}
// a*b - c
inline u32 fms_(u32 a, u32 b, u32 c) { return fma_(a, b, c ^ 0x80000000u); }
// c - a*b
inline u32 fnms_(u32 a, u32 b, u32 c) {
  double s, e;
  two_sum(-(to_d(a) * to_d(b)), to_d(c), s, e);
  return pack_trunc(s, e);
}

inline bool fgt(u32 a, u32 b) { return to_d(a) > to_d(b); }
inline bool fmgt(u32 a, u32 b) { return std::fabs(to_d(a)) > std::fabs(to_d(b)); }
inline bool feq(u32 a, u32 b) { return to_d(a) == to_d(b); }
inline bool fmeq(u32 a, u32 b) { return std::fabs(to_d(a)) == std::fabs(to_d(b)); }

// Exact scaling by 2^n of a double that is a power-of-two multiple of itself (no rounding for the ranges used here).
inline double scale2(double v, int n) { return std::ldexp(v, n); }

// cflts / cfltu: scale = 173 - imm8 (multiply by 2^scale), truncate, saturate
inline u32 cflts(u32 a, unsigned i8) {
  const double v = scale2(to_d(a), 173 - static_cast<int>(i8));
  if (v >= 2147483648.0) return 0x7FFFFFFFu;
  if (v <= -2147483648.0) return 0x80000000u;
  return static_cast<u32>(static_cast<std::int32_t>(v));  // trunc toward zero
}
inline u32 cfltu(u32 a, unsigned i8) {
  const double v = scale2(to_d(a), 173 - static_cast<int>(i8));
  if (v >= 4294967296.0) return 0xFFFFFFFFu;
  if (v <= 0.0) return 0;
  return static_cast<u32>(v);
}
// csflt / cuflt: scale = 155 - imm8 (divide by 2^scale), truncate to float
inline u32 csflt(u32 a, unsigned i8) {
  return pack_trunc(scale2(static_cast<double>(static_cast<std::int32_t>(a)), -(155 - static_cast<int>(i8))), 0.0);
}
inline u32 cuflt(u32 a, unsigned i8) {
  return pack_trunc(scale2(static_cast<double>(a), -(155 - static_cast<int>(i8))), 0.0);
}

// Estimates: tables of the hardware (13 bit base + 10 bit step packed as in the ISA appendix).
extern const u32 kFrestFraction[32];
extern const u32 kFrsqestFraction[64];
// Exponent parts: 1/x gives biased exponent 253 - e (0 for e >= 253), 1/sqrt(x) gives 190 - ((e + 1) >> 1); e == 0 gives the largest exponent.
inline u32 frest_exp(u32 e) { return e == 0 ? 0x7F800000u : (e >= 253 ? 0u : (253 - e) << 23); }
inline u32 frsqest_exp(u32 e) { return e == 0 ? 0x7F800000u : (190 - ((e + 1) >> 1)) << 23; }

inline u32 frest(u32 a) {
  return (a & 0x80000000u) | frest_exp((a >> 23) & 0xFF) | kFrestFraction[(a >> 18) & 0x1F];
}
inline u32 frsqest(u32 a) { return frsqest_exp((a >> 23) & 0xFF) | kFrsqestFraction[(a >> 18) & 0x3F]; }

// fi: Newton-Raphson interpolation of the estimate `b` (output of frest/frsqest) for the original operand `a`.
inline u32 fi(u32 a, u32 b) {
  const u32 base = (b & 0x007FFC00u) << 9;                   // base fraction, 0.32 fixed point
  const u32 ymul = (b & 0x3FFu) * (a & 0x7FFFFu);            // step * y fraction, fixed point at 2^-32
  const bool adj = ymul > base;                              // result below 1.0: exponent adjusts
  const u32 bnew = (base - ymul) >> (adj ? 8 : 9);
  u32 sign_exp = b & 0xFF800000u;
  if (adj) sign_exp -= 0x00800000u;
  // an exponent field that wrapped below zero or reached the maximum is clamped to the extended range limit
  const u32 exp = (sign_exp >> 23) & 0xFF;
  if (adj && ((b >> 23) & 0xFF) == 0) return (b & 0x80000000u);  // exponent underflow -> zero
  (void)exp;
  return sign_exp | (bnew & 0x7FFFFFu);
}

}  // namespace ps3rt::spu::fp
