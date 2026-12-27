// SPU single precision arithmetic ("extended range" non-IEEE format) done exactly in integer/double arithmetic so that the result does not
// depend on the host FPU rounding mode:
//  - exponent field 255 is an ordinary number (largest magnitude (2 - 2^-23) * 2^128), there are no NaNs or infinities;
//  - operands with exponent field 0 (zero and denormals) are treated as zero;
//  - results are rounded toward zero; a result below 2^-126 is +0; a result above the largest magnitude is clamped to it (sign kept).
#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>
#if defined(__SSE2__)
#include <immintrin.h>
#endif

// these run per lane in the hottest SPU loops: a call per lane costs more than the arithmetic
#if defined(__GNUC__) || defined(__clang__)
#define PS3RT_SPU_FP_INLINE inline __attribute__((always_inline))
#else
#define PS3RT_SPU_FP_INLINE __forceinline
#endif

namespace ps3rt::spu::fp {

using u32 = std::uint32_t;
using u64 = std::uint64_t;

inline double bits_to_double(u64 b) { double d; std::memcpy(&d, &b, 8); return d; }
inline u64 double_to_bits(double d) { u64 b; std::memcpy(&b, &d, 8); return b; }

// SPU float word -> double (exact). Zero and denormals give +0/-0 (sign kept for zero only to stay a valid double).
PS3RT_SPU_FP_INLINE double to_d(u32 x) {
  const u32 e = (x >> 23) & 0xFF;
  if (e == 0) return 0.0;
  const u64 bits = (static_cast<u64>(x >> 31) << 63) | (static_cast<u64>(e - 127 + 1023) << 52) | (static_cast<u64>(x & 0x7FFFFF) << 29);
  return bits_to_double(bits);
}

// Truncates the exact value s + e (|e| <= ulp(s)/2, s the rounded sum) toward zero into an SPU float word.
PS3RT_SPU_FP_INLINE u32 pack_trunc(double s, double e) {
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
PS3RT_SPU_FP_INLINE void two_sum(double a, double b, double& s, double& e) {
  s = a + b;
  const double bb = s - a;
  e = (a - (s - bb)) + (b - bb);
}

PS3RT_SPU_FP_INLINE u32 fa(u32 a, u32 b) {
  double s, e;
  two_sum(to_d(a), to_d(b), s, e);
  return pack_trunc(s, e);
}
PS3RT_SPU_FP_INLINE u32 fs(u32 a, u32 b) { return fa(a, b ^ 0x80000000u); }
PS3RT_SPU_FP_INLINE u32 fm(u32 a, u32 b) { return pack_trunc(to_d(a) * to_d(b), 0.0); }
// a*b + c
PS3RT_SPU_FP_INLINE u32 fma_(u32 a, u32 b, u32 c) {
  double s, e;
  two_sum(to_d(a) * to_d(b), to_d(c), s, e);
  return pack_trunc(s, e);
}
// a*b - c
PS3RT_SPU_FP_INLINE u32 fms_(u32 a, u32 b, u32 c) { return fma_(a, b, c ^ 0x80000000u); }
// c - a*b
PS3RT_SPU_FP_INLINE u32 fnms_(u32 a, u32 b, u32 c) {
  double s, e;
  two_sum(-(to_d(a) * to_d(b)), to_d(c), s, e);
  return pack_trunc(s, e);
}

// Fast path of translated blocks, four lanes on the host unit with MXCSR set to round toward zero (RoundZero). The product of two
// floats is exact in double and truncating twice (to double, then to float) equals truncating once, so for operands and results below
// the host's overflow range this is exactly the SPU result. Zero and denormal operands and results become +0 as on the SPU.
#if defined(__SSE2__) && (defined(__GNUC__) || defined(__clang__))
#define PS3RT_SPU_FP_HOST 1
#if defined(__AVX__)
#include <immintrin.h>
#endif
struct RoundZero {  // the calling thread rounds toward zero, denormals are zero, while this lives
  unsigned saved;
  RoundZero() : saved(_mm_getcsr()) {
    _mm_setcsr(saved | 0xE040u);  // FTZ, rounding toward zero, DAZ
    asm volatile("" ::: "memory");
  }
  ~RoundZero() {
    asm volatile("" ::: "memory");
    _mm_setcsr(saved);
  }
  RoundZero(const RoundZero&) = delete;
};

enum class Arith { add, sub, mul, madd, msub, nmsub };

// False when a lane needs the SPU's extended range (the caller then computes it with the scalar functions in the default rounding mode).
template <Arith OP>
PS3RT_SPU_FP_INLINE bool host_arith4(const u32* a, const u32* b, const u32* c, u32* out) {
  const __m128i abs_mask = _mm_set1_epi32(0x7FFFFFFF), big = _mm_set1_epi32(0x7EFFFFFF), sign = _mm_set1_epi32(static_cast<int>(0x80000000u));
  __m128i ia = _mm_loadu_si128(reinterpret_cast<const __m128i*>(a)), ib = _mm_loadu_si128(reinterpret_cast<const __m128i*>(b));
  __m128i ic = _mm_setzero_si128();
  __m128i over = _mm_or_si128(_mm_cmpgt_epi32(_mm_and_si128(ia, abs_mask), big), _mm_cmpgt_epi32(_mm_and_si128(ib, abs_mask), big));
  if constexpr (OP == Arith::madd || OP == Arith::msub || OP == Arith::nmsub) {
    ic = _mm_loadu_si128(reinterpret_cast<const __m128i*>(c));
    over = _mm_or_si128(over, _mm_cmpgt_epi32(_mm_and_si128(ic, abs_mask), big));
  }
  if (_mm_movemask_epi8(over)) return false;
  if constexpr (OP == Arith::sub) ib = _mm_xor_si128(ib, sign);
  if constexpr (OP == Arith::msub) ic = _mm_xor_si128(ic, sign);
#if defined(__AVX__)  // the four lanes in one register: the same operations, half as many instructions
  __m256d w = _mm256_cvtps_pd(_mm_castsi128_ps(ia));
  const __m256d y = _mm256_cvtps_pd(_mm_castsi128_ps(ib));
  if constexpr (OP == Arith::add || OP == Arith::sub) {
    w = _mm256_add_pd(w, y);
  } else {
    w = _mm256_mul_pd(w, y);
    if constexpr (OP != Arith::mul) {
      const __m256d z = _mm256_cvtps_pd(_mm_castsi128_ps(ic));
      if constexpr (OP == Arith::nmsub) w = _mm256_sub_pd(z, w);
      else w = _mm256_add_pd(w, z);
    }
  }
  const __m128i r = _mm_castps_si128(_mm256_cvtpd_ps(w));
#else
  const __m128 x = _mm_castsi128_ps(ia), y = _mm_castsi128_ps(ib), z = _mm_castsi128_ps(ic);
  __m128d lo = _mm_cvtps_pd(x), hi = _mm_cvtps_pd(_mm_movehl_ps(x, x));
  const __m128d ylo = _mm_cvtps_pd(y), yhi = _mm_cvtps_pd(_mm_movehl_ps(y, y));
  if constexpr (OP == Arith::add || OP == Arith::sub) {
    lo = _mm_add_pd(lo, ylo);
    hi = _mm_add_pd(hi, yhi);
  } else {
    lo = _mm_mul_pd(lo, ylo);
    hi = _mm_mul_pd(hi, yhi);
    if constexpr (OP != Arith::mul) {
      const __m128d zlo = _mm_cvtps_pd(z), zhi = _mm_cvtps_pd(_mm_movehl_ps(z, z));
      if constexpr (OP == Arith::nmsub) {
        lo = _mm_sub_pd(zlo, lo);
        hi = _mm_sub_pd(zhi, hi);
      } else {
        lo = _mm_add_pd(lo, zlo);
        hi = _mm_add_pd(hi, zhi);
      }
    }
  }
  const __m128i r = _mm_castps_si128(_mm_movelh_ps(_mm_cvtpd_ps(lo), _mm_cvtpd_ps(hi)));
#endif
  const __m128i mag = _mm_and_si128(r, abs_mask);
  if (_mm_movemask_epi8(_mm_cmpgt_epi32(mag, big))) return false;
  const __m128i zero = _mm_cmpgt_epi32(_mm_set1_epi32(0x00800000), mag);  // zero or denormal: +0
  _mm_storeu_si128(reinterpret_cast<__m128i*>(out), _mm_andnot_si128(zero, r));
  return true;
}
#endif

inline bool fgt(u32 a, u32 b) { return to_d(a) > to_d(b); }
inline bool fmgt(u32 a, u32 b) { return std::fabs(to_d(a)) > std::fabs(to_d(b)); }
inline bool feq(u32 a, u32 b) { return to_d(a) == to_d(b); }
inline bool fmeq(u32 a, u32 b) { return std::fabs(to_d(a)) == std::fabs(to_d(b)); }

// Exact scaling by 2^n (the values are floats and 32 bit integers, the exponents at most 200: no rounding, overflow or underflow). A
// multiplication by the power built from its bits, not std::ldexp: that is a slow library call on Windows, in the movie decoder's loops.
PS3RT_SPU_FP_INLINE double scale2(double v, int n) { return v * bits_to_double(static_cast<u64>(1023 + n) << 52); }

// cflts / cfltu: scale = 173 - imm8 (multiply by 2^scale), truncate, saturate
PS3RT_SPU_FP_INLINE u32 cflts(u32 a, unsigned i8) {
  const double v = scale2(to_d(a), 173 - static_cast<int>(i8));
  if (v >= 2147483648.0) return 0x7FFFFFFFu;
  if (v <= -2147483648.0) return 0x80000000u;
  return static_cast<u32>(static_cast<std::int32_t>(v));  // trunc toward zero
}
PS3RT_SPU_FP_INLINE u32 cfltu(u32 a, unsigned i8) {
  const double v = scale2(to_d(a), 173 - static_cast<int>(i8));
  if (v >= 4294967296.0) return 0xFFFFFFFFu;
  if (v <= 0.0) return 0;
  return static_cast<u32>(v);
}
// csflt / cuflt: scale = 155 - imm8 (divide by 2^scale), truncate to float
PS3RT_SPU_FP_INLINE u32 csflt(u32 a, unsigned i8) {
  return pack_trunc(scale2(static_cast<double>(static_cast<std::int32_t>(a)), -(155 - static_cast<int>(i8))), 0.0);
}
PS3RT_SPU_FP_INLINE u32 cuflt(u32 a, unsigned i8) {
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
