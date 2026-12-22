// Minimal test macros: CHECK reports and counts failures, main returns non-zero when any failed.
#pragma once
#include <cstdio>
#include <cstdlib>

inline int& ps3rt_test_failures() {
  static int n = 0;
  return n;
}
#define CHECK(cond)                                                                 \
  do {                                                                              \
    if (!(cond)) {                                                                  \
      std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
      ++ps3rt_test_failures();                                                      \
    }                                                                               \
  } while (0)
#define CHECK_EQ(a, b)                                                                                       \
  do {                                                                                                       \
    const auto va_ = (a);                                                                                    \
    const auto vb_ = (b);                                                                                    \
    if (!(va_ == vb_)) {                                                                                     \
      std::fprintf(stderr, "%s:%d: CHECK_EQ failed: %s (=0x%llx) vs %s (=0x%llx)\n", __FILE__, __LINE__, #a, \
                   static_cast<unsigned long long>(va_), #b, static_cast<unsigned long long>(vb_));          \
      ++ps3rt_test_failures();                                                                               \
    }                                                                                                        \
  } while (0)
#define TEST_RESULT() (ps3rt_test_failures() ? (std::fprintf(stderr, "FAILED: %d\n", ps3rt_test_failures()), 1) : (std::puts("ok"), 0))
