// The host float path of translated blocks (fp::host_arith4 under fp::RoundZero) gives the scalar SPU result in every lane, or says it
// cannot (extended range): edge encodings in every combination, then random words including cancellation.
#include <cstdio>
#include <random>
#include <vector>

#include "spu_float.hpp"

namespace fp = ps3rt::spu::fp;
using fp::u32;

#ifdef PS3RT_SPU_FP_HOST
namespace {
int failures = 0;
long long taken = 0, total = 0;

u32 scalar(fp::Arith op, u32 a, u32 b, u32 c) {
  switch (op) {
    case fp::Arith::add: return fp::fa(a, b);
    case fp::Arith::sub: return fp::fs(a, b);
    case fp::Arith::mul: return fp::fm(a, b);
    case fp::Arith::madd: return fp::fma_(a, b, c);
    case fp::Arith::msub: return fp::fms_(a, b, c);
    default: return fp::fnms_(a, b, c);
  }
}

template <fp::Arith OP>
void check(const u32 (&a)[4], const u32 (&b)[4], const u32 (&c)[4]) {
  u32 out[4];
  bool done;
  {
    const fp::RoundZero rz;
    done = fp::host_arith4<OP>(a, b, c, out);
  }
  ++total;
  if (!done) return;
  ++taken;
  for (int i = 0; i < 4; i++) {
    const u32 want = scalar(OP, a[i], b[i], c[i]);
    if (out[i] != want && failures++ < 10)
      std::printf("FAILED op %d: %08x %08x %08x -> %08x, scalar %08x\n", static_cast<int>(OP), a[i], b[i], c[i], out[i], want);
  }
}

void all_ops(const u32 (&a)[4], const u32 (&b)[4], const u32 (&c)[4]) {
  check<fp::Arith::add>(a, b, c);
  check<fp::Arith::sub>(a, b, c);
  check<fp::Arith::mul>(a, b, c);
  check<fp::Arith::madd>(a, b, c);
  check<fp::Arith::msub>(a, b, c);
  check<fp::Arith::nmsub>(a, b, c);
}
}  // namespace

int main() {
#if defined(__AVX2__)
  if (!__builtin_cpu_supports("avx2")) return 77;  // skipped
#endif
  std::vector<u32> edge;
  for (u32 m : {0x00000000u, 0x00000001u, 0x007FFFFFu, 0x00800000u, 0x00800001u, 0x00FFFFFFu, 0x20000000u, 0x33800000u, 0x34000000u,
                0x3F7FFFFFu, 0x3F800000u, 0x3F800001u, 0x40490FDBu, 0x4B7FFFFFu, 0x5F000000u, 0x7E800000u, 0x7F000000u, 0x7F7FFFFFu,
                0x7F800000u, 0x7FFFFFFFu}) {
    edge.push_back(m);
    edge.push_back(m | 0x80000000u);
  }
  // one value per lane set: a lane out of range must not hide the others
  for (u32 x : edge)
    for (u32 y : edge)
      for (u32 z : edge) {
        const u32 a[4] = {x, x, x, x}, b[4] = {y, y, y, y}, c[4] = {z, z, z, z};
        all_ops(a, b, c);
      }
  std::mt19937 rng(1);
  for (int it = 0; it < 1000000; it++) {
    u32 a[4], b[4], c[4];
    for (int i = 0; i < 4; i++) {
      a[i] = rng();
      b[i] = (it & 1) ? (a[i] ^ (rng() & 0x8080000Fu)) : rng();
      c[i] = (it & 2) ? (a[i] ^ 0x80000000u ^ (rng() & 3u)) : rng();
    }
    all_ops(a, b, c);
  }
  if (taken < total / 2) {
    std::printf("FAILED: host path taken for only %lld of %lld\n", taken, total);
    ++failures;
  }
  std::printf("%s (%d failures, host path %lld of %lld)\n", failures ? "FAILED" : "OK", failures, taken, total);
  return failures ? 1 : 0;
}
#else
int main() { return 0; }
#endif
