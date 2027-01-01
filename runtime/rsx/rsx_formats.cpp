#include "rsx_formats.hpp"

#include <algorithm>
#include <cmath>

namespace ps3rt::rsx {

float half_to_float(u16 h) {
  const u32 s = (h >> 15) & 1, e = (h >> 10) & 0x1F, m = h & 0x3FF;
  float v;
  if (e == 0) v = std::ldexp(static_cast<float>(m), -24);
  else if (e == 31) v = m ? bits_to_float(0x7FC00000) : bits_to_float(0x7F800000);
  else v = std::ldexp(static_cast<float>(m | 0x400), static_cast<int>(e) - 25);
  return s ? -v : v;
}

u16 float_to_half(float f) {
  u32 b;
  std::memcpy(&b, &f, 4);
  const u32 sign = (b >> 16) & 0x8000;
  const int e = static_cast<int>((b >> 23) & 0xFF) - 127 + 15;
  u32 m = b & 0x7FFFFF;
  if (((b >> 23) & 0xFF) == 0xFF) return static_cast<u16>(sign | 0x7C00 | (m ? 0x200 : 0));
  if (e >= 31) return static_cast<u16>(sign | 0x7C00);
  if (e <= 0) {
    if (e < -10) return static_cast<u16>(sign);
    m |= 0x800000;
    const int shift = 14 - e;
    u32 r = m >> shift;
    if ((m >> (shift - 1)) & 1) ++r;
    return static_cast<u16>(sign | r);
  }
  u32 r = sign | (static_cast<u32>(e) << 10) | (m >> 13);
  if (m & 0x1000) ++r;  // round to nearest (ties up: sufficient for host -> guest write back)
  return static_cast<u16>(r);
}

TexFormatInfo tex_format_info(u32 f) {
  TexFormatInfo i;
  i.valid = true;
  switch (f) {
    case TEX_B8: i.block_bytes = 1; break;
    case TEX_A1R5G5B5: case TEX_A4R4G4B4: case TEX_R5G6B5: case TEX_G8B8: case TEX_R6G5B5: case TEX_X16: case TEX_R5G5B5A1:
    case TEX_HILO8: case TEX_HILO_S8: case TEX_D1R5G5B5: i.block_bytes = 2; break;
    case TEX_DEPTH16: case TEX_DEPTH16_FLOAT: i.block_bytes = 2; i.depth = true; break;
    case TEX_A8R8G8B8: case TEX_Y16_X16: case TEX_X32_F: case TEX_D8R8G8B8: case TEX_Y16_X16_F: i.block_bytes = 4; break;
    case TEX_DEPTH24_D8: case TEX_DEPTH24_D8_FLOAT: i.block_bytes = 4; i.depth = true; break;
    case TEX_W16Z16Y16X16_F: i.block_bytes = 8; break;
    case TEX_W32Z32Y32X32_F: i.block_bytes = 16; break;
    case TEX_DXT1: i.block_bytes = 8; i.block_texels = 4; i.compressed = true; break;
    case TEX_DXT23: case TEX_DXT45: i.block_bytes = 16; i.block_texels = 4; i.compressed = true; break;
    case TEX_B8R8_G8R8: case TEX_R8B8_R8G8: i.block_bytes = 4; i.block_texels = 2; break;
    default: i.valid = false; break;
  }
  return i;
}

namespace {
u32 ceil_log2(u32 v) {
  u32 n = 0;
  while ((1u << n) < v) ++n;
  return n;
}
}  // namespace

u32 morton_index(u32 x, u32 y, u32 z, u32 w, u32 h, u32 d) {
  const u32 lw = ceil_log2(w), lh = ceil_log2(h), ld = ceil_log2(d);
  const u32 top = std::max(lw, std::max(lh, ld));
  u32 out = 0, pos = 0;
  for (u32 b = 0; b < top; ++b) {
    if (b < lw) out |= ((x >> b) & 1u) << pos++;
    if (b < lh) out |= ((y >> b) & 1u) << pos++;
    if (b < ld) out |= ((z >> b) & 1u) << pos++;
  }
  return out;
}

std::vector<TexSubLayout> texture_layout(const TexDesc& d) {
  std::vector<TexSubLayout> r;
  const TexFormatInfo fi = tex_format_info(d.format);
  if (!fi.valid) return r;
  const u32 layers = d.cube ? 6 : 1;
  u32 off = 0;
  for (u32 layer = 0; layer < layers; ++layer) {
    u32 w = d.width, h = d.height, dp = d.depth;
    for (u32 lv = 0; lv < d.mips; ++lv) {
      TexSubLayout l;
      l.layer = layer;
      l.level = lv;
      l.offset = off;
      l.width = w;
      l.height = h;
      l.depth = dp;
      const u32 bw = (w + fi.block_texels - 1) / fi.block_texels;
      const u32 bh = fi.block_texels == 4 ? (h + 3) / 4 : h;
      l.pitch = d.linear && d.pitch ? d.pitch : bw * fi.block_bytes;
      l.bytes = l.pitch * bh * dp;
      r.push_back(l);
      off += l.bytes;
      w = std::max(w / 2, 1u);
      h = std::max(h / 2, 1u);
      dp = std::max(dp / 2, 1u);
    }
    if (!d.linear) off = (off + 127) & ~127u;
  }
  return r;
}

u32 texture_total_bytes(const TexDesc& d) {
  const auto l = texture_layout(d);
  return l.empty() ? 0 : l.back().offset + l.back().bytes;
}

void decode_remap(u32 reg, int out[4]) {
  // outputs in A,R,G,B order inside the register; the result is indexed R,G,B,A.
  static const int host_of_argb[4] = {3, 0, 1, 2};
  static const int out_index[4] = {1, 2, 3, 0};  // host channel i is guest output out_index[i]
  for (int i = 0; i < 4; ++i) {
    const int o = out_index[i];
    const u32 src = (reg >> (2 * o)) & 3, ctrl = (reg >> (8 + 2 * o)) & 3;
    out[i] = ctrl == 0 ? 4 : ctrl == 1 ? 5 : host_of_argb[src];
  }
}

// ---- DXT ----
namespace {
void rgb565(u16 c, int& r, int& g, int& b) {
  r = (c >> 11) & 31;
  g = (c >> 5) & 63;
  b = c & 31;
  r = (r << 3) | (r >> 2);
  g = (g << 2) | (g >> 4);
  b = (b << 3) | (b >> 2);
}
void dxt_colors(const u8* b, u8 pal[4][4], bool allow_alpha) {
  const u16 c0 = static_cast<u16>(b[0] | (b[1] << 8)), c1 = static_cast<u16>(b[2] | (b[3] << 8));
  int r0, g0, b0, r1, g1, b1;
  rgb565(c0, r0, g0, b0);
  rgb565(c1, r1, g1, b1);
  pal[0][0] = r0; pal[0][1] = g0; pal[0][2] = b0; pal[0][3] = 255;
  pal[1][0] = r1; pal[1][1] = g1; pal[1][2] = b1; pal[1][3] = 255;
  if (c0 > c1 || !allow_alpha) {
    pal[2][0] = (2 * r0 + r1) / 3; pal[2][1] = (2 * g0 + g1) / 3; pal[2][2] = (2 * b0 + b1) / 3; pal[2][3] = 255;
    pal[3][0] = (r0 + 2 * r1) / 3; pal[3][1] = (g0 + 2 * g1) / 3; pal[3][2] = (b0 + 2 * b1) / 3; pal[3][3] = 255;
  } else {
    pal[2][0] = (r0 + r1) / 2; pal[2][1] = (g0 + g1) / 2; pal[2][2] = (b0 + b1) / 2; pal[2][3] = 255;
    pal[3][0] = pal[3][1] = pal[3][2] = pal[3][3] = 0;
  }
}
void dxt_color_block(const u8* b, u8 out[16][4], bool allow_alpha) {
  u8 pal[4][4];
  dxt_colors(b, pal, allow_alpha);
  for (int y = 0; y < 4; ++y)
    for (int x = 0; x < 4; ++x) {
      const int idx = (b[4 + y] >> (2 * x)) & 3;
      std::memcpy(out[y * 4 + x], pal[idx], 4);
    }
}
}  // namespace

void decode_dxt1_block(const u8* b, u8 out[16][4]) { dxt_color_block(b, out, true); }
void decode_dxt3_block(const u8* b, u8 out[16][4]) {
  dxt_color_block(b + 8, out, false);
  for (int y = 0; y < 4; ++y) {
    const u16 row = static_cast<u16>(b[2 * y] | (b[2 * y + 1] << 8));
    for (int x = 0; x < 4; ++x) out[y * 4 + x][3] = static_cast<u8>(((row >> (4 * x)) & 15) * 17);
  }
}
void decode_dxt5_block(const u8* b, u8 out[16][4]) {
  dxt_color_block(b + 8, out, false);
  const int a0 = b[0], a1 = b[1];
  int pal[8];
  pal[0] = a0;
  pal[1] = a1;
  if (a0 > a1) {
    for (int i = 1; i < 7; ++i) pal[1 + i] = ((7 - i) * a0 + i * a1) / 7;
  } else {
    for (int i = 1; i < 5; ++i) pal[1 + i] = ((5 - i) * a0 + i * a1) / 5;
    pal[6] = 0;
    pal[7] = 255;
  }
  u64 bits = 0;
  for (int i = 0; i < 6; ++i) bits |= static_cast<u64>(b[2 + i]) << (8 * i);
  for (int i = 0; i < 16; ++i) out[i][3] = static_cast<u8>(pal[(bits >> (3 * i)) & 7]);
}

// ---- texel decoding ----
namespace {
inline u8 e5(u32 v) { return static_cast<u8>((v << 3) | (v >> 2)); }
inline u8 e6(u32 v) { return static_cast<u8>((v << 2) | (v >> 4)); }
inline u8 e4(u32 v) { return static_cast<u8>(v * 17); }
inline void px8(u8* o, u32 r, u32 g, u32 b, u32 a) { o[0] = static_cast<u8>(r); o[1] = static_cast<u8>(g); o[2] = static_cast<u8>(b); o[3] = static_cast<u8>(a); }
inline void pxf(float* o, float r, float g, float b, float a) { o[0] = r; o[1] = g; o[2] = b; o[3] = a; }
inline float be32f(const u8* p) { return bits_to_float(be32(p)); }
inline float snorm8(u8 v) { return std::max(-1.0f, static_cast<float>(static_cast<s8>(v)) / 127.0f); }
}  // namespace

bool decode_texture_level(const TexDesc& d, const TexSubLayout& l, const u8* src, DecodedImage& out, std::string& err) {
  const TexFormatInfo fi = tex_format_info(d.format);
  if (!fi.valid) {
    err = "unknown texture format 0x" + std::to_string(d.format);
    return false;
  }
  out.width = l.width;
  out.height = l.height;
  out.depth = l.depth;
  const u32 w = l.width, h = l.height, dp = l.depth;
  const u32 bw = (w + fi.block_texels - 1) / fi.block_texels, bh = fi.block_texels == 4 ? (h + 3) / 4 : h;
  // address of block (bx, by, bz) of this level
  // Compressed formats ignore the swizzle flag: their blocks are always in row order (a swizzled DXT texture has no row padding).
  // A block compressed volume (depth > 1, power of two width and height) is in the NVIDIA VTC layout: the blocks of 4 consecutive slices are
  // interleaved (block i of slice z of a group of 4 is at 4 * i + z); a last group of fewer than 4 slices interleaves just those.
  const bool vtc = fi.compressed && dp > 1 && !(w & (w - 1)) && !(h & (h - 1));
  auto blk = [&](u32 bx, u32 by, u32 bz) -> const u8* {
    if (vtc) {
      const size_t i = static_cast<size_t>(by) * bw + bx, plane = static_cast<size_t>(bw) * bh, full = (dp >> 2) * 4;
      const size_t block = bz < full ? (bz >> 2) * plane * 4 + i * 4 + (bz & 3) : full * plane + i * (dp - full) + (bz - full);
      return src + block * fi.block_bytes;
    }
    if (d.linear || fi.compressed) return src + (static_cast<size_t>(bz) * bh + by) * l.pitch + static_cast<size_t>(bx) * fi.block_bytes;
    return src + static_cast<size_t>(morton_index(bx, by, bz, bw, bh, dp)) * fi.block_bytes;
  };
  const u32 f = d.format;
  switch (f) {
    case TEX_DXT1: case TEX_DXT23: case TEX_DXT45: {
      out.kind = Canon::Rgba8;
      out.data.assign(static_cast<size_t>(w) * h * dp * 4, 0);
      for (u32 z = 0; z < dp; ++z)
        for (u32 by = 0; by < bh; ++by)
          for (u32 bx = 0; bx < bw; ++bx) {
            u8 px[16][4];
            const u8* b = blk(bx, by, z);
            if (f == TEX_DXT1) decode_dxt1_block(b, px);
            else if (f == TEX_DXT23) decode_dxt3_block(b, px);
            else decode_dxt5_block(b, px);
            for (u32 y = 0; y < 4 && by * 4 + y < h; ++y)
              for (u32 x = 0; x < 4 && bx * 4 + x < w; ++x)
                std::memcpy(&out.data[((static_cast<size_t>(z) * h + by * 4 + y) * w + bx * 4 + x) * 4], px[y * 4 + x], 4);
          }
      return true;
    }
    case TEX_DEPTH24_D8: case TEX_DEPTH16: case TEX_DEPTH16_FLOAT: case TEX_X32_F: {
      out.kind = Canon::R32f;
      out.data.resize(static_cast<size_t>(w) * h * dp * 4);
      float* o = reinterpret_cast<float*>(out.data.data());
      for (u32 z = 0; z < dp; ++z)
        for (u32 y = 0; y < h; ++y)
          for (u32 x = 0; x < w; ++x) {
            const u8* p = blk(x, y, z);
            float v;
            if (f == TEX_DEPTH24_D8) v = static_cast<float>(be32(p) >> 8) / 16777215.0f;
            else if (f == TEX_DEPTH16) v = static_cast<float>(be16(p)) / 65535.0f;
            else if (f == TEX_DEPTH16_FLOAT) v = half_to_float(be16(p));
            else v = be32f(p);
            o[(static_cast<size_t>(z) * h + y) * w + x] = v;
          }
      return true;
    }
    case TEX_W16Z16Y16X16_F: case TEX_W32Z32Y32X32_F: case TEX_X16: case TEX_Y16_X16: case TEX_Y16_X16_F: case TEX_HILO_S8: {
      out.kind = Canon::Rgba32f;
      out.data.resize(static_cast<size_t>(w) * h * dp * 16);
      float* o = reinterpret_cast<float*>(out.data.data());
      for (u32 z = 0; z < dp; ++z)
        for (u32 y = 0; y < h; ++y)
          for (u32 x = 0; x < w; ++x) {
            const u8* p = blk(x, y, z);
            float* q = o + ((static_cast<size_t>(z) * h + y) * w + x) * 4;
            switch (f) {
              case TEX_W16Z16Y16X16_F: pxf(q, half_to_float(be16(p)), half_to_float(be16(p + 2)), half_to_float(be16(p + 4)), half_to_float(be16(p + 6))); break;
              case TEX_W32Z32Y32X32_F: pxf(q, be32f(p), be32f(p + 4), be32f(p + 8), be32f(p + 12)); break;
              case TEX_X16: { const float v = be16(p) / 65535.0f; pxf(q, 1.0f, v, 1.0f, v); break; }  // A=X R=1 G=X B=1
              case TEX_Y16_X16: { const float r = be16(p) / 65535.0f, g = be16(p + 2) / 65535.0f; pxf(q, r, g, r, g); break; }  // A=G R=R G=G B=R
              case TEX_Y16_X16_F: { const float a = half_to_float(be16(p)), b = half_to_float(be16(p + 2)); pxf(q, b, a, b, a); break; }  // A=first R=second
              default: { const float a = snorm8(p[0]), b = snorm8(p[1]); pxf(q, b, a, b, a); break; }  // HILO_S8: A=b0 R=b1 G=b0 B=b1
            }
          }
      return true;
    }
    case TEX_DEPTH24_D8_FLOAT: err = "texture format DEPTH24_D8_FLOAT (0x91) is not implemented"; return false;
    case TEX_B8R8_G8R8: err = "texture format COMPRESSED_B8R8_G8R8 (0x8D) is not implemented"; return false;
    case TEX_R8B8_R8G8: err = "texture format COMPRESSED_R8B8_R8G8 (0x8E) is not implemented"; return false;
    default: break;
  }
  out.kind = Canon::Rgba8;
  out.data.resize(static_cast<size_t>(w) * h * dp * 4);
  for (u32 z = 0; z < dp; ++z)
    for (u32 y = 0; y < h; ++y)
      for (u32 x = 0; x < w; ++x) {
        const u8* p = blk(x, y, z);
        u8* o = &out.data[((static_cast<size_t>(z) * h + y) * w + x) * 4];
        switch (f) {
          case TEX_B8: px8(o, p[0], p[0], p[0], 255); break;
          case TEX_A1R5G5B5: { const u32 v = be16(p); px8(o, e5((v >> 10) & 31), e5((v >> 5) & 31), e5(v & 31), (v >> 15) ? 255 : 0); break; }
          case TEX_D1R5G5B5: { const u32 v = be16(p); px8(o, e5((v >> 10) & 31), e5((v >> 5) & 31), e5(v & 31), 255); break; }
          case TEX_R5G5B5A1: { const u32 v = be16(p); px8(o, e5((v >> 11) & 31), e5((v >> 6) & 31), e5((v >> 1) & 31), (v & 1) ? 255 : 0); break; }
          case TEX_A4R4G4B4: { const u32 v = be16(p); px8(o, e4((v >> 8) & 15), e4((v >> 4) & 15), e4(v & 15), e4((v >> 12) & 15)); break; }
          case TEX_R5G6B5: { const u32 v = be16(p); px8(o, e5((v >> 11) & 31), e6((v >> 5) & 63), e5(v & 31), 255); break; }
          case TEX_R6G5B5: { const u32 v = be16(p); px8(o, e6((v >> 10) & 63), e5((v >> 5) & 31), e5(v & 31), 255); break; }
          case TEX_A8R8G8B8: px8(o, p[1], p[2], p[3], p[0]); break;
          case TEX_D8R8G8B8: px8(o, p[1], p[2], p[3], 255); break;
          case TEX_G8B8: px8(o, p[0], p[1], p[0], p[1]); break;  // A=b1 R=b0 G=b1 B=b0
          case TEX_HILO8: px8(o, p[1], p[0], p[1], p[0]); break;  // A=b0 R=b1 G=b0 B=b1
          default: err = "texture format 0x" + std::to_string(f) + " is not implemented"; return false;
        }
      }
  return true;
}

// ---- surfaces ----
u32 surface_color_bytes(u32 f) {
  switch (f) {
    case SURF_X1R5G5B5_Z1R5G5B5: case SURF_X1R5G5B5_O1R5G5B5: case SURF_R5G6B5: case SURF_G8B8: return 2;
    case SURF_X8R8G8B8_Z8R8G8B8: case SURF_X8R8G8B8_O8R8G8B8: case SURF_A8R8G8B8: case SURF_X8B8G8R8_Z8B8G8R8:
    case SURF_X8B8G8R8_O8B8G8R8: case SURF_A8B8G8R8: case SURF_F_X32: return 4;
    case SURF_B8: return 1;
    case SURF_F_W16Z16Y16X16: return 8;
    case SURF_F_W32Z32Y32X32: return 16;
    default: return 0;
  }
}
bool surface_color_is_float(u32 f) { return f == SURF_F_W16Z16Y16X16 || f == SURF_F_W32Z32Y32X32 || f == SURF_F_X32; }

void surface_pack_pixel(u32 f, const u8 c[4], u8* d) {
  switch (f) {
    case SURF_X1R5G5B5_Z1R5G5B5: case SURF_X1R5G5B5_O1R5G5B5:
      put_be16(d, ((f == SURF_X1R5G5B5_O1R5G5B5 ? 1u : 0u) << 15) | ((c[0] >> 3) << 10) | ((c[1] >> 3) << 5) | (c[2] >> 3)); break;
    case SURF_R5G6B5: put_be16(d, ((c[0] >> 3) << 11) | ((c[1] >> 2) << 5) | (c[2] >> 3)); break;
    case SURF_X8R8G8B8_Z8R8G8B8: d[0] = 0; d[1] = c[0]; d[2] = c[1]; d[3] = c[2]; break;
    case SURF_X8R8G8B8_O8R8G8B8: d[0] = 255; d[1] = c[0]; d[2] = c[1]; d[3] = c[2]; break;
    case SURF_A8R8G8B8: d[0] = c[3]; d[1] = c[0]; d[2] = c[1]; d[3] = c[2]; break;
    case SURF_X8B8G8R8_Z8B8G8R8: d[0] = 0; d[1] = c[2]; d[2] = c[1]; d[3] = c[0]; break;
    case SURF_X8B8G8R8_O8B8G8R8: d[0] = 255; d[1] = c[2]; d[2] = c[1]; d[3] = c[0]; break;
    case SURF_A8B8G8R8: d[0] = c[3]; d[1] = c[2]; d[2] = c[1]; d[3] = c[0]; break;
    case SURF_B8: d[0] = c[2]; break;
    default: break;
  }
}

void surface_unpack_pixel(u32 f, const u8* s, u8 c[4]) {
  switch (f) {
    case SURF_X1R5G5B5_Z1R5G5B5: case SURF_X1R5G5B5_O1R5G5B5: {
      const u32 v = be16(s); px8(c, e5((v >> 10) & 31), e5((v >> 5) & 31), e5(v & 31), 255); break; }
    case SURF_R5G6B5: { const u32 v = be16(s); px8(c, e5((v >> 11) & 31), e6((v >> 5) & 63), e5(v & 31), 255); break; }
    case SURF_X8R8G8B8_Z8R8G8B8: case SURF_X8R8G8B8_O8R8G8B8: px8(c, s[1], s[2], s[3], 255); break;
    case SURF_A8R8G8B8: px8(c, s[1], s[2], s[3], s[0]); break;
    case SURF_X8B8G8R8_Z8B8G8R8: case SURF_X8B8G8R8_O8B8G8R8: px8(c, s[3], s[2], s[1], 255); break;
    case SURF_A8B8G8R8: px8(c, s[3], s[2], s[1], s[0]); break;
    case SURF_B8: px8(c, 0, 0, s[0], 255); break;
    default: px8(c, 0, 0, 0, 255); break;
  }
}

void surface_pack_run(u32 f, const u8* c, u8* d, u32 n) {
  switch (f) {
    case SURF_X8R8G8B8_Z8R8G8B8: for (u32 i = 0; i < n; ++i, c += 4, d += 4) { d[0] = 0; d[1] = c[0]; d[2] = c[1]; d[3] = c[2]; } break;
    case SURF_X8R8G8B8_O8R8G8B8: for (u32 i = 0; i < n; ++i, c += 4, d += 4) { d[0] = 255; d[1] = c[0]; d[2] = c[1]; d[3] = c[2]; } break;
    case SURF_A8R8G8B8: for (u32 i = 0; i < n; ++i, c += 4, d += 4) { d[0] = c[3]; d[1] = c[0]; d[2] = c[1]; d[3] = c[2]; } break;
    case SURF_X8B8G8R8_Z8B8G8R8: for (u32 i = 0; i < n; ++i, c += 4, d += 4) { d[0] = 0; d[1] = c[2]; d[2] = c[1]; d[3] = c[0]; } break;
    case SURF_X8B8G8R8_O8B8G8R8: for (u32 i = 0; i < n; ++i, c += 4, d += 4) { d[0] = 255; d[1] = c[2]; d[2] = c[1]; d[3] = c[0]; } break;
    case SURF_A8B8G8R8: for (u32 i = 0; i < n; ++i, c += 4, d += 4) { d[0] = c[3]; d[1] = c[2]; d[2] = c[1]; d[3] = c[0]; } break;
    case SURF_B8: for (u32 i = 0; i < n; ++i, c += 4, ++d) d[0] = c[2]; break;
    default: for (u32 i = 0; i < n; ++i) surface_pack_pixel(f, c + 4 * i, d + i * surface_color_bytes(f)); break;
  }
}

void surface_unpack_run(u32 f, const u8* s, u8* c, u32 n) {
  switch (f) {
    case SURF_X8R8G8B8_Z8R8G8B8: case SURF_X8R8G8B8_O8R8G8B8: for (u32 i = 0; i < n; ++i, s += 4, c += 4) px8(c, s[1], s[2], s[3], 255); break;
    case SURF_A8R8G8B8: for (u32 i = 0; i < n; ++i, s += 4, c += 4) px8(c, s[1], s[2], s[3], s[0]); break;
    case SURF_X8B8G8R8_Z8B8G8R8: case SURF_X8B8G8R8_O8B8G8R8: for (u32 i = 0; i < n; ++i, s += 4, c += 4) px8(c, s[3], s[2], s[1], 255); break;
    case SURF_A8B8G8R8: for (u32 i = 0; i < n; ++i, s += 4, c += 4) px8(c, s[3], s[2], s[1], s[0]); break;
    case SURF_B8: for (u32 i = 0; i < n; ++i, ++s, c += 4) px8(c, 0, 0, s[0], 255); break;
    default: for (u32 i = 0; i < n; ++i) surface_unpack_pixel(f, s + i * surface_color_bytes(f), c + 4 * i); break;
  }
}

u32 surface_pixel_offset(bool swizzled, u32 x, u32 y, u32 w, u32 h, u32 pitch, u32 bpp) {
  if (!swizzled) return y * pitch + x * bpp;
  return morton_index(x, y, 0, w, h, 1) * bpp;
}

// ---- vertex attributes ----
u32 vertex_attrib_bytes(u32 type, u32 size) {
  if (size < 1 || size > 4) return 0;
  switch (type) {
    case VTX_S1: case VTX_S32K: return 2 * size;
    case VTX_F: return 4 * size;
    case VTX_SF: return 2 * size;
    case VTX_UB: case VTX_UB256: return size;
    case VTX_CMP: return 4;
    default: return 0;
  }
}

bool decode_vertex_attrib(u32 type, u32 size, const u8* s, float o[4]) {
  if (!vertex_attrib_bytes(type, size)) return false;
  o[0] = o[1] = o[2] = 0.0f;
  o[3] = 1.0f;
  if (type == VTX_CMP) {
    const u32 v = be32(s);
    auto sext = [](u32 x, int bits) { return static_cast<int>(x << (32 - bits)) >> (32 - bits); };
    o[0] = std::max(-1.0f, sext(v & 0x7FF, 11) / 1023.0f);
    o[1] = std::max(-1.0f, sext((v >> 11) & 0x7FF, 11) / 1023.0f);
    o[2] = std::max(-1.0f, sext(v >> 22, 10) / 511.0f);
    return true;
  }
  for (u32 i = 0; i < size; ++i) {
    switch (type) {
      case VTX_F: o[i] = be32f(s + 4 * i); break;
      case VTX_SF: o[i] = half_to_float(be16(s + 2 * i)); break;
      case VTX_S1: o[i] = std::max(-1.0f, static_cast<s16>(be16(s + 2 * i)) / 32767.0f); break;
      case VTX_S32K: o[i] = static_cast<float>(static_cast<s16>(be16(s + 2 * i))); break;
      case VTX_UB: o[i] = s[i] / 255.0f; break;
      case VTX_UB256: o[i] = static_cast<float>(s[i]); break;
    }
  }
  return true;
}

bool blend_factor_valid(u32 g) {
  switch (g) {
    case 0: case 1: case 0x300: case 0x301: case 0x302: case 0x303: case 0x304: case 0x305: case 0x306: case 0x307: case 0x308:
    case 0x8001: case 0x8002: case 0x8003: case 0x8004: return true;
    default: return false;
  }
}
bool blend_equation_valid(u32 g) {
  switch (g) {
    case 0x8006: case 0x8007: case 0x8008: case 0x800A: case 0x800B: case 0xF005: case 0xF006: case 0xF007: return true;
    default: return false;
  }
}
bool compare_func_valid(u32 g) { return g >= 0x200 && g <= 0x207; }
bool stencil_op_valid(u32 g) {
  switch (g) {
    case 0x1E00: case 0x1E01: case 0x1E02: case 0x1E03: case 0x150A: case 0x8507: case 0x8508: case 0: return true;
    default: return false;
  }
}
bool logic_op_valid(u32 g) { return g >= 0x1500 && g <= 0x150F; }

}  // namespace ps3rt::rsx
