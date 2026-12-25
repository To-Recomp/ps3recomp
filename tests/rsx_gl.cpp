// End to end tests of the RSX through an offscreen OpenGL context: hand built command streams and microcode, pixels compared with hand
// computed values. SKIPs (exit 77) when no OpenGL 4.3 context can be created.
#include "rsx_backend.hpp"
#include "rsx_harness.hpp"

using namespace rsxtest;
using ps3rt::rsx::g_rsx_stats;

static u32 fbits(float v) { u32 b; std::memcpy(&b, &v, 4); return b; }

// Passthrough vertex program: o[0] = in[0], o[1] (colour 0) = constant 0.
static std::vector<VpInst> vp_pass_const() { return {vp_mov_input(0, 0), vp_mov_const(1, 0, true)}; }
static FpWords fp_mov_col0() {
  FpWords f;
  fp_inst(f, fdst(0x01, 0, kXYZW, true, 1), fsrc(1), fsrc12(0), fsrc12(0));  // MOV R0, COL0
  return f;
}
// full screen triangle in clip space
static void fullscreen_triangle(Harness& h) {
  const u32 v = h.alloc_data(48);
  h.put_floats(v, {-1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1});
  h.array(0, VTX_F, 4, 16, v);
}

// 4x4 texture at kLocalTex drawn nearest, one texel per pixel, into a 4x4 surface at 0x100000
static void draw_texture_4x4(Harness& h) {
  h.set_surface(0x100000, 4 * 4, 4, 4);
  // VP: o[0] = v[0], o[7] (TEX0) = v[8]
  h.upload_vp({vp_mov_input(0, 0), vp_mov_input(7, 8, true)}, 1u << 14);
  FpWords f;
  fp_inst(f, fdst(0x17, 0, kXYZW, true, 4, 0), fsrc(1), fsrc12(0), fsrc12(0));  // TEX R0, TEX0, tex0
  h.use_fp(f);
  h.texture0(kLocalTex, 4, 4, 16);
  const u32 v = h.alloc_data(64), uv = h.alloc_data(32);
  h.put_floats(v, {-1, 1, 0, 1, 1, 1, 0, 1, -1, -1, 0, 1, 1, -1, 0, 1});
  h.put_floats(uv, {0, 0, 1, 0, 0, 1, 1, 1});
  h.array(0, VTX_F, 4, 16, v);
  h.array(8, VTX_F, 2, 8, uv);
  h.draw_arrays(6, 0, 4);
  h.submit();
}

