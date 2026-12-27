// Registry of the translated SPU blocks (spu_recomp.hpp).
#include "spu_recomp.hpp"

#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#if defined(__SSE2__)
#include <emmintrin.h>
#endif
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#define PS3RT_SPU_MATCH_AVX2 1
#include <cpuid.h>
#include <immintrin.h>
#endif

namespace ps3rt::spu {

namespace {
std::array<Block*, kLsSize / 4>& heads() {  // function local: registration runs from static initialisers
  static std::array<Block*, kLsSize / 4> h{};
  return h;
}
}  // namespace

namespace {
#if defined(PS3RT_SPU_MATCH_AVX2)
// cpuid itself rather than __builtin_cpu_supports: the table behind the builtin stays empty in the Zig (mingw) build, which then says no
// to everything. AVX2 needs the processor (leaf 7) and the operating system saving the ymm registers (OSXSAVE, XCR0).
bool detect_avx2() {
  unsigned a = 0, b = 0, c = 0, d = 0;
  if (!__get_cpuid(1, &a, &b, &c, &d) || !(c & (1u << 27))) return false;
  unsigned lo = 0, hi = 0;
  __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
  if ((lo & 6u) != 6u) return false;
  return __get_cpuid_count(7, 0, &a, &b, &c, &d) && (b & (1u << 5));
}
#endif
bool have_avx2() {
#if defined(PS3RT_SPU_MATCH_AVX2)
  static const bool v = detect_avx2();
  return v;
#else
  return false;
#endif
}
}  // namespace

void register_blocks(Block* blocks, std::size_t n, bool avx2) {
  if (avx2 && !have_avx2()) {
    static bool told = false;
    if (!told) std::fprintf(stderr, "[spu] this processor has no AVX2: the translated SPU code is not used (build with -DPS3RT_SPU_AVX2=OFF)\n");
    told = true;
    return;
  }
  for (std::size_t i = 0; i < n; ++i) {
    Block*& head = heads()[(blocks[i].addr & (kLsSize - 1)) >> 2];
    blocks[i].next = head;
    head = &blocks[i];
  }
}

namespace {
// Every execution of a block compares its words with the local store: a fifth of the SPU threads' time while a movie decodes. So the
// comparison is a vector at a time (the last step overlaps) with one branch at the end, a mismatch being the rare case.
inline bool matches(const Block* b, const u8* code) {
  const u8* want = reinterpret_cast<const u8*>(b->words);
  const std::size_t bytes = b->len * 4;
#if defined(__SSE2__)
  if (bytes >= 16) {
    const auto diff = [&](std::size_t at) {
      return _mm_xor_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(code + at)),
                           _mm_loadu_si128(reinterpret_cast<const __m128i*>(want + at)));
    };
    __m128i d = diff(bytes - 16);
    for (std::size_t at = 0; at + 16 < bytes; at += 16) d = _mm_or_si128(d, diff(at));
    return _mm_movemask_epi8(_mm_cmpeq_epi8(d, _mm_setzero_si128())) == 0xFFFF;
  }
#endif
  u32 d = 0;
  for (std::size_t at = 0; at < bytes; at += 4) {
    u32 have;
    std::memcpy(&have, code + at, 4);
    d |= have ^ b->words[at / 4];
  }
  return d == 0;
}

#if defined(PS3RT_SPU_MATCH_AVX2)
__attribute__((target("avx2"))) inline bool matches_avx2(const Block* b, const u8* code) {
  const std::size_t bytes = b->len * 4;
  if (bytes < 32) return matches(b, code);
  const u8* want = reinterpret_cast<const u8*>(b->words);
  const auto diff = [&](std::size_t at) __attribute__((target("avx2"))) {
    return _mm256_xor_si256(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(code + at)),
                            _mm256_loadu_si256(reinterpret_cast<const __m256i*>(want + at)));
  };
  __m256i d = diff(bytes - 32);
  for (std::size_t at = 0; at + 32 < bytes; at += 32) d = _mm256_or_si256(d, diff(at));
  return _mm256_testz_si256(d, d) != 0;
}
#endif

std::array<std::atomic<const Block*>, kLsSize / 4>& hints() {
  static std::array<std::atomic<const Block*>, kLsSize / 4> h{};
  return h;
}

// the images of a game share addresses: the block that matched last there is tried first
#define PS3RT_SPU_FIND(MATCHES)                                        \
  std::atomic<const Block*>& hint = hints()[pc >> 2];                  \
  const u8* code = ls + pc;                                            \
  const Block* h = hint.load(std::memory_order_relaxed);               \
  if (h && MATCHES(h, code)) return h;                                 \
  for (const Block* b = heads()[pc >> 2]; b; b = b->next) {            \
    if (b != h && MATCHES(b, code)) {                                  \
      hint.store(b, std::memory_order_relaxed);                        \
      return b;                                                        \
    }                                                                  \
  }                                                                    \
  return nullptr;

const Block* find_sse(u32 pc, const u8* ls) { PS3RT_SPU_FIND(matches) }
#if defined(PS3RT_SPU_MATCH_AVX2)
__attribute__((target("avx2"))) const Block* find_avx2(u32 pc, const u8* ls) { PS3RT_SPU_FIND(matches_avx2) }
#endif
#undef PS3RT_SPU_FIND
}  // namespace

const Block* find_block(u32 pc, const u8* ls) {
#if defined(PS3RT_SPU_MATCH_AVX2)
  if (have_avx2()) return find_avx2(pc, ls);
#endif
  return find_sse(pc, ls);
}

bool translated_enabled() {
  static const bool on = [] {
    const char* e = std::getenv("PS3RT_SPU_INTERP");
    return !(e && e[0] == '1');
  }();
  return on;
}

}  // namespace ps3rt::spu
