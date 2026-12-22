// Texture formats, layouts and sampler state through the GPU: a constant texture coordinate is sampled and the pixel compared with the
// hand computed texel.
#include "rsx_harness.hpp"

using namespace rsxtest;

namespace {

Harness* H = nullptr;
u32 next_tex = 0x600000;

// independent Morton interleave for power-of-two squares: x bits at even positions, y bits at odd positions
u32 z_order(u32 x, u32 y) {
  u32 r = 0;
  for (u32 b = 0; b < 8; ++b) r |= (((x >> b) & 1) << (2 * b)) | (((y >> b) & 1) << (2 * b + 1));
  return r;
}

struct Tex {
  u32 off;
};

Tex alloc_tex(u32 bytes) {
  Tex t{next_tex};
  next_tex += (bytes + 0xFFFF) & ~0xFFFFu;
  return t;
}

void draw_sample(u32 fmt, u32 w, u32 h, u32 pitch, u32 mips, bool cube, u32 off, u32 wrap, u32 remap, u32 gamma, u32 filter, float u, float v, float s, float lod,
                 bool txl = false) {
  H->set_surface(0x100000, 4 * 4, 4, 4);
  H->method(NV4097_SET_COLOR_CLEAR_VALUE, 0);
  H->method(NV4097_CLEAR_SURFACE, 0xF0);
  H->upload_vp({vp_mov_input(0, 0), vp_mov_const(7, 0, true)}, 1u << 14);
  H->vp_const(0, u, v, s, 0);
  FpWords f;
  if (txl) {
    fp_inst(f, fdst(0x01, 2, kXYZW, false), fsrc(2), fsrc12(0), fsrc12(0), 0, std::vector<float>{lod, lod, lod, lod}.data());
    fp_inst(f, fdst(0x2F, 0, kXYZW, true, 4, 0), fsrc(1), fsrc12(0, 2), fsrc12(0), 0);  // TXL: opcode 0x2F -> low 6 bits 0x2F
  } else {
    fp_inst(f, fdst(0x17, 0, kXYZW, true, 4, 0), fsrc(1), fsrc12(0), fsrc12(0));
  }
  H->use_fp(f);
  H->method(NV4097_SET_TEXTURE_OFFSET, off);
  H->method(NV4097_SET_TEXTURE_FORMAT, 1u | (1u << 3) | ((cube ? 1u : 0u) << 2) | (2u << 4) | (fmt << 8) | (mips << 16));
  H->method(NV4097_SET_TEXTURE_ADDRESS, wrap | (wrap << 8) | (wrap << 16) | (gamma << 20));
  H->method(NV4097_SET_TEXTURE_CONTROL0, (1u << 31) | (0xC00u << 7));
  H->method(NV4097_SET_TEXTURE_CONTROL1, remap);
  H->method(NV4097_SET_TEXTURE_FILTER, (filter << 16) | (filter << 24));
  H->method(NV4097_SET_TEXTURE_IMAGE_RECT, (w << 16) | h);
  H->method(NV4097_SET_TEXTURE_CONTROL3, pitch);
  const u32 vtx = H->alloc_data(48);
  H->put_floats(vtx, {-1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1});
  H->array(0, VTX_F, 4, 16, vtx);
  H->draw_arrays(5, 0, 3);
  H->submit();
}

bool got(int r, int g, int b, int a, int tol, const char* name) {
  FramePixels fb;
  CHECK(H->surface(0x100000, fb));
  const u8* p = &fb.rgba[(2 * fb.width + 2) * 4];
  const bool ok = std::abs(p[0] - r) <= tol && std::abs(p[1] - g) <= tol && std::abs(p[2] - b) <= tol && std::abs(p[3] - a) <= tol;
  if (!ok) {
    std::fprintf(stderr, "texture test %s: got %u,%u,%u,%u expected %d,%d,%d,%d\n", name, p[0], p[1], p[2], p[3], r, g, b, a);
    ++ps3rt_test_failures();
  }
  return ok;
}

void put32(u32 off, u32 v) { H->mem.w32(map::kRsxLocal + off, v); }
void put16(u32 off, u32 v) { H->mem.w16(map::kRsxLocal + off, static_cast<u16>(v)); }
void put8(u32 off, u32 v) { H->mem.w8(map::kRsxLocal + off, static_cast<u8>(v)); }

}  // namespace