int main() {
  Harness h;
  std::string why;
  if (!h.init(why)) {
    std::printf("SKIP: no OpenGL 4.3 context could be created (%s)\n", why.c_str());
    return 77;
  }
  FramePixels fb;

  // ---------------------------------------------------------------- clear with colour, then a scissored clear
  {
    h.set_surface(0x100000, 8 * 4, 8, 8);
    h.method(NV4097_SET_COLOR_CLEAR_VALUE, 0xFF336699);  // A R G B
    h.method(NV4097_CLEAR_SURFACE, 0xF0);
    h.method(NV4097_SET_SCISSOR_HORIZONTAL, 2 | (4u << 16));  // x=2 w=4
    h.method(NV4097_SET_SCISSOR_VERTICAL, 1 | (3u << 16));    // y=1 h=3
    h.method(NV4097_SET_COLOR_CLEAR_VALUE, 0x80FF0000);
    h.method(NV4097_CLEAR_SURFACE, 0xF0);
    h.submit();
    CHECK(h.surface(0x100000, fb));
    CHECK_EQ(fb.width, 8u);
    CHECK_PX(fb, 0, 0, 0x33, 0x66, 0x99, 0xFF, 0);
    CHECK_PX(fb, 7, 7, 0x33, 0x66, 0x99, 0xFF, 0);
    CHECK_PX(fb, 1, 2, 0x33, 0x66, 0x99, 0xFF, 0);  // left of the scissor
    CHECK_PX(fb, 2, 1, 0xFF, 0x00, 0x00, 0x80, 0);  // inside
    CHECK_PX(fb, 5, 3, 0xFF, 0x00, 0x00, 0x80, 0);
    CHECK_PX(fb, 6, 3, 0x33, 0x66, 0x99, 0xFF, 0);  // right of it
    CHECK_PX(fb, 3, 4, 0x33, 0x66, 0x99, 0xFF, 0);  // below it
    // partial channel clear: only green
    h.set_surface(0x100000, 8 * 4, 8, 8);
    h.method(NV4097_SET_COLOR_CLEAR_VALUE, 0x0000FF00);
    h.method(NV4097_CLEAR_SURFACE, 0x20);
    h.submit();
    CHECK(h.surface(0x100000, fb));
    CHECK_PX(fb, 0, 0, 0x33, 0xFF, 0x99, 0xFF, 0);
  }

  // ---------------------------------------------------------------- triangle: MOV o[0], v[0]; MOV o[1], c[0] -> COL0; fragment MOV R0, COL0
  {
    h.set_surface(0x100000, 8 * 4, 8, 8);
    h.method(NV4097_SET_COLOR_CLEAR_VALUE, 0x00000000);
    h.method(NV4097_CLEAR_SURFACE, 0xF0);
    h.upload_vp(vp_pass_const(), 1);
    h.vp_const(0, 0.2f, 0.4f, 0.6f, 1.0f);
    h.use_fp(fp_mov_col0());
    fullscreen_triangle(h);
    h.draw_arrays(5, 0, 3);
    h.submit();
    CHECK(h.surface(0x100000, fb));
    CHECK_PX(fb, 0, 0, 51, 102, 153, 255, 0);
    CHECK_PX(fb, 4, 4, 51, 102, 153, 255, 0);
    CHECK_PX(fb, 7, 7, 51, 102, 153, 255, 0);
  }

  // ---------------------------------------------------------------- DP4 with a matrix in vertex constants; triangle covers x>-0.5 y>-0.5 x+y<1 (NDC)
  {
    h.set_surface(0x100000, 8 * 4, 8, 8);
    h.method(NV4097_CLEAR_SURFACE, 0xF0);
    std::vector<VpInst> p;
    for (u32 row = 0; row < 4; ++row) p.push_back(vp(7, vsrc(2), vsrc(3), vsrc(1), 0, row, 0, 8u >> row, false));  // DP4 o[0].<row> = in0 . c[row]
    p.push_back(vp_mov_const(1, 4, true));
    h.upload_vp(p, 1);
    h.vp_const(0, 0.5f, 0, 0, 0);
    h.vp_const(1, 0, 0.5f, 0, 0);
    h.vp_const(2, 0, 0, 1, 0);
    h.vp_const(3, 0, 0, 0, 1);
    h.vp_const(4, 1.0f, 0.0f, 0.0f, 1.0f);
    h.use_fp(fp_mov_col0());
    fullscreen_triangle(h);
    h.draw_arrays(5, 0, 3);
    h.submit();
    CHECK(h.surface(0x100000, fb));
    CHECK_PX(fb, 4, 4, 255, 0, 0, 255, 0);   // inside
    CHECK_PX(fb, 2, 4, 255, 0, 0, 255, 0);   // x = -0.375
    CHECK_PX(fb, 1, 4, 0, 0, 0, 0, 0);       // x = -0.625: outside
    CHECK_PX(fb, 7, 0, 0, 0, 0, 0, 0);       // x + y = 1.75: outside
    CHECK_PX(fb, 4, 7, 0, 0, 0, 0, 0);       // y = -0.875: outside
  }

  // ---------------------------------------------------------------- fragment program with literal constants: MOV R1, #lit; MAD R0, R1, #lit2, R1
  {
    h.set_surface(0x100000, 8 * 4, 8, 8);
    h.upload_vp(vp_pass_const(), 1);
    h.vp_const(0, 0, 0, 0, 0);
    FpWords f;
    const float lit1[4] = {0.25f, 0.5f, 0.75f, 1.0f}, lit2[4] = {2.0f, 1.0f, 0.0f, 0.5f};
    fp_inst(f, fdst(0x01, 1, kXYZW, false), fsrc(2), fsrc12(0), fsrc12(0), 0, lit1);                       // MOV R1, c
    fp_inst(f, fdst(0x04, 0, kXYZW, true), fsrc(0, 1), fsrc12(2), fsrc12(0, 1), 0, lit2);                  // MAD R0, R1, c, R1
    h.use_fp(f);
    fullscreen_triangle(h);
    h.draw_arrays(5, 0, 3);
    h.submit();
    CHECK(h.surface(0x100000, fb));
    // R1*c + R1 = (0.75, 1.0, 0.75, 1.5) -> 191 255 191 255 after the fixed point clamp
    CHECK_PX(fb, 3, 3, 191, 255, 191, 255, 1);
  }

  // ---------------------------------------------------------------- texture: 4x4 linear A8R8G8B8, nearest, one texel per pixel
  {
    for (u32 y = 0; y < 4; ++y)
      for (u32 x = 0; x < 4; ++x) h.mem.w32(map::kRsxLocal + kLocalTex + (y * 4 + x) * 4, 0xFF000000u | ((x * 60) << 16) | ((y * 60) << 8) | (17 * (x + y * 4)));
    draw_texture_4x4(h);
    CHECK(h.surface(0x100000, fb));
    for (u32 y = 0; y < 4; ++y)
      for (u32 x = 0; x < 4; ++x) CHECK_PX(fb, x, y, static_cast<int>(x * 60), static_cast<int>(y * 60), static_cast<int>(17 * (x + y * 4)), 255, 0);
    h.method(NV4097_SET_VERTEX_DATA_ARRAY_FORMAT + 8 * 4, 0);  // disable the uv array again
    h.submit();
  }

  // ---------------------------------------------------------------- texture rewritten by the guest: the next frame samples the new texels
  // (the cache once trusted a texture it had seen for good: streamed textures and the video planes written by the SPU decoders stayed as first read)
  {
    h.gpu->set_display_buffer(2, 0x100000, 4 * 4, 4, 4);
    for (u32 y = 0; y < 4; ++y)
      for (u32 x = 0; x < 4; ++x) h.mem.w32(map::kRsxLocal + kLocalTex + (y * 4 + x) * 4, 0xFF000000u | ((255 - x * 60) << 16) | ((255 - y * 60) << 8) | (255 - 17 * (x + y * 4)));
    h.method(0xFEAC, 2);  // the flip ends the frame the old texels were validated in
    h.submit();
    draw_texture_4x4(h);
    CHECK(h.surface(0x100000, fb));
    // texel (1, 2): R 255 - 60 = 195, G 255 - 120 = 135, B 255 - 17 * 9 = 102; texel (3, 3): 75, 75, 255 - 17 * 15 = 0
    CHECK_PX(fb, 1, 2, 195, 135, 102, 255, 0);
    CHECK_PX(fb, 3, 3, 75, 75, 0, 255, 0);
    CHECK_PX(fb, 0, 0, 255, 255, 255, 255, 0);
    h.method(NV4097_SET_VERTEX_DATA_ARRAY_FORMAT + 8 * 4, 0);
    h.submit();
  }

  // ---------------------------------------------------------------- render to texture: draw into A, sample A into B. A is never written back to memory
  {
    h.set_surface(0x200000, 4 * 4, 4, 4);
    h.method(NV4097_SET_COLOR_CLEAR_VALUE, 0);
    h.method(NV4097_CLEAR_SURFACE, 0xF0);
    h.upload_vp(vp_pass_const(), 1);
    h.vp_const(0, 0.9f, 0.1f, 0.3f, 1.0f);
    h.use_fp(fp_mov_col0());
    fullscreen_triangle(h);
    h.draw_arrays(5, 0, 3);
    h.submit();
    CHECK(h.surface(0x200000, fb));
    CHECK_PX(fb, 1, 1, 230, 26, 77, 255, 1);
    // pass 2 into surface B sampling A (the fragment program memory is rewritten: the first pass must have been consumed)
    h.set_surface(0x300000, 4 * 4, 4, 4);
    h.method(NV4097_CLEAR_SURFACE, 0xF0);
    h.upload_vp({vp_mov_input(0, 0), vp_mov_input(7, 8, true)}, 1u << 14);
    FpWords f;
    fp_inst(f, fdst(0x17, 0, kXYZW, true, 4, 0), fsrc(1), fsrc12(0), fsrc12(0));
    h.use_fp(f);
    h.texture0(0x200000, 4, 4, 16);
    const u32 v = h.alloc_data(64), uv = h.alloc_data(32);
    h.put_floats(v, {-1, 1, 0, 1, 1, 1, 0, 1, -1, -1, 0, 1, 1, -1, 0, 1});
    h.put_floats(uv, {0, 0, 1, 0, 0, 1, 1, 1});
    h.array(0, VTX_F, 4, 16, v);
    h.array(8, VTX_F, 2, 8, uv);
    h.draw_arrays(6, 0, 4);
    h.submit();
    CHECK(h.surface(0x300000, fb));
    CHECK_PX(fb, 0, 0, 230, 26, 77, 255, 1);
    CHECK_PX(fb, 3, 3, 230, 26, 77, 255, 1);
    CHECK_EQ(h.mem.r32(map::kRsxLocal + 0x200000), 0u);  // the guest memory of A was not touched by the host render target
    h.method(NV4097_SET_VERTEX_DATA_ARRAY_FORMAT + 8 * 4, 0);
    h.submit();
  }

  // ---------------------------------------------------------------- a texture that is the lower rows of a render target: the GPU copies them, the target is not written back
  {
    h.set_surface(0x600000, 4 * 4, 4, 4);
    h.method(NV4097_SET_COLOR_CLEAR_VALUE, 0xFF336699);  // rows 0..3: A R G B
    h.method(NV4097_CLEAR_SURFACE, 0xF0);
    h.method(NV4097_SET_SCISSOR_HORIZONTAL, 0 | (4u << 16));
    h.method(NV4097_SET_SCISSOR_VERTICAL, 2 | (2u << 16));  // rows 2 and 3 only
    h.method(NV4097_SET_COLOR_CLEAR_VALUE, 0xFFE0A010);
    h.method(NV4097_CLEAR_SURFACE, 0xF0);
    h.submit();
    // pass 2: a 4x2 pitch-16 texture whose first byte is row 2 of the target (offset 0x600000 + 2 * 16), drawn into a 4x2 surface
    h.set_surface(0x700000, 4 * 4, 4, 2);
    h.method(NV4097_SET_COLOR_CLEAR_VALUE, 0);
    h.method(NV4097_CLEAR_SURFACE, 0xF0);
    h.upload_vp({vp_mov_input(0, 0), vp_mov_input(7, 8, true)}, 1u << 14);
    FpWords f;
    fp_inst(f, fdst(0x17, 0, kXYZW, true, 4, 0), fsrc(1), fsrc12(0), fsrc12(0));
    h.use_fp(f);
    h.texture0(0x600000 + 2 * 16, 4, 2, 16);
    const u32 v = h.alloc_data(64), uv = h.alloc_data(32);
    h.put_floats(v, {-1, 1, 0, 1, 1, 1, 0, 1, -1, -1, 0, 1, 1, -1, 0, 1});
    h.put_floats(uv, {0, 0, 1, 0, 0, 1, 1, 1});
    h.array(0, VTX_F, 4, 16, v);
    h.array(8, VTX_F, 2, 8, uv);
    const u64 copies = g_rsx_stats.tex_gpu_copies;
    h.draw_arrays(6, 0, 4);
    h.submit();
    CHECK(h.surface(0x700000, fb));
    CHECK_PX(fb, 0, 0, 0xE0, 0xA0, 0x10, 255, 0);  // rows 2..3 of the target, not rows 0..1 (0x33, 0x66, 0x99)
    CHECK_PX(fb, 3, 1, 0xE0, 0xA0, 0x10, 255, 0);
    CHECK_EQ(g_rsx_stats.tex_gpu_copies, copies + 1);
    CHECK_EQ(h.mem.r32(map::kRsxLocal + 0x600000 + 2 * 16), 0u);  // the target stayed on the GPU: no write-back to guest memory
    // the target changes: the next draw sees the new rows, not the copy made before
    h.set_surface(0x600000, 4 * 4, 4, 4);
    h.method(NV4097_SET_SCISSOR_HORIZONTAL, 0 | (4u << 16));
    h.method(NV4097_SET_SCISSOR_VERTICAL, 2 | (2u << 16));
    h.method(NV4097_SET_COLOR_CLEAR_VALUE, 0xFF102030);
    h.method(NV4097_CLEAR_SURFACE, 0xF0);
    h.set_surface(0x700000, 4 * 4, 4, 2);
    h.draw_arrays(6, 0, 4);
    h.submit();
    CHECK(h.surface(0x700000, fb));
    CHECK_PX(fb, 2, 1, 0x10, 0x20, 0x30, 255, 0);
    CHECK_EQ(g_rsx_stats.tex_gpu_copies, copies + 2);
    h.method(NV4097_SET_VERTEX_DATA_ARRAY_FORMAT + 8 * 4, 0);
    h.submit();
  }

  // ---------------------------------------------------------------- blend: SRC_ALPHA / ONE_MINUS_SRC_ALPHA over a cleared background
  {
    h.set_surface(0x100000, 8 * 4, 8, 8);
    h.method(NV4097_SET_COLOR_CLEAR_VALUE, 0xFF0000FF);  // opaque blue
    h.method(NV4097_CLEAR_SURFACE, 0xF0);
    h.upload_vp(vp_pass_const(), 1);
    h.vp_const(0, 1.0f, 0.5f, 0.0f, 0.5f);
    h.use_fp(fp_mov_col0());
    h.method(NV4097_SET_BLEND_ENABLE, 1);
    h.method(NV4097_SET_BLEND_FUNC_SFACTOR, 0x0302 | (0x0302u << 16));
    h.method(NV4097_SET_BLEND_FUNC_DFACTOR, 0x0303 | (0x0303u << 16));
    h.method(NV4097_SET_BLEND_EQUATION, 0x8006 | (0x8006u << 16));
    fullscreen_triangle(h);
    h.draw_arrays(5, 0, 3);
    h.method(NV4097_SET_BLEND_ENABLE, 0);
    h.submit();
    CHECK(h.surface(0x100000, fb));
    CHECK_PX(fb, 4, 4, 128, 64, 128, 191, 1);  // rgb = 0.5*src + 0.5*dst; alpha = 0.5*0.5 + 0.5*1
  }

  // ---------------------------------------------------------------- depth test: near triangle first, far one must not overwrite it
  {
    h.set_surface(0x100000, 8 * 4, 8, 8, SURF_A8R8G8B8, 0x400000, SURF_Z24S8);
    h.method(NV4097_SET_COLOR_CLEAR_VALUE, 0);
    h.method(NV4097_SET_ZSTENCIL_CLEAR_VALUE, 0xFFFFFF00);
    h.method(NV4097_CLEAR_SURFACE, 0xF3);
    h.method(NV4097_SET_DEPTH_TEST_ENABLE, 1);
    h.method(NV4097_SET_DEPTH_FUNC, 0x0201);  // LESS
    h.upload_vp(vp_pass_const(), 1);
    h.use_fp(fp_mov_col0());
    const u32 nearv = h.alloc_data(48), farv = h.alloc_data(48);
    h.put_floats(nearv, {-1, -1, -0.5f, 1, 3, -1, -0.5f, 1, -1, 3, -0.5f, 1});
    h.put_floats(farv, {-1, -1, 0.5f, 1, 3, -1, 0.5f, 1, -1, 3, 0.5f, 1});
    h.array(0, VTX_F, 4, 16, nearv);
    h.vp_const(0, 0, 1, 0, 1);
    h.draw_arrays(5, 0, 3);
    h.array(0, VTX_F, 4, 16, farv);
    h.vp_const(0, 1, 0, 0, 1);
    h.draw_arrays(5, 0, 3);
    h.method(NV4097_SET_DEPTH_TEST_ENABLE, 0);
    h.submit();
    CHECK(h.surface(0x100000, fb));
    CHECK_PX(fb, 4, 4, 0, 255, 0, 255, 0);  // near (green) survived
  }

  // ---------------------------------------------------------------- indexed quads (16 bit indices) and primitive restart index handling
  {
    h.set_surface(0x100000, 8 * 4, 8, 8);
    h.method(NV4097_SET_COLOR_CLEAR_VALUE, 0);
    h.method(NV4097_CLEAR_SURFACE, 0xF0);
    h.upload_vp(vp_pass_const(), 1);
    h.vp_const(0, 1, 1, 0, 1);
    h.use_fp(fp_mov_col0());
    const u32 v = h.alloc_data(64), idx = h.alloc_data(16);
    h.put_floats(v, {-1, -1, 0, 1, 1, -1, 0, 1, 1, 1, 0, 1, -1, 1, 0, 1});
    const u16 ix[4] = {0, 1, 2, 3};
    for (int i = 0; i < 4; ++i) h.mem.w16(kIo + idx + i * 2, ix[i]);
    h.array(0, VTX_F, 4, 16, v);
    h.method(NV4097_SET_INDEX_ARRAY_ADDRESS, idx);
    h.method(NV4097_SET_INDEX_ARRAY_DMA, 1 | (1u << 4));  // main memory, 16 bit
    h.method(NV4097_SET_BEGIN_END, 8);                     // QUADS
    h.method(NV4097_DRAW_INDEX_ARRAY, 0 | (3u << 24));
    h.method(NV4097_SET_BEGIN_END, 0);
    h.submit();
    CHECK(h.surface(0x100000, fb));
    CHECK_PX(fb, 0, 0, 255, 255, 0, 255, 0);
    CHECK_PX(fb, 7, 7, 255, 255, 0, 255, 0);
    CHECK_PX(fb, 7, 0, 255, 255, 0, 255, 0);
    CHECK_PX(fb, 0, 7, 255, 255, 0, 255, 0);
  }

  // ---------------------------------------------------------------- a strip and a triangle list split over several draw words (at most 256 elements each) are one stream
  {
    h.set_surface(0x100000, 8 * 4, 8, 8);
    h.method(NV4097_SET_COLOR_CLEAR_VALUE, 0);
    h.method(NV4097_CLEAR_SURFACE, 0xF0);
    h.upload_vp(vp_pass_const(), 1);
    h.vp_const(0, 1, 1, 0, 1);
    h.use_fp(fp_mov_col0());
    const u32 v = h.alloc_data(64), idx = h.alloc_data(16);
    h.put_floats(v, {-1, -1, 0, 1, 1, -1, 0, 1, -1, 1, 0, 1, 1, 1, 0, 1});  // strip order: the quad is (0 1 2) + (2 1 3)
    for (int i = 0; i < 4; ++i) h.mem.w16(kIo + idx + i * 2, static_cast<u16>(i));
    h.array(0, VTX_F, 4, 16, v);
    h.method(NV4097_SET_INDEX_ARRAY_ADDRESS, idx);
    h.method(NV4097_SET_INDEX_ARRAY_DMA, 1 | (1u << 4));
    h.method(NV4097_SET_BEGIN_END, 6);  // TRIANGLE_STRIP in two words of two indices: neither word holds a triangle on its own
    h.method(NV4097_DRAW_INDEX_ARRAY, 0 | (1u << 24));
    h.method(NV4097_DRAW_INDEX_ARRAY, 2 | (1u << 24));
    h.method(NV4097_SET_BEGIN_END, 0);
    h.submit();
    CHECK(h.surface(0x100000, fb));
    CHECK_PX(fb, 0, 0, 255, 255, 0, 255, 0);
    CHECK_PX(fb, 7, 7, 255, 255, 0, 255, 0);
    CHECK_PX(fb, 7, 0, 255, 255, 0, 255, 0);
    CHECK_PX(fb, 0, 7, 255, 255, 0, 255, 0);
    // a triangle list: the second triangle straddles the two draw words (4 + 2 indices)
    h.method(NV4097_SET_COLOR_CLEAR_VALUE, 0);
    h.method(NV4097_CLEAR_SURFACE, 0xF0);
    const u32 v2 = h.alloc_data(96), idx2 = h.alloc_data(16);
    h.put_floats(v2, {-1, 1, 0, 1, 1, 1, 0, 1, 1, -1, 0, 1, -1, 1, 0, 1, -1, -1, 0, 1, 1, -1, 0, 1});  // (upper right) + (lower left)
    for (int i = 0; i < 6; ++i) h.mem.w16(kIo + idx2 + i * 2, static_cast<u16>(i));
    h.array(0, VTX_F, 4, 16, v2);
    h.method(NV4097_SET_INDEX_ARRAY_ADDRESS, idx2);
    h.method(NV4097_SET_BEGIN_END, 5);
    h.method(NV4097_DRAW_INDEX_ARRAY, 0 | (3u << 24));
    h.method(NV4097_DRAW_INDEX_ARRAY, 4 | (1u << 24));
    h.method(NV4097_SET_BEGIN_END, 0);
    h.submit();
    CHECK(h.surface(0x100000, fb));
    CHECK_PX(fb, 0, 0, 255, 255, 0, 255, 0);
    CHECK_PX(fb, 7, 7, 255, 255, 0, 255, 0);
    CHECK_PX(fb, 7, 0, 255, 255, 0, 255, 0);
    CHECK_PX(fb, 0, 7, 255, 255, 0, 255, 0);
  }

  // ---------------------------------------------------------------- immediate mode (vertex registers) and inline array
  {
    h.set_surface(0x100000, 8 * 4, 8, 8);
    h.method(NV4097_SET_COLOR_CLEAR_VALUE, 0);
    h.method(NV4097_CLEAR_SURFACE, 0xF0);
    h.upload_vp(vp_pass_const(), 1);
    h.vp_const(0, 0, 1, 1, 1);
    h.use_fp(fp_mov_col0());
    for (u32 s = 0; s < 16; ++s) h.method(NV4097_SET_VERTEX_DATA_ARRAY_FORMAT + s * 4, 0);
    h.method(NV4097_SET_BEGIN_END, 5);
    h.method(NV4097_SET_VERTEX_DATA4F_M, {fbits(-1), fbits(-1), fbits(0), fbits(1)});
    h.method(NV4097_SET_VERTEX_DATA4F_M, {fbits(3), fbits(-1), fbits(0), fbits(1)});
    h.method(NV4097_SET_VERTEX_DATA4F_M, {fbits(-1), fbits(3), fbits(0), fbits(1)});
    h.method(NV4097_SET_BEGIN_END, 0);
    h.submit();
    CHECK(h.surface(0x100000, fb));
    CHECK_PX(fb, 3, 3, 0, 255, 255, 255, 0);
    // inline array: vertex format slot 0 = 4 floats; vertices are pushed through INLINE_ARRAY
    h.method(NV4097_SET_COLOR_CLEAR_VALUE, 0);
    h.method(NV4097_CLEAR_SURFACE, 0xF0);
    h.vp_const(0, 1, 0, 1, 1);
    h.method(NV4097_SET_VERTEX_DATA_ARRAY_FORMAT, VTX_F | (4u << 4) | (16u << 8));
    h.method(NV4097_SET_BEGIN_END, 5);
    h.method_vec(NV4097_INLINE_ARRAY, {fbits(-1), fbits(-1), fbits(0), fbits(1), fbits(3), fbits(-1), fbits(0), fbits(1), fbits(-1), fbits(3), fbits(0), fbits(1)}, true);
    h.method(NV4097_SET_BEGIN_END, 0);
    h.submit();
    CHECK(h.surface(0x100000, fb));
    CHECK_PX(fb, 5, 5, 255, 0, 255, 255, 0);
    h.method(NV4097_SET_VERTEX_DATA_ARRAY_FORMAT, 0);
  }

  // ---------------------------------------------------------------- write back to guest memory through a NV0039 copy (A8R8G8B8 is stored as A,R,G,B bytes)
  {
    h.set_surface(0x100000, 8 * 4, 8, 8);
    h.method(NV4097_SET_COLOR_CLEAR_VALUE, 0x80112233);
    h.method(NV4097_CLEAR_SURFACE, 0xF0);
    h.method(NV0039_SET_CONTEXT_DMA_BUFFER_IN, 0xFEED0000);
    h.method(NV0039_SET_CONTEXT_DMA_BUFFER_OUT, 0xFEED0000);
    h.method(NV0039_OFFSET_IN, 0x100000);
    h.method(NV0039_OFFSET_OUT, 0x600000);
    h.method(NV0039_PITCH_IN, 32);
    h.method(NV0039_PITCH_OUT, 32);
    h.method(NV0039_LINE_LENGTH_IN, 32);
    h.method(NV0039_LINE_COUNT, 8);
    h.method(NV0039_FORMAT, 0x0101);
    h.method(NV0039_BUFFER_NOTIFY, 0);
    h.submit();
    CHECK_EQ(h.mem.r32(map::kRsxLocal + 0x600000), 0x80112233u);
    CHECK_EQ(h.mem.r32(map::kRsxLocal + 0x600000 + 7 * 32 + 28), 0x80112233u);
  }

  // ---------------------------------------------------------------- labels: semaphore release writes, acquire blocks until the value appears; reference register
  {
    h.method(NV406E_SET_CONTEXT_DMA_SEMAPHORE, 0x66616661);
    h.method(NV406E_SEMAPHORE_OFFSET, 0x20);
    h.method(NV406E_SEMAPHORE_RELEASE, 0xDEADBEEF);
    h.method(NV406E_SET_REFERENCE, 5);
    h.submit();
    CHECK_EQ(h.mem.r32(kIo + kLabels + 0x20), 0xDEADBEEFu);
    CHECK_EQ(h.mem.r32(kIo + kCtrl + 8), 5u);
    h.method(NV406E_SEMAPHORE_OFFSET, 0x30);
    h.method(NV406E_SEMAPHORE_ACQUIRE, 0x12345678);
    h.method(NV406E_SET_REFERENCE, 7);
    h.submit(false);
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    CHECK_EQ(h.mem.r32(kIo + kCtrl + 8), 5u);  // blocked at the acquire
    h.mem.w32(kIo + kLabels + 0x30, 0x12345678);
    CHECK(h.gpu->wait_idle(5000));
    CHECK_EQ(h.mem.r32(kIo + kCtrl + 8), 7u);
    // back end semaphore: the value has red and blue exchanged
    h.method(NV4097_SET_CONTEXT_DMA_SEMAPHORE, 0x66616661);
    h.method(NV4097_SET_SEMAPHORE_OFFSET, 0x40);
    h.method(NV4097_BACK_END_WRITE_SEMAPHORE_RELEASE, 0xFF112233);
    h.method(NV4097_SET_SEMAPHORE_OFFSET, 0x50);
    h.method(NV4097_TEXTURE_READ_SEMAPHORE_RELEASE, 0xFF112233);
    // report: timestamp + value written to the local report area
    h.method(NV4097_SET_CONTEXT_DMA_REPORT, 0x66626660);
    h.method(NV4097_GET_REPORT, (1u << 24) | (3 * 16));
    h.submit();
    CHECK_EQ(h.mem.r32(kIo + kLabels + 0x40), 0xFF332211u);
    CHECK_EQ(h.mem.r32(kIo + kLabels + 0x50), 0xFF112233u);
    CHECK(h.mem.r64(kIo + kLabels + 0x1000 + 48) != 0);
  }

  // ---------------------------------------------------------------- flip: the display buffer reaches the presenter
  {
    h.gpu->set_display_buffer(1, 0x700000, 16 * 4, 16, 16);
    h.set_surface(0x700000, 16 * 4, 16, 16);
    h.method(NV4097_SET_COLOR_CLEAR_VALUE, 0xFF204060);
    h.method(NV4097_CLEAR_SURFACE, 0xF0);
    h.method(0xFEAC, 1);
    h.submit();
    CHECK_EQ(h.gpu->frames_presented(), 2u);  // the flip of the texture test came first
    FramePixels frame;
    CHECK(h.gpu->read_last_frame(frame));
    CHECK_EQ(frame.width, 16u);
    CHECK_PX(frame, 0, 0, 0x20, 0x40, 0x60, 0xFF, 0);
    CHECK_PX(frame, 15, 15, 0x20, 0x40, 0x60, 0xFF, 0);
  }

  const auto unimpl = h.gpu->unimplemented_methods();
  for (const auto& u : unimpl) std::fprintf(stderr, "unimplemented method used by a test: %s\n", u.c_str());
  CHECK(unimpl.empty());
  return TEST_RESULT();
}
