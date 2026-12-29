// Small self-contained replacements for the FFmpeg infrastructure the ported ATRAC3+ decoder uses:
// bit reader, canonical VLC tables, float DSP helpers, error codes and a few libavutil macros.
// Everything here is new code (GPLv3, same as the rest of ps3recomp); the ported files that include it keep their FFmpeg headers.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#define AVERROR_INVALIDDATA (-1)
#define AVERROR_PATCHWELCOME (-2)

#define FFMAX(a, b) ((a) > (b) ? (a) : (b))
#define FFMIN(a, b) ((a) > (b) ? (b) : (a))
#define FFSWAP(type, a, b) \
  do {                     \
    type SWAP_tmp = b;     \
    b = a;                 \
    a = SWAP_tmp;          \
  } while (0)
#define FFABS(a) ((a) >= 0 ? (a) : (-(a)))
#define FF_ARRAY_ELEMS(a) (sizeof(a) / sizeof((a)[0]))

#define DECLARE_ALIGNED(n, t, v) alignas(n) t v
#define LOCAL_ALIGNED_32(t, v, ...) alignas(32) t v __VA_ARGS__
#define LOCAL_ALIGNED(a, t, v, ...) alignas(a) t v __VA_ARGS__

// The original logs through the codec context; this port only reports success or failure to the caller.
#define av_log(ctx, level, ...) ((void)(ctx))
#define AV_LOG_ERROR 0
#define avpriv_report_missing_feature(ctx, ...) ((void)(ctx))

namespace ps3rt::atrac3p::ff {

// Stand-in for AVCodecContext: the bitstream parser only reads the frame counter for a diagnostic.
struct AVCodecContext {
  int64_t frame_num = 0;
};

inline int sign_extend(int val, unsigned bits) {
  const unsigned shift = 32 - bits;
  return static_cast<int>(static_cast<unsigned>(val) << shift) >> shift;
}
inline unsigned av_zero_extend(unsigned val, unsigned bits) { return val & ((1U << bits) - 1); }
inline int av_log2(unsigned v) {
  int n = 0;
  while (v >>= 1) ++n;
  return n;
}

// MSB-first bit reader over a byte buffer. Reads past the end return zero bits and set `overrun`.
struct GetBitContext {
  const uint8_t* buffer = nullptr;
  size_t size_bytes = 0;
  size_t index = 0;  // bit position
  bool corrupt = false;  // read past the end or hit an unassigned VLC code
};

inline int init_get_bits8(GetBitContext* s, const uint8_t* buf, size_t size) {
  s->buffer = buf;
  s->size_bytes = size;
  s->index = 0;
  s->corrupt = false;
  return 0;
}
inline int64_t get_bits_left(const GetBitContext* s) { return static_cast<int64_t>(s->size_bytes * 8) - static_cast<int64_t>(s->index); }

// The next 32 bits (zero padded beyond the end), left aligned.
inline uint32_t show_bits32(const GetBitContext* s) {
  const size_t byte = s->index >> 3;
  uint64_t v = 0;
  if (byte + 5 <= s->size_bytes) {
    for (int j = 0; j < 5; ++j) v = (v << 8) | s->buffer[byte + j];
  } else {
    for (size_t j = 0; j < 5; ++j) v = (v << 8) | (byte + j < s->size_bytes ? s->buffer[byte + j] : 0);
  }
  return static_cast<uint32_t>(v >> (8 - (s->index & 7)));
}
inline void skip_bits(GetBitContext* s, int n) {
  s->index += static_cast<size_t>(n);
  if (s->index > s->size_bytes * 8) s->corrupt = true;
}
// n in 1..25 (the original has the same limit).
inline unsigned get_bits(GetBitContext* s, int n) {
  const unsigned v = show_bits32(s) >> (32 - n);
  skip_bits(s, n);
  return v;
}
inline unsigned get_bits1(GetBitContext* s) { return get_bits(s, 1); }
inline unsigned get_bitsz(GetBitContext* s, int n) { return n ? get_bits(s, n) : 0; }

// One flat lookup entry: the symbol and the code length, indexed by the next `bits` stream bits.
struct VLCElem {
  uint8_t sym;
  uint8_t len;  // 0 = unassigned code
};
struct VLC {
  const VLCElem* table = nullptr;
  int bits = 0;
};

inline int get_vlc2(GetBitContext* s, const VLCElem* table, int bits, int /*max_depth*/) {
  const VLCElem e = table[show_bits32(s) >> (32 - bits)];
  if (!e.len) {
    s->corrupt = true;
    skip_bits(s, bits);
    return 0;
  }
  skip_bits(s, e.len);
  return e.sym;
}

// vector_* helpers of AVFloatDSPContext.
struct AVFloatDSPContext {
  static void vector_fmul(float* dst, const float* a, const float* b, int len) {
    for (int i = 0; i < len; ++i) dst[i] = a[i] * b[i];
  }
  static void vector_fmul_reverse(float* dst, const float* a, const float* b, int len) {
    for (int i = 0; i < len; ++i) dst[i] = a[i] * b[len - 1 - i];
  }
  static void vector_fmul_scalar(float* dst, const float* src, float mul, int len) {
    for (int i = 0; i < len; ++i) dst[i] = src[i] * mul;
  }
  static void vector_fmac_scalar(float* dst, const float* src, float mul, int len) {
    for (int i = 0; i < len; ++i) dst[i] += src[i] * mul;
  }
};

}  // namespace ps3rt::atrac3p::ff