int main() {
  Harness h;
  std::string why;
  if (!h.init(why)) {
    std::printf("SKIP: no OpenGL 4.3 context could be created (%s)\n", why.c_str());
    return 77;
  }
  H = &h;
  const u32 IDENT = 0xAAE4;
  const u32 NEAREST = 1;

  // ---- swizzled A8R8G8B8 4x4: texel (x,y) = (x*50, y*60, 7, 255); sample texel (2,1) at u = 2.5/4, v = 1.5/4
  {
    const Tex t = alloc_tex(64);
    for (u32 y = 0; y < 4; ++y)
      for (u32 x = 0; x < 4; ++x) put32(t.off + z_order(x, y) * 4, 0xFF000000u | ((x * 50) << 16) | ((y * 60) << 8) | 7);
    draw_sample(TEX_A8R8G8B8, 4, 4, 0, 1, false, t.off, 3, IDENT, 0, NEAREST, 0.625f, 0.375f, 0, 0);
    got(100, 60, 7, 255, 0, "swizzled A8R8G8B8");
    draw_sample(TEX_A8R8G8B8, 4, 4, 0, 1, false, t.off, 3, IDENT, 0, NEAREST, 0.875f, 0.875f, 0, 0);
    got(150, 180, 7, 255, 0, "swizzled A8R8G8B8 corner");
  }
  // ---- non square swizzled 8x2: texel (5,1) lives at index 11
  {
    const Tex t = alloc_tex(64);
    for (u32 i = 0; i < 16; ++i) put32(t.off + i * 4, 0xFF000000u | (i << 16));
    draw_sample(TEX_A8R8G8B8, 8, 2, 0, 1, false, t.off, 3, IDENT, 0, NEAREST, 5.5f / 8, 1.5f / 2, 0, 0);
    got(11, 0, 0, 255, 0, "swizzled 8x2");
  }
  // ---- linear R5G6B5 with padded rows (pitch 16 for 2x2): texel (1,1)
  {
    const Tex t = alloc_tex(64);
    put16(t.off + 16 + 2, 0xF81F);  // R 31, G 0, B 31
    draw_sample(TEX_R5G6B5 | TEX_FLAG_LN, 2, 2, 16, 1, false, t.off, 3, IDENT, 0, NEAREST, 0.75f, 0.75f, 0, 0);
    got(255, 0, 255, 255, 0, "linear R5G6B5");
  }
  // ---- A4R4G4B4, A1R5G5B5
  {
    const Tex t = alloc_tex(64);
    put16(t.off, 0x8F40);  // A=8 R=F G=4 B=0
    draw_sample(TEX_A4R4G4B4 | TEX_FLAG_LN, 1, 1, 2, 1, false, t.off, 3, IDENT, 0, NEAREST, 0.5f, 0.5f, 0, 0);
    got(255, 68, 0, 136, 0, "A4R4G4B4");
    put16(t.off, 0x83E0);  // 1 00000 11111 00000
    draw_sample(TEX_A1R5G5B5 | TEX_FLAG_LN, 1, 1, 2, 1, false, t.off, 3, IDENT, 0, NEAREST, 0.5f, 0.5f, 0, 0);
    got(0, 255, 0, 255, 0, "A1R5G5B5");
  }
  // ---- B8 (A = 1, RGB = value) and G8B8
  {
    const Tex t = alloc_tex(64);
    put8(t.off, 0x40);
    draw_sample(TEX_B8 | TEX_FLAG_LN, 1, 1, 1, 1, false, t.off, 3, IDENT, 0, NEAREST, 0.5f, 0.5f, 0, 0);
    got(0x40, 0x40, 0x40, 255, 0, "B8");
    put16(t.off, 0x1020);
    draw_sample(TEX_G8B8 | TEX_FLAG_LN, 1, 1, 2, 1, false, t.off, 3, IDENT, 0, NEAREST, 0.5f, 0.5f, 0, 0);
    got(0x10, 0x20, 0x10, 0x20, 0, "G8B8");
  }
  // ---- DXT1 / DXT3 / DXT5: one 4x4 block each, sampled at the centre of pixel (2,1)
  {
    const Tex t = alloc_tex(64);
    // c0 = red, c1 = blue; indices: row1 = 0,1,2,3 (0xE4 in byte 5)
    const u8 blk1[8] = {0x00, 0xF8, 0x1F, 0x00, 0x00, 0xE4, 0x00, 0x00};
    for (int i = 0; i < 8; ++i) put8(t.off + i, blk1[i]);
    draw_sample(TEX_DXT1 | TEX_FLAG_LN, 4, 4, 8, 1, false, t.off, 3, IDENT, 0, NEAREST, 2.5f / 4, 1.5f / 4, 0, 0);
    got(170, 0, 85, 255, 0, "DXT1 (2/3 red + 1/3 blue)");
    // DXT5: alpha 255/0 palette, index 2 at pixel (2,1) (row 1 starts at bit 12: indices 4..7 -> pixel (2,1) is index 6)
    const u8 blk5[16] = {255, 0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF8, 0x00, 0xF8, 0x00, 0x00, 0x00, 0x00};
    // pixel (2,1) is pixel 6 of the block: index bits 18..20 of the 48 bit index stream that starts at byte 2 -> byte 4, bits 2..4; 6 = 0b110 -> 0x18
    for (int i = 0; i < 16; ++i) put8(t.off + i, blk5[i]);
    put8(t.off + 4, 0x18);
    draw_sample(TEX_DXT45 | TEX_FLAG_LN, 4, 4, 16, 1, false, t.off, 3, IDENT, 0, NEAREST, 2.5f / 4, 1.5f / 4, 0, 0);
    got(255, 0, 0, 72, 0, "DXT5 alpha index 6 = 72");
    // DXT3: alpha nibble row 1 (bytes 2,3) = 0x0000 0xA000 -> pixel (2,1): nibble 2 of row 1 (bits 8..11 of the u16)
    const u8 blk3[16] = {0, 0, 0x00, 0x0A, 0, 0, 0, 0, 0x00, 0xF8, 0x00, 0xF8, 0, 0, 0, 0};
    for (int i = 0; i < 16; ++i) put8(t.off + i, blk3[i]);
    draw_sample(TEX_DXT23 | TEX_FLAG_LN, 4, 4, 16, 1, false, t.off, 3, IDENT, 0, NEAREST, 2.5f / 4, 1.5f / 4, 0, 0);
    got(255, 0, 0, 170, 0, "DXT3 alpha nibble A");
  }
  // ---- remap: swap R and B, force alpha to one
  {
    const Tex t = alloc_tex(64);
    put32(t.off, 0x20112233);  // A=20 R=11 G=22 B=33
    draw_sample(TEX_A8R8G8B8 | TEX_FLAG_LN, 1, 1, 4, 1, false, t.off, 3, 0xAA6C, 0, NEAREST, 0.5f, 0.5f, 0, 0);
    got(0x33, 0x22, 0x11, 0x20, 0, "remap R<->B");
    draw_sample(TEX_A8R8G8B8 | TEX_FLAG_LN, 1, 1, 4, 1, false, t.off, 3, 0xA9E4, 0, NEAREST, 0.5f, 0.5f, 0, 0);
    got(0x11, 0x22, 0x33, 255, 0, "remap alpha one");
  }
  // ---- gamma: sRGB decode of 0x80 = 0.2158
  {
    const Tex t = alloc_tex(64);
    put32(t.off, 0xFF808080);
    draw_sample(TEX_A8R8G8B8 | TEX_FLAG_LN, 1, 1, 4, 1, false, t.off, 3, IDENT, 7, NEAREST, 0.5f, 0.5f, 0, 0);
    got(55, 55, 55, 255, 1, "sRGB");
  }
  // ---- wrap REPEAT: u = 1.25 wraps to 0.25 (texel 1 of 4), v = 0.25 -> row 1
  {
    const Tex t = alloc_tex(64);
    for (u32 y = 0; y < 4; ++y)
      for (u32 x = 0; x < 4; ++x) put32(t.off + (y * 4 + x) * 4, 0xFF000000u | ((x * 50) << 16) | ((y * 60) << 8));
    draw_sample(TEX_A8R8G8B8 | TEX_FLAG_LN, 4, 4, 16, 1, false, t.off, 1, IDENT, 0, NEAREST, 1.375f, 0.375f, 0, 0);
    got(50, 60, 0, 255, 0, "wrap repeat");
    draw_sample(TEX_A8R8G8B8 | TEX_FLAG_LN, 4, 4, 16, 1, false, t.off, 3, IDENT, 0, NEAREST, 1.375f, 0.375f, 0, 0);
    got(150, 60, 0, 255, 0, "wrap clamp to edge");
    draw_sample(TEX_A8R8G8B8 | TEX_FLAG_LN, 4, 4, 16, 1, false, t.off, 2, IDENT, 0, NEAREST, 1.375f, 0.375f, 0, 0);  // mirror: 1.375 -> 0.625 -> texel 2
    got(100, 60, 0, 255, 0, "wrap mirror");
    // unnormalised coordinates: the texture format flag UN
    draw_sample(TEX_A8R8G8B8 | TEX_FLAG_LN | TEX_FLAG_UN, 4, 4, 16, 1, false, t.off, 3, IDENT, 0, NEAREST, 2.5f, 1.5f, 0, 0);
    got(100, 60, 0, 255, 0, "unnormalised coordinates");
  }
  // ---- float formats
  {
    const Tex t = alloc_tex(64);
    put16(t.off, 0x3C00); put16(t.off + 2, 0x3800); put16(t.off + 4, 0x3400); put16(t.off + 6, 0x3C00);  // 1.0 0.5 0.25 1.0
    draw_sample(TEX_W16Z16Y16X16_F | TEX_FLAG_LN, 1, 1, 8, 1, false, t.off, 3, IDENT, 0, NEAREST, 0.5f, 0.5f, 0, 0);
    got(255, 128, 64, 255, 1, "W16Z16Y16X16 float");
    put32(t.off, 0x3E800000); put32(t.off + 4, 0x3F000000); put32(t.off + 8, 0x3F400000); put32(t.off + 12, 0x3F800000);
    draw_sample(TEX_W32Z32Y32X32_F | TEX_FLAG_LN, 1, 1, 16, 1, false, t.off, 3, IDENT, 0, NEAREST, 0.5f, 0.5f, 0, 0);
    got(64, 128, 191, 255, 1, "W32Z32Y32X32 float");
  }
  // ---- depth texture format (D24S8): depth 0x800000 -> 0.5 in all channels
  {
    const Tex t = alloc_tex(64);
    put32(t.off, 0x80000000);
    draw_sample(TEX_DEPTH24_D8 | TEX_FLAG_LN, 1, 1, 4, 1, false, t.off, 3, IDENT, 0, NEAREST, 0.5f, 0.5f, 0, 0);
    got(128, 128, 128, 128, 1, "D24S8 as colour");
  }
  // ---- mipmaps (swizzled 4x4, 3 levels): TXL level 1 returns the 2x2 level, level 2 the 1x1 level
  {
    const Tex t = alloc_tex(128);
    for (u32 i = 0; i < 16; ++i) put32(t.off + i * 4, 0xFF000000u | 0x00FF0000u);        // level 0: red
    for (u32 i = 0; i < 4; ++i) put32(t.off + 64 + i * 4, 0xFF000000u | 0x0000FF00u);    // level 1: green
    put32(t.off + 80, 0xFF0000FFu);                                                       // level 2: blue
    draw_sample(TEX_A8R8G8B8, 4, 4, 0, 3, false, t.off, 3, IDENT, 0, 3 /* NEAREST_NEAREST */, 0.5f, 0.5f, 0, 1.0f, true);
    got(0, 255, 0, 255, 0, "TXL level 1");
    draw_sample(TEX_A8R8G8B8, 4, 4, 0, 3, false, t.off, 3, IDENT, 0, 3, 0.5f, 0.5f, 0, 2.0f, true);
    got(0, 0, 255, 255, 0, "TXL level 2");
    draw_sample(TEX_A8R8G8B8, 4, 4, 0, 3, false, t.off, 3, IDENT, 0, 3, 0.5f, 0.5f, 0, 0.0f, true);
    got(255, 0, 0, 255, 0, "TXL level 0");
  }
  // ---- cube map: 2x2 swizzled faces, 128 byte stride; direction +X, -X, +Y
  {
    const Tex t = alloc_tex(1024);
    const u32 face_color[6] = {0xFFFF0000, 0xFF00FF00, 0xFF0000FF, 0xFFFFFF00, 0xFF00FFFF, 0xFFFF00FF};
    for (u32 f = 0; f < 6; ++f)
      for (u32 i = 0; i < 4; ++i) put32(t.off + f * 128 + i * 4, face_color[f]);
    draw_sample(TEX_A8R8G8B8, 2, 2, 0, 1, true, t.off, 3, IDENT, 0, NEAREST, 1.0f, 0.0f, 0.0f, 0);
    got(255, 0, 0, 255, 0, "cube +X");
    draw_sample(TEX_A8R8G8B8, 2, 2, 0, 1, true, t.off, 3, IDENT, 0, NEAREST, -1.0f, 0.0f, 0.0f, 0);
    got(0, 255, 0, 255, 0, "cube -X");
    draw_sample(TEX_A8R8G8B8, 2, 2, 0, 1, true, t.off, 3, IDENT, 0, NEAREST, 0.0f, 1.0f, 0.0f, 0);
    got(0, 0, 255, 255, 0, "cube +Y");
    draw_sample(TEX_A8R8G8B8, 2, 2, 0, 1, true, t.off, 3, IDENT, 0, NEAREST, 0.0f, 0.0f, -1.0f, 0);
    got(255, 0, 255, 255, 0, "cube -Z");
  }
  // ---- bilinear filtering: two texels 0 and 200 sampled in the middle give 100
  {
    const Tex t = alloc_tex(64);
    put32(t.off, 0xFF000000u);
    put32(t.off + 4, 0xFFC80000u);
    draw_sample(TEX_A8R8G8B8 | TEX_FLAG_LN, 2, 1, 8, 1, false, t.off, 3, IDENT, 0, 2 /* LINEAR */, 0.5f, 0.5f, 0, 0);
    got(100, 0, 0, 255, 2, "bilinear");
  }
  const auto unimpl = h.gpu->unimplemented_methods();
  for (const auto& u : unimpl) std::fprintf(stderr, "unimplemented method used by a test: %s\n", u.c_str());
  CHECK(unimpl.empty());
  return TEST_RESULT();
}
