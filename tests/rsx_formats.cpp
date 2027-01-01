// Format helpers with hand computed expectations: Morton addresses, texel decoders, vertex attributes, remap, state tables.
#include <cmath>
#include <cstring>

#include "../runtime/tests/check.hpp"
#include "png_writer.hpp"
#include "rsx_formats.hpp"

using namespace ps3rt;
using namespace ps3rt::rsx;

// Independent PNG reader for stored-deflate files: checks signature, chunk CRCs, zlib header, block structure, Adler-32 and the filter bytes.
static u32 crc32_bitwise(const u8* p, size_t n) {
  u32 c = 0xFFFFFFFFu;
  for (size_t i = 0; i < n; ++i) {
    c ^= p[i];
    for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
  }
  return ~c;
}
static u32 be(const u8* p) { return (u32(p[0]) << 24) | (u32(p[1]) << 16) | (u32(p[2]) << 8) | p[3]; }
static bool png_decode(const std::vector<u8>& f, u32& w, u32& h, std::vector<u8>& rgba) {
  static const u8 sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  if (f.size() < 8 || std::memcmp(f.data(), sig, 8)) return false;
  size_t pos = 8;
  std::vector<u8> idat;
  bool have_end = false;
  while (pos + 12 <= f.size()) {
    const u32 len = be(&f[pos]);
    if (pos + 12 + len > f.size()) return false;
    if (be(&f[pos + 8 + len]) != crc32_bitwise(&f[pos + 4], 4 + len)) return false;
    const char* type = reinterpret_cast<const char*>(&f[pos + 4]);
    if (!std::memcmp(type, "IHDR", 4)) {
      if (len != 13 || f[pos + 16] != 8 || f[pos + 17] != 6 || f[pos + 18] != 0 || f[pos + 19] != 0 || f[pos + 20] != 0) return false;
      w = be(&f[pos + 8]);
      h = be(&f[pos + 12]);
    } else if (!std::memcmp(type, "IDAT", 4)) {
      idat.insert(idat.end(), f.begin() + pos + 8, f.begin() + pos + 8 + len);
    } else if (!std::memcmp(type, "IEND", 4)) {
      have_end = len == 0 && pos + 12 == f.size();
    }
    pos += 12 + len;
  }
  if (!have_end || idat.size() < 6 || (idat[0] & 0x0F) != 8 || ((u32(idat[0]) << 8 | idat[1]) % 31) != 0) return false;
  std::vector<u8> raw;
  size_t q = 2;
  for (;;) {  // stored blocks only
    if (q + 5 > idat.size() - 4) return false;
    const bool last = idat[q] & 1;
    if ((idat[q] >> 1 & 3) != 0) return false;
    const u32 n = idat[q + 1] | (u32(idat[q + 2]) << 8);
    if ((idat[q + 3] | (u32(idat[q + 4]) << 8)) != (~n & 0xFFFF)) return false;
    q += 5;
    if (q + n > idat.size() - 4) return false;
    raw.insert(raw.end(), idat.begin() + q, idat.begin() + q + n);
    q += n;
    if (last) break;
  }
  if (q + 4 != idat.size()) return false;
  u32 a = 1, b = 0;
  for (u8 c : raw) { a = (a + c) % 65521; b = (b + a) % 65521; }
  if (be(&idat[q]) != ((b << 16) | a)) return false;
  if (raw.size() != size_t(h) * (1 + size_t(w) * 4)) return false;
  rgba.clear();
  for (u32 y = 0; y < h; ++y) {
    const u8* row = &raw[size_t(y) * (1 + size_t(w) * 4)];
    if (row[0] != 0) return false;  // filter type None
    rgba.insert(rgba.end(), row + 1, row + 1 + size_t(w) * 4);
  }
  return true;
}

static bool near(float a, float b) { return std::fabs(a - b) < 1e-5f; }

int main() {
  // ---- Morton order: x takes the even bits, y the odd ones ----
  CHECK_EQ(morton_index(0, 0, 0, 4, 4, 1), 0u);
  CHECK_EQ(morton_index(1, 0, 0, 4, 4, 1), 1u);
  CHECK_EQ(morton_index(0, 1, 0, 4, 4, 1), 2u);
  CHECK_EQ(morton_index(1, 1, 0, 4, 4, 1), 3u);
  CHECK_EQ(morton_index(2, 0, 0, 4, 4, 1), 4u);
  CHECK_EQ(morton_index(2, 1, 0, 4, 4, 1), 6u);   // x1 -> bit2, y0 -> bit1
  CHECK_EQ(morton_index(3, 3, 0, 4, 4, 1), 15u);
  // 8 x 2: the extra x bit is appended above the interleaved bits: (5,1) = x0 y0 x1 x2 -> 1 + 2 + 0 + 8
  CHECK_EQ(morton_index(5, 1, 0, 8, 2, 1), 11u);
  CHECK_EQ(morton_index(7, 1, 0, 8, 2, 1), 15u);
  // 2 x 8: the extra y bits follow: (1,5): x0=1 (bit0), y0=1 (bit1), y1=0, y2=1 (bit3)
  CHECK_EQ(morton_index(1, 5, 0, 2, 8, 1), 11u);
  // 3D 2x2x2: x, y, z bits in order
  CHECK_EQ(morton_index(1, 1, 1, 2, 2, 2), 7u);
  CHECK_EQ(morton_index(0, 0, 1, 2, 2, 2), 4u);
  // surface pixel offset
  CHECK_EQ(surface_pixel_offset(false, 3, 2, 8, 8, 64, 4), 2u * 64 + 12);
  CHECK_EQ(surface_pixel_offset(true, 2, 1, 4, 4, 0, 4), 6u * 4);

  // ---- layouts ----
  {
    TexDesc d;
    d.format = TEX_A8R8G8B8; d.width = 4; d.height = 4; d.mips = 3; d.linear = false;
    const auto l = texture_layout(d);
    CHECK_EQ(l.size(), 3u);
    CHECK_EQ(l[0].offset, 0u); CHECK_EQ(l[0].bytes, 64u);
    CHECK_EQ(l[1].offset, 64u); CHECK_EQ(l[1].bytes, 16u); CHECK_EQ(l[1].width, 2u);
    CHECK_EQ(l[2].offset, 80u); CHECK_EQ(l[2].bytes, 4u);
    d.cube = true;
    const auto c = texture_layout(d);
    CHECK_EQ(c.size(), 18u);
    CHECK_EQ(c[3].offset, 128u);  // second face starts on a 128 byte boundary (84 -> 128)
    d.cube = false; d.linear = true; d.pitch = 32; d.mips = 1;
    CHECK_EQ(texture_layout(d)[0].bytes, 32u * 4);
    TexDesc x;
    x.format = TEX_DXT1; x.width = 8; x.height = 8; x.mips = 2;
    const auto xl = texture_layout(x);
    CHECK_EQ(xl[0].bytes, 4u * 8);  // 2x2 blocks of 8 bytes
    CHECK_EQ(xl[1].bytes, 8u);      // 1 block
    CHECK_EQ(texture_total_bytes(x), 40u);
  }

  // ---- texel decoders ----
  auto decode = [](u32 fmt, bool linear, u32 w, u32 h, const u8* data, DecodedImage& out) {
    TexDesc d;
    d.format = fmt; d.width = w; d.height = h; d.linear = linear;
    d.pitch = 0;
    const auto l = texture_layout(d);
    std::string err;
    return decode_texture_level(d, l[0], data, out, err);
  };
  {
    DecodedImage im;
    const u8 argb[4] = {0x80, 0x11, 0x22, 0x33};  // memory order A R G B
    CHECK(decode(TEX_A8R8G8B8, true, 1, 1, argb, im));
    CHECK(im.kind == Canon::Rgba8);
    CHECK_EQ(im.data[0], 0x11u); CHECK_EQ(im.data[1], 0x22u); CHECK_EQ(im.data[2], 0x33u); CHECK_EQ(im.data[3], 0x80u);
    const u8 r565[2] = {0xF8, 0x1F};  // 0xF81F: R=31, G=0, B=31
    CHECK(decode(TEX_R5G6B5, true, 1, 1, r565, im));
    CHECK_EQ(im.data[0], 255u); CHECK_EQ(im.data[1], 0u); CHECK_EQ(im.data[2], 255u); CHECK_EQ(im.data[3], 255u);
    const u8 a4[2] = {0x8F, 0x40};  // A=8 R=F G=4 B=0
    CHECK(decode(TEX_A4R4G4B4, true, 1, 1, a4, im));
    CHECK_EQ(im.data[0], 255u); CHECK_EQ(im.data[1], 0x44u); CHECK_EQ(im.data[2], 0u); CHECK_EQ(im.data[3], 0x88u);
    const u8 a1[2] = {0x83, 0xE0};  // 1 00000 11111 00000 -> A=1 R=0 G=31 B=0... bits: 1|00000|11111|00000
    CHECK(decode(TEX_A1R5G5B5, true, 1, 1, a1, im));
    CHECK_EQ(im.data[0], 0u); CHECK_EQ(im.data[1], 255u); CHECK_EQ(im.data[2], 0u); CHECK_EQ(im.data[3], 255u);
    const u8 b8[1] = {0x7F};
    CHECK(decode(TEX_B8, true, 1, 1, b8, im));  // A=1, R=G=B=value
    CHECK_EQ(im.data[0], 0x7Fu); CHECK_EQ(im.data[1], 0x7Fu); CHECK_EQ(im.data[2], 0x7Fu); CHECK_EQ(im.data[3], 255u);
    const u8 g8b8[2] = {0x10, 0x20};  // A=b1 R=b0 G=b1 B=b0
    CHECK(decode(TEX_G8B8, true, 1, 1, g8b8, im));
    CHECK_EQ(im.data[0], 0x10u); CHECK_EQ(im.data[1], 0x20u); CHECK_EQ(im.data[2], 0x10u); CHECK_EQ(im.data[3], 0x20u);
    const u8 d24[4] = {0xFF, 0xFF, 0xFF, 0x05};  // depth 0xFFFFFF stencil 5
    CHECK(decode(TEX_DEPTH24_D8, true, 1, 1, d24, im));
    CHECK(im.kind == Canon::R32f);
    float f;
    std::memcpy(&f, im.data.data(), 4);
    CHECK(near(f, 1.0f));
    const u8 d16[2] = {0x80, 0x00};
    CHECK(decode(TEX_DEPTH16, true, 1, 1, d16, im));
    std::memcpy(&f, im.data.data(), 4);
    CHECK(near(f, 32768.0f / 65535.0f));
    const u8 w16[8] = {0x3C, 0x00, 0x40, 0x00, 0xBC, 0x00, 0x38, 0x00};  // 1.0 2.0 -1.0 0.5
    CHECK(decode(TEX_W16Z16Y16X16_F, true, 1, 1, w16, im));
    CHECK(im.kind == Canon::Rgba32f);
    float q[4];
    std::memcpy(q, im.data.data(), 16);
    CHECK(near(q[0], 1.0f)); CHECK(near(q[1], 2.0f)); CHECK(near(q[2], -1.0f)); CHECK(near(q[3], 0.5f));
    const u8 w32[16] = {0x3F, 0x80, 0, 0, 0x40, 0, 0, 0, 0xC0, 0x40, 0, 0, 0x3F, 0, 0, 0};  // 1 2 -3 0.5
    CHECK(decode(TEX_W32Z32Y32X32_F, true, 1, 1, w32, im));
    std::memcpy(q, im.data.data(), 16);
    CHECK(near(q[0], 1.0f)); CHECK(near(q[1], 2.0f)); CHECK(near(q[2], -3.0f)); CHECK(near(q[3], 0.5f));
    const u8 x16[2] = {0xFF, 0xFF};  // A=X R=1 G=X B=1
    CHECK(decode(TEX_X16, true, 1, 1, x16, im));
    std::memcpy(q, im.data.data(), 16);
    CHECK(near(q[0], 1.0f)); CHECK(near(q[1], 1.0f)); CHECK(near(q[3], 1.0f));
  }
  // swizzled A8R8G8B8 2x2: texel (x,y) lives at morton index x + 2*y
  {
    u8 data[16];
    for (int i = 0; i < 4; ++i) { data[i * 4] = 0xFF; data[i * 4 + 1] = static_cast<u8>(10 + i); data[i * 4 + 2] = 0; data[i * 4 + 3] = 0; }
    DecodedImage im;
    CHECK(decode(TEX_A8R8G8B8, false, 2, 2, data, im));
    CHECK_EQ(im.data[(0 * 2 + 1) * 4], 11u);  // (x=1,y=0) -> index 1
    CHECK_EQ(im.data[(1 * 2 + 0) * 4], 12u);  // (x=0,y=1) -> index 2
    CHECK_EQ(im.data[(1 * 2 + 1) * 4], 13u);
  }
  // swizzled 4x4 texel (2,1) = element 6
  {
    u8 data[64] = {};
    data[6 * 4 + 1] = 0x99;  // R of element 6
    DecodedImage im;
    CHECK(decode(TEX_A8R8G8B8, false, 4, 4, data, im));
    CHECK_EQ(im.data[(1 * 4 + 2) * 4], 0x99u);
  }
  // linear with row padding
  {
    TexDesc d;
    d.format = TEX_A8R8G8B8; d.width = 2; d.height = 2; d.linear = true; d.pitch = 16;
    u8 data[32] = {};
    data[16 + 4 + 1] = 0x42;  // row 1, texel 1: R
    const auto l = texture_layout(d);
    DecodedImage im;
    std::string err;
    CHECK(decode_texture_level(d, l[0], data, im, err));
    CHECK_EQ(im.data[(1 * 2 + 1) * 4], 0x42u);
  }
  // ---- DXT ----
  {
    // block: c0 = red (0xF800), c1 = blue (0x001F), indices row0 = 0,1,2,3
    const u8 dxt1[8] = {0x00, 0xF8, 0x1F, 0x00, 0xE4, 0x00, 0x00, 0x00};  // 0xE4 = 11 10 01 00 -> pixels 0..3 = 0,1,2,3
    u8 px[16][4];
    decode_dxt1_block(dxt1, px);
    CHECK_EQ(px[0][0], 255u); CHECK_EQ(px[0][1], 0u); CHECK_EQ(px[0][2], 0u); CHECK_EQ(px[0][3], 255u);
    CHECK_EQ(px[1][0], 0u); CHECK_EQ(px[1][2], 255u);
    CHECK_EQ(px[2][0], 170u); CHECK_EQ(px[2][2], 85u);  // (2*255+0)/3, (0+255)/3
    CHECK_EQ(px[3][0], 85u); CHECK_EQ(px[3][2], 170u);
    // c0 <= c1 selects the three colour mode: index 3 is transparent black, index 2 the average
    const u8 dxt1b[8] = {0x1F, 0x00, 0x00, 0xF8, 0xE4, 0x00, 0x00, 0x00};
    decode_dxt1_block(dxt1b, px);
    CHECK_EQ(px[2][0], 127u); CHECK_EQ(px[2][2], 127u);
    CHECK_EQ(px[3][3], 0u);
    // DXT3: explicit 4 bit alpha, row 0 = 0x3210 -> pixels alpha 0,17,34,51
    u8 dxt3[16] = {0x10, 0x32, 0, 0, 0, 0, 0, 0, 0x00, 0xF8, 0x00, 0xF8, 0, 0, 0, 0};
    decode_dxt3_block(dxt3, px);
    CHECK_EQ(px[0][3], 0u); CHECK_EQ(px[1][3], 17u); CHECK_EQ(px[2][3], 34u); CHECK_EQ(px[3][3], 51u);
    CHECK_EQ(px[0][0], 255u);
    // DXT5: a0=255 a1=0: palette 255 0 218 182 145 109 72 36; 3 bit indices of pixels 0..7 = 0,1,2,3,4,5,6,7
    // bits (LSB first): idx0=000 idx1=001 idx2=010 idx3=011 idx4=100 idx5=101 idx6=110 idx7=111 -> 0b111_110_101_100_011_010_001_000 = 0xFAC688
    u8 dxt5[16] = {255, 0, 0x88, 0xC6, 0xFA, 0, 0, 0, 0x00, 0xF8, 0x00, 0xF8, 0, 0, 0, 0};
    decode_dxt5_block(dxt5, px);
    const int expect[8] = {255, 0, 218, 182, 145, 109, 72, 36};
    for (int i = 0; i < 8; ++i) CHECK_EQ(px[i][3], static_cast<u32>(expect[i]));
    // DXT5 with a0 <= a1: 6 interpolated values plus 0 and 255
    dxt5[0] = 0; dxt5[1] = 255;
    decode_dxt5_block(dxt5, px);
    CHECK_EQ(px[0][3], 0u); CHECK_EQ(px[1][3], 255u); CHECK_EQ(px[2][3], 51u); CHECK_EQ(px[6][3], 0u); CHECK_EQ(px[7][3], 255u);
    // whole level: 8x4 DXT1 texture (2 blocks) linear, the second block sets pixel (4,0) = block pixel 0
    u8 two[16];
    std::memcpy(two, dxt1, 8);
    std::memcpy(two + 8, dxt1b, 8);
    TexDesc d;
    d.format = TEX_DXT1; d.width = 8; d.height = 4; d.linear = true; d.pitch = 16;
    const auto l = texture_layout(d);
    DecodedImage im;
    std::string err;
    CHECK(decode_texture_level(d, l[0], two, im, err));
    CHECK_EQ(im.data[(0 * 8 + 0) * 4], 255u);           // block 0 pixel 0: red
    CHECK_EQ(im.data[(0 * 8 + 4) * 4 + 2], 255u);       // block 1 pixel 0: c0 = 0x001F blue
    // A swizzled DXT texture is NOT Morton ordered (compressed formats ignore the swizzle flag): 16x8 = 4x2 blocks in row order,
    // block 2 (third in memory) belongs to column 2 of row 0, where a Morton layout would put block index 4. Each block is solid:
    // c0 = c1 = pure blue with the block number in the low blue bits (n << 0 of the 5 bit field).
    u8 eight[8 * 8] = {};
    for (int n = 0; n < 8; ++n) {
      eight[n * 8 + 0] = static_cast<u8>(n * 4);  // c0 low byte = blue field n*4 (green/red zero)
      eight[n * 8 + 2] = static_cast<u8>(n * 4);  // c1 = c0: all four palette entries equal
    }
    TexDesc sw;
    sw.format = TEX_DXT1; sw.width = 16; sw.height = 8; sw.linear = false;
    const auto ls = texture_layout(sw);
    DecodedImage ims;
    CHECK(decode_texture_level(sw, ls[0], eight, ims, err));
    auto blue = [&](u32 x, u32 y) { return static_cast<u32>(ims.data[(y * 16 + x) * 4 + 2]); };
    auto blue_expect = [](u32 n) { const u32 v = n * 4; return (v << 3) | (v >> 2); };
    CHECK_EQ(blue(8, 0), blue_expect(2));    // column 2, row 0 = memory block 2
    CHECK_EQ(blue(12, 0), blue_expect(3));
    CHECK_EQ(blue(0, 4), blue_expect(4));    // row 1 starts at memory block 4
    CHECK_EQ(blue(12, 4), blue_expect(7));

    // A compressed volume is in the NVIDIA VTC layout (4 slices interleaved block by block): 8x4x4 = 2 blocks per slice, memory order
    // is block 0 of slices 0..3, then block 1 of slices 0..3. Block memory index n has blue field n.
    u8 vtc[8 * 8] = {};
    for (int n = 0; n < 8; ++n) {
      vtc[n * 8 + 0] = static_cast<u8>(n);
      vtc[n * 8 + 2] = static_cast<u8>(n);
    }
    TexDesc vd;
    vd.format = TEX_DXT1; vd.dim = 3; vd.width = 8; vd.height = 4; vd.depth = 4; vd.linear = false;
    const auto lv = texture_layout(vd);
    DecodedImage imv;
    CHECK(decode_texture_level(vd, lv[0], vtc, imv, err));
    auto vblue = [&](u32 x, u32 z) { return static_cast<u32>(imv.data[((z * 4 + 0) * 8 + x) * 4 + 2]); };
    auto vexpect = [](u32 n) { return (n << 3) | (n >> 2); };
    CHECK_EQ(vblue(0, 0), vexpect(0));  // block 0, slice 0
    CHECK_EQ(vblue(0, 3), vexpect(3));  // block 0, slice 3
    CHECK_EQ(vblue(4, 0), vexpect(4));  // block 1, slice 0
    CHECK_EQ(vblue(4, 2), vexpect(6));  // block 1, slice 2
  }

  // ---- vertex attributes ----
  {
    float o[4];
    const u8 f1[4] = {0x3F, 0x80, 0x00, 0x00};
    CHECK(decode_vertex_attrib(VTX_F, 1, f1, o));
    CHECK(near(o[0], 1.0f)); CHECK(near(o[1], 0.0f)); CHECK(near(o[2], 0.0f)); CHECK(near(o[3], 1.0f));
    const u8 f3[12] = {0x40, 0, 0, 0, 0xC0, 0x40, 0, 0, 0x3F, 0, 0, 0};  // 2, -3, 0.5
    CHECK(decode_vertex_attrib(VTX_F, 3, f3, o));
    CHECK(near(o[0], 2.0f)); CHECK(near(o[1], -3.0f)); CHECK(near(o[2], 0.5f)); CHECK(near(o[3], 1.0f));
    const u8 s1[4] = {0x7F, 0xFF, 0x80, 0x00};  // 32767 and -32768
    CHECK(decode_vertex_attrib(VTX_S1, 2, s1, o));
    CHECK(near(o[0], 1.0f)); CHECK(near(o[1], -1.0f));
    CHECK(decode_vertex_attrib(VTX_S32K, 2, s1, o));
    CHECK(near(o[0], 32767.0f)); CHECK(near(o[1], -32768.0f));
    const u8 ub[4] = {0xFF, 0x00, 0x80, 0xFF};
    CHECK(decode_vertex_attrib(VTX_UB, 4, ub, o));
    CHECK(near(o[0], 1.0f)); CHECK(near(o[1], 0.0f)); CHECK(near(o[2], 128.0f / 255.0f)); CHECK(near(o[3], 1.0f));
    CHECK(decode_vertex_attrib(VTX_UB256, 3, ub, o));
    CHECK(near(o[0], 255.0f)); CHECK(near(o[2], 128.0f)); CHECK(near(o[3], 1.0f));
    const u8 h[4] = {0x3C, 0x00, 0xC0, 0x00};  // 1.0, -2.0
    CHECK(decode_vertex_attrib(VTX_SF, 2, h, o));
    CHECK(near(o[0], 1.0f)); CHECK(near(o[1], -2.0f));
    const u8 cmp[4] = {0x7F, 0xE0, 0x03, 0xFF};  // 0x7FE003FF: x = 0x3FF (+1), y = 0x400 (<= -1 clamped), z = 0x1FF (+1)
    CHECK(decode_vertex_attrib(VTX_CMP, 1, cmp, o));
    CHECK(near(o[0], 1.0f)); CHECK(near(o[1], -1.0f)); CHECK(near(o[2], 1.0f)); CHECK(near(o[3], 1.0f));
    CHECK_EQ(vertex_attrib_bytes(VTX_F, 4), 16u);
    CHECK_EQ(vertex_attrib_bytes(VTX_SF, 3), 6u);
    CHECK_EQ(vertex_attrib_bytes(VTX_UB, 3), 3u);
    CHECK_EQ(vertex_attrib_bytes(VTX_CMP, 1), 4u);
    CHECK_EQ(vertex_attrib_bytes(0, 1), 0u);
    CHECK_EQ(vertex_attrib_bytes(VTX_F, 5), 0u);
  }

  // ---- remap register ----
  {
    int o[4];
    decode_remap(0xAAE4, o);  // identity: host R,G,B,A read canonical R,G,B,A
    CHECK_EQ(o[0], 0); CHECK_EQ(o[1], 1); CHECK_EQ(o[2], 2); CHECK_EQ(o[3], 3);
    decode_remap(0xA9E4, o);  // output A forced to one
    CHECK_EQ(o[3], 5);
    decode_remap(0xA8E4, o);  // output A forced to zero
    CHECK_EQ(o[3], 4);
    // outputs A,R,G,B read sources B,G,R,A: register low byte: A<-B(3) | R<-G(2)<<2 | G<-R(1)<<4 | B<-A(0)<<6 = 3 | 8 | 16 = 0x1B
    decode_remap(0xAA1B, o);
    CHECK_EQ(o[0], 1);  // host R reads canonical G
    CHECK_EQ(o[1], 0);  // host G reads canonical R
    CHECK_EQ(o[2], 3);  // host B reads canonical A
    CHECK_EQ(o[3], 2);  // host A reads canonical B
  }

  // ---- render target pixels ----
  {
    u8 d[4];
    const u8 rgba[4] = {0x11, 0x22, 0x33, 0x44};
    surface_pack_pixel(SURF_A8R8G8B8, rgba, d);
    CHECK_EQ(d[0], 0x44u); CHECK_EQ(d[1], 0x11u); CHECK_EQ(d[2], 0x22u); CHECK_EQ(d[3], 0x33u);
    surface_pack_pixel(SURF_A8B8G8R8, rgba, d);
    CHECK_EQ(d[0], 0x44u); CHECK_EQ(d[1], 0x33u); CHECK_EQ(d[3], 0x11u);
    surface_pack_pixel(SURF_X8R8G8B8_O8R8G8B8, rgba, d);
    CHECK_EQ(d[0], 0xFFu);
    surface_pack_pixel(SURF_R5G6B5, rgba, d);  // R 0x11>>3 = 2, G 0x22>>2 = 8, B 0x33>>3 = 6 -> 2<<11 | 8<<5 | 6
    CHECK_EQ(be16(d), static_cast<u32>((2 << 11) | (8 << 5) | 6));
    u8 back[4];
    surface_unpack_pixel(SURF_A8R8G8B8, d, back);
    surface_pack_pixel(SURF_A8R8G8B8, rgba, d);
    surface_unpack_pixel(SURF_A8R8G8B8, d, back);
    CHECK_EQ(back[0], 0x11u); CHECK_EQ(back[3], 0x44u);
    CHECK_EQ(surface_color_bytes(SURF_F_W16Z16Y16X16), 8u);
    CHECK_EQ(surface_color_bytes(SURF_B8), 1u);
    CHECK_EQ(surface_color_bytes(0), 0u);
  }

  // ---- runs of render target pixels: hand-computed bytes of two pixels, and the run equals the per-pixel conversion for every format ----
  {
    const u8 two[8] = {0x11, 0x22, 0x33, 0x44, 0xA0, 0xB0, 0xC0, 0xD0};
    u8 g[8];
    surface_pack_run(SURF_A8R8G8B8, two, g, 2);  // guest bytes A R G B
    const u8 want_argb[8] = {0x44, 0x11, 0x22, 0x33, 0xD0, 0xA0, 0xB0, 0xC0};
    for (int i = 0; i < 8; ++i) CHECK_EQ(g[i], want_argb[i]);
    surface_pack_run(SURF_X8B8G8R8_O8B8G8R8, two, g, 2);  // 0xFF B G R
    const u8 want_xbgr[8] = {0xFF, 0x33, 0x22, 0x11, 0xFF, 0xC0, 0xB0, 0xA0};
    for (int i = 0; i < 8; ++i) CHECK_EQ(g[i], want_xbgr[i]);
    u8 b8[2];
    surface_pack_run(SURF_B8, two, b8, 2);  // the blue byte of each pixel
    CHECK_EQ(b8[0], 0x33u); CHECK_EQ(b8[1], 0xC0u);
    u8 host[8];
    surface_unpack_run(SURF_A8R8G8B8, want_argb, host, 2);
    for (int i = 0; i < 8; ++i) CHECK_EQ(host[i], two[i]);
    const u32 formats[] = {SURF_R5G6B5, SURF_X1R5G5B5_Z1R5G5B5, SURF_X8R8G8B8_Z8R8G8B8, SURF_X8R8G8B8_O8R8G8B8, SURF_A8R8G8B8, SURF_X8B8G8R8_Z8B8G8R8,
                           SURF_X8B8G8R8_O8B8G8R8, SURF_A8B8G8R8, SURF_B8};
    u8 src[4 * 16], one[4 * 16], run[4 * 16], pa[4 * 16], pb[4 * 16];
    for (int i = 0; i < 64; ++i) src[i] = static_cast<u8>(i * 37 + 11);
    for (u32 f : formats) {
      const u32 bpp = surface_color_bytes(f);
      std::memset(one, 0, sizeof one); std::memset(run, 0, sizeof run);
      surface_pack_run(f, src, run, 16);
      for (u32 i = 0; i < 16; ++i) surface_pack_pixel(f, src + 4 * i, one + i * bpp);
      for (u32 i = 0; i < 16 * bpp; ++i) CHECK_EQ(run[i], one[i]);
      surface_unpack_run(f, one, pa, 16);
      for (u32 i = 0; i < 16; ++i) surface_unpack_pixel(f, one + i * bpp, pb + 4 * i);
      for (int i = 0; i < 64; ++i) CHECK_EQ(pa[i], pb[i]);
    }
  }

  // ---- half floats ----
  CHECK(near(half_to_float(0x3C00), 1.0f));
  CHECK(near(half_to_float(0xC000), -2.0f));
  CHECK(near(half_to_float(0x0001), std::ldexp(1.0f, -24)));
  CHECK_EQ(float_to_half(1.0f), 0x3C00u);
  CHECK_EQ(float_to_half(-2.0f), 0xC000u);
  CHECK_EQ(float_to_half(0.5f), 0x3800u);
  CHECK_EQ(float_to_half(65504.0f), 0x7BFFu);
  CHECK_EQ(float_to_half(1e10f), 0x7C00u);

  // ---- state tables ----
  CHECK(blend_factor_valid(0x302));   // SRC_ALPHA
  CHECK(blend_factor_valid(0x8004));  // ONE_MINUS_CONSTANT_ALPHA
  CHECK(blend_factor_valid(0));       // ZERO
  CHECK(!blend_factor_valid(0x309));
  CHECK(blend_equation_valid(0x8006) && blend_equation_valid(0x800B) && blend_equation_valid(0xF006));
  CHECK(!blend_equation_valid(0x8009));
  CHECK(compare_func_valid(0x200) && compare_func_valid(0x207) && !compare_func_valid(0x208) && !compare_func_valid(0x1FF));
  CHECK(stencil_op_valid(0x1E00) && stencil_op_valid(0x150A) && stencil_op_valid(0x8508) && !stencil_op_valid(0x1E04));
  CHECK(logic_op_valid(0x1500) && logic_op_valid(0x150F) && !logic_op_valid(0x1510));
  // ---- PNG encoder: decoded by the independent reader above ----
  {
    const u8 px[16] = {1, 2, 3, 4, 250, 251, 252, 253, 0, 0, 0, 0, 255, 255, 255, 255};
    std::vector<u8> out;
    u32 w = 0, h = 0;
    const std::vector<u8> png = encode_png(2, 2, px);
    CHECK(png_decode(png, w, h, out));
    CHECK_EQ(w, 2u);
    CHECK_EQ(h, 2u);
    CHECK(out.size() == 16 && !std::memcmp(out.data(), px, 16));
    // IEND is the last 12 bytes with the well known CRC 0xAE426082
    CHECK_EQ(be(&png[png.size() - 4]), 0xAE426082u);
    // 100 x 200 x 4 + 200 filter bytes = 80200 bytes: two stored blocks
    std::vector<u8> big(100 * 200 * 4);
    for (size_t i = 0; i < big.size(); ++i) big[i] = static_cast<u8>(i * 7 + (i >> 8));
    const std::vector<u8> png2 = encode_png(100, 200, big.data());
    CHECK(png_decode(png2, w, h, out));
    CHECK(w == 100 && h == 200 && out == big);
  }
  return TEST_RESULT();
}
