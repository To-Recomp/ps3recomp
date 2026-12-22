// Every translated vertex / fragment opcode executed on the GPU with hand computed results (tolerance one 8 bit step).
#include "rsx_harness.hpp"

using namespace rsxtest;

namespace {

Harness* H = nullptr;
int checked = 0;

struct V4 { float v[4]; };

void render_vp(const std::vector<VpInst>& prog, const std::vector<V4>& consts) {
  H->set_surface(0x100000, 4 * 4, 4, 4);
  H->method(NV4097_SET_COLOR_CLEAR_VALUE, 0);
  H->method(NV4097_CLEAR_SURFACE, 0xF0);
  H->upload_vp(prog, 1);
  for (size_t i = 0; i < consts.size(); ++i) H->vp_const(static_cast<u32>(i), consts[i].v[0], consts[i].v[1], consts[i].v[2], consts[i].v[3]);
  FpWords f;
  fp_inst(f, fdst(0x01, 0, kXYZW, true, 1), fsrc(1), fsrc12(0), fsrc12(0));  // MOV R0, COL0
  H->use_fp(f);
  const u32 v = H->alloc_data(48);
  H->put_floats(v, {-1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1});
  H->array(0, VTX_F, 4, 16, v);
  H->draw_arrays(5, 0, 3);
  H->submit();
}

void expect(const char* name, const V4& e) {
  FramePixels fb;
  CHECK(H->surface(0x100000, fb));
  ++checked;
  const u8* p = &fb.rgba[(2 * fb.width + 2) * 4];
  bool ok = true;
  for (int i = 0; i < 4; ++i) {
    const float want = std::min(1.0f, std::max(0.0f, e.v[i])) * 255.0f;
    if (std::fabs(p[i] - want) > 1.6f) ok = false;
  }
  if (!ok) {
    std::fprintf(stderr, "op test %s: got %u,%u,%u,%u expected %.0f,%.0f,%.0f,%.0f\n", name, p[0], p[1], p[2], p[3],
                 std::min(1.0f, std::max(0.0f, e.v[0])) * 255, std::min(1.0f, std::max(0.0f, e.v[1])) * 255, std::min(1.0f, std::max(0.0f, e.v[2])) * 255,
                 std::min(1.0f, std::max(0.0f, e.v[3])) * 255);
    ++ps3rt_test_failures();
  }
}

// Vertex program: R1 = c0, R2 = c1, R3 = c2; R0 = OP(R1, R2, R3); o[0] = in0; o[1] = R0.
void vec_case(const char* name, u32 op, V4 a, V4 b, V4 c, V4 want, const char* s0 = "xyzw") {
  std::vector<VpInst> p;
  p.push_back(vp(1, vsrc(3), vsrc(1), vsrc(1), 0, 0, 0x1F, kXYZW, false, 0, 0x3F, 0, 1, false));  // MOV R1 = c0
  p.push_back(vp(1, vsrc(3), vsrc(1), vsrc(1), 0, 1, 0x1F, kXYZW, false, 0, 0x3F, 0, 2, false));  // MOV R2 = c1
  p.push_back(vp(1, vsrc(3), vsrc(1), vsrc(1), 0, 2, 0x1F, kXYZW, false, 0, 0x3F, 0, 3, false));  // MOV R3 = c2
  p.push_back(vp(op, vsrc(1, 1, s0), vsrc(1, 2), vsrc(1, 3), 0, 0, 0x1F, kXYZW, false, 0, 0x3F, 0, 0, false));
  p.push_back(vp_mov_input(0, 0));
  p.push_back(vp(1, vsrc(1, 0), vsrc(1), vsrc(1), 0, 0, 1, kXYZW, true));  // MOV o[1] = R0
  render_vp(p, {a, b, c});
  expect(name, want);
}
// scalar op on c0.x (src2 swizzle xxxx)
void sca_case(const char* name, u32 op, V4 a, V4 want) {
  std::vector<VpInst> p;
  p.push_back(vp(1, vsrc(3), vsrc(1), vsrc(1), 0, 0, 0x1F, kXYZW, false, 0, 0x3F, 0, 1, false));  // MOV R1 = c0
  // scalar op: vec NOP, result register of the vector half = o[0x1F] (none), the scalar half writes R0
  p.push_back(vp(0, vsrc(1), vsrc(1), vsrc(1, 1, "xxxx"), 0, 0, 0x1F, 0, false, op, 0, kXYZW, 0x3F, true));
  p.push_back(vp_mov_input(0, 0));
  p.push_back(vp(1, vsrc(1, 0), vsrc(1), vsrc(1), 0, 0, 1, kXYZW, true));
  render_vp(p, {a});
  expect(name, want);
}

// Fragment program: R1 = a, R2 = b, R3 = c (literals); R0 = OP(R1, R2, R3)
void frag_run(const std::vector<std::pair<u32, std::vector<u32>>>& ops, V4 a, V4 b, V4 c) {
  H->set_surface(0x100000, 4 * 4, 4, 4);
  H->method(NV4097_SET_COLOR_CLEAR_VALUE, 0);
  H->method(NV4097_CLEAR_SURFACE, 0xF0);
  H->upload_vp({vp_mov_input(0, 0), vp_mov_const(1, 0, true)}, 1);
  H->vp_const(0, 0, 0, 0, 0);
  FpWords f;
  fp_inst(f, fdst(0x01, 1, kXYZW, false), fsrc(2), fsrc12(0), fsrc12(0), 0, a.v);
  fp_inst(f, fdst(0x01, 2, kXYZW, false), fsrc(2), fsrc12(0), fsrc12(0), 0, b.v);
  fp_inst(f, fdst(0x01, 3, kXYZW, false), fsrc(2), fsrc12(0), fsrc12(0), 0, c.v);
  for (size_t i = 0; i < ops.size(); ++i) {
    // ops[i].second: {dst word, src0, src1, src2, opcode_hi}
    const auto& w = ops[i].second;
    fp_inst(f, w[0], w[1], w[2], w[3], w[4]);
  }
  H->use_fp(f);
  const u32 v = H->alloc_data(48);
  H->put_floats(v, {-1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1});
  H->array(0, VTX_F, 4, 16, v);
  H->draw_arrays(5, 0, 3);
  H->submit();
}
void frag_case(const char* name, u32 op, V4 a, V4 b, V4 c, V4 want, const char* s0 = "xyzw", bool sat = false, u32 scale = 0) {
  const u32 hi = op >> 6;
  u32 s1 = fsrc12(0, 2) | (scale << 28);
  frag_run({{op, {fdst(op, 0, kXYZW, true, 0, 0, sat), fsrc(0, 1, s0), s1, fsrc12(0, 3), hi}}}, a, b, c);
  expect(name, want);
}

}  // namespace

int main() {
  Harness h;
  std::string why;
  if (!h.init(why)) {
    std::printf("SKIP: no OpenGL 4.3 context could be created (%s)\n", why.c_str());
    return 77;
  }
  H = &h;
  const V4 Z{{0, 0, 0, 0}};

  // ---------------------------------------------------------------- vertex vector ops
  vec_case("vp MOV", 1, {{0.2f, 0.4f, 0.6f, 0.8f}}, Z, Z, {{0.2f, 0.4f, 0.6f, 0.8f}});
  vec_case("vp MOV swizzle", 1, {{0.2f, 0.4f, 0.6f, 0.8f}}, Z, Z, {{0.8f, 0.6f, 0.4f, 0.2f}}, "wzyx");
  vec_case("vp MUL", 2, {{0.2f, 0.4f, 0.6f, 0.8f}}, {{0.5f, 0.1f, 0.9f, 0.5f}}, Z, {{0.1f, 0.04f, 0.54f, 0.4f}});
  vec_case("vp ADD (src0 + src2)", 3, {{0.2f, 0.4f, 0.6f, 0.8f}}, Z, {{0.1f, 0.1f, 0.1f, 0.1f}}, {{0.3f, 0.5f, 0.7f, 0.9f}});
  vec_case("vp MAD", 4, {{0.2f, 0.4f, 0.6f, 0.8f}}, {{0.5f, 0.1f, 0.9f, 0.5f}}, {{0.1f, 0.1f, 0.1f, 0.1f}}, {{0.2f, 0.14f, 0.64f, 0.5f}});
  vec_case("vp DP3", 5, {{0.2f, 0.4f, 0.6f, 0.8f}}, {{0.5f, 0.1f, 0.5f, 0.8f}}, Z, {{0.44f, 0.44f, 0.44f, 0.44f}});
  vec_case("vp DPH", 6, {{0.2f, 0.4f, 0.6f, 0.0f}}, {{0.5f, 0.1f, 0.5f, 0.3f}}, Z, {{0.74f, 0.74f, 0.74f, 0.74f}});
  vec_case("vp DP4", 7, {{0.1f, 0.2f, 0.3f, 0.4f}}, {{0.5f, 0.5f, 0.5f, 0.5f}}, Z, {{0.5f, 0.5f, 0.5f, 0.5f}});
  vec_case("vp DST", 8, {{0.0f, 0.4f, 0.6f, 0.0f}}, {{0.0f, 0.5f, 0.0f, 0.7f}}, Z, {{1.0f, 0.2f, 0.6f, 0.7f}});
  vec_case("vp MIN", 9, {{0.2f, 0.6f, 0.5f, 0.9f}}, {{0.5f, 0.4f, 0.5f, 1.0f}}, Z, {{0.2f, 0.4f, 0.5f, 0.9f}});
  vec_case("vp MAX", 10, {{0.2f, 0.6f, 0.5f, 0.9f}}, {{0.5f, 0.4f, 0.5f, 1.0f}}, Z, {{0.5f, 0.6f, 0.5f, 1.0f}});
  const V4 sa{{0.2f, 0.6f, 0.5f, 0.9f}}, sb{{0.5f, 0.4f, 0.5f, 1.0f}};
  vec_case("vp SLT", 11, sa, sb, Z, {{1, 0, 0, 1}});
  vec_case("vp SGE", 12, sa, sb, Z, {{0, 1, 1, 0}});
  vec_case("vp FRC", 14, {{1.25f, 2.5f, 0.75f, 3.0f}}, Z, Z, {{0.25f, 0.5f, 0.75f, 0.0f}});
  vec_case("vp FLR", 15, {{0.3f, 0.9f, 1.2f, 2.5f}}, Z, Z, {{0, 0, 1, 1}});
  vec_case("vp SEQ", 16, sa, sb, Z, {{0, 0, 1, 0}});
  vec_case("vp SFL", 17, sa, sb, Z, {{0, 0, 0, 0}});
  vec_case("vp SGT", 18, sa, sb, Z, {{0, 1, 0, 0}});
  vec_case("vp SLE", 19, sa, sb, Z, {{1, 0, 1, 1}});
  vec_case("vp SNE", 20, sa, sb, Z, {{1, 1, 0, 1}});
  vec_case("vp STR", 21, sa, sb, Z, {{1, 1, 1, 1}});
  vec_case("vp SSG", 22, {{0.5f, -0.5f, 0.0f, 2.0f}}, Z, Z, {{1, 0, 0, 1}});
  // ---------------------------------------------------------------- vertex scalar ops
  sca_case("vp sca MOV", 1, {{0.3f, 0, 0, 0}}, {{0.3f, 0.3f, 0.3f, 0.3f}});
  sca_case("vp sca RCP", 2, {{4.0f, 0, 0, 0}}, {{0.25f, 0.25f, 0.25f, 0.25f}});
  sca_case("vp sca RSQ", 4, {{4.0f, 0, 0, 0}}, {{0.5f, 0.5f, 0.5f, 0.5f}});
  sca_case("vp sca EX2", 14, {{-1.0f, 0, 0, 0}}, {{0.5f, 0.5f, 0.5f, 0.5f}});
  sca_case("vp sca LG2", 13, {{2.0f, 0, 0, 0}}, {{1, 1, 1, 1}});
  sca_case("vp sca SIN", 15, {{0.0f, 0, 0, 0}}, {{0, 0, 0, 0}});
  sca_case("vp sca COS", 16, {{0.0f, 0, 0, 0}}, {{1, 1, 1, 1}});

  // ---------------------------------------------------------------- fragment ops
  const V4 A{{0.2f, 0.4f, 0.6f, 0.8f}}, B{{0.5f, 0.1f, 0.9f, 0.5f}}, C{{0.1f, 0.1f, 0.1f, 0.1f}};
  frag_case("fp MOV", 0x01, A, B, C, A);
  frag_case("fp MOV swizzle", 0x01, A, B, C, {{0.8f, 0.6f, 0.4f, 0.2f}}, "wzyx");
  frag_case("fp MUL", 0x02, A, B, C, {{0.1f, 0.04f, 0.54f, 0.4f}});
  frag_case("fp ADD", 0x03, A, B, C, {{0.7f, 0.5f, 1.5f, 1.3f}});
  frag_run({{0x04, {fdst(0x04, 0, kXYZW, true), fsrc(0, 1), fsrc12(0, 2), fsrc12(0, 3), 0}}}, A, B, C);
  expect("fp MAD", {{0.2f, 0.14f, 0.64f, 0.5f}});
  frag_case("fp DP3", 0x05, A, {{0.5f, 0.1f, 0.5f, 0.8f}}, C, {{0.44f, 0.44f, 0.44f, 0.44f}});
  frag_case("fp DP4", 0x06, {{0.1f, 0.2f, 0.3f, 0.4f}}, {{0.5f, 0.5f, 0.5f, 0.5f}}, C, {{0.5f, 0.5f, 0.5f, 0.5f}});
  frag_case("fp DST", 0x07, {{0.0f, 0.4f, 0.6f, 0.0f}}, {{0.0f, 0.5f, 0.0f, 0.7f}}, C, {{1.0f, 0.2f, 0.6f, 0.7f}});
  frag_case("fp MIN", 0x08, sa, sb, C, {{0.2f, 0.4f, 0.5f, 0.9f}});
  frag_case("fp MAX", 0x09, sa, sb, C, {{0.5f, 0.6f, 0.5f, 1.0f}});
  frag_case("fp SLT", 0x0A, sa, sb, C, {{1, 0, 0, 1}});
  frag_case("fp SGE", 0x0B, sa, sb, C, {{0, 1, 1, 0}});
  frag_case("fp SLE", 0x0C, sa, sb, C, {{1, 0, 1, 1}});
  frag_case("fp SGT", 0x0D, sa, sb, C, {{0, 1, 0, 0}});
  frag_case("fp SNE", 0x0E, sa, sb, C, {{1, 1, 0, 1}});
  frag_case("fp SEQ", 0x0F, sa, sb, C, {{0, 0, 1, 0}});
  frag_case("fp FRC", 0x10, {{1.25f, 2.5f, 0.75f, 3.0f}}, B, C, {{0.25f, 0.5f, 0.75f, 0.0f}});
  frag_case("fp FLR", 0x11, {{0.3f, 0.9f, 1.2f, 2.5f}}, B, C, {{0, 0, 1, 1}});
  frag_case("fp RCP", 0x1A, {{4.0f, 0, 0, 0}}, B, C, {{0.25f, 0.25f, 0.25f, 0.25f}});
  frag_case("fp RSQ", 0x1B, {{4.0f, 0, 0, 0}}, B, C, {{0.5f, 0.5f, 0.5f, 0.5f}});
  frag_case("fp EX2", 0x1C, {{-1.0f, 0, 0, 0}}, B, C, {{0.5f, 0.5f, 0.5f, 0.5f}});
  frag_case("fp LG2", 0x1D, {{2.0f, 0, 0, 0}}, B, C, {{1, 1, 1, 1}});
  frag_case("fp LIT", 0x1E, {{0.5f, 0.5f, 0.0f, 1.0f}}, B, C, {{1.0f, 0.5f, 0.5f, 1.0f}});
  frag_run({{0x1F, {fdst(0x1F, 0, kXYZW, true), fsrc(0, 1), fsrc12(0, 2), fsrc12(0, 3), 0}}}, {{0.25f, 0.25f, 0.25f, 0.25f}}, {{1.0f, 0.8f, 0.4f, 0.0f}}, {{0.0f, 0.4f, 0.4f, 0.8f}});
  expect("fp LRP (src2 + src0 * (src1 - src2))", {{0.25f, 0.5f, 0.4f, 0.6f}});
  frag_case("fp STR", 0x20, A, B, C, {{1, 1, 1, 1}});
  frag_case("fp SFL", 0x21, A, B, C, {{0, 0, 0, 0}});
  frag_case("fp SIN", 0x23, {{0.0f, 0, 0, 0}}, B, C, {{0, 0, 0, 0}});
  frag_case("fp COS", 0x22, {{0.0f, 0, 0, 0}}, B, C, {{1, 1, 1, 1}});
  frag_case("fp POW", 0x26, {{0.5f, 0, 0, 0}}, {{2.0f, 0, 0, 0}}, C, {{0.25f, 0.25f, 0.25f, 0.25f}});
  frag_case("fp DP2", 0x38, {{0.5f, 0.5f, 9, 9}}, {{0.5f, 0.2f, 9, 9}}, C, {{0.35f, 0.35f, 0.35f, 0.35f}});
  frag_case("fp DIV", 0x3A, {{0.4f, 0.2f, 0.1f, 0.8f}}, {{2.0f, 0, 0, 0}}, C, {{0.2f, 0.1f, 0.05f, 0.4f}});
  frag_case("fp NRM", 0x39, {{3.0f, 0.0f, 4.0f, 0.0f}}, B, C, {{0.6f, 0.0f, 0.8f, 0.8f}});
  // pack / unpack round trip: PK2 (half pair) then UP2
  frag_run({{0x24, {fdst(0x24, 4, kXYZW, false), fsrc(0, 1), fsrc12(0, 2), fsrc12(0, 3), 0}}, {0x25, {fdst(0x25, 0, kXYZW, true), fsrc(0, 4), fsrc12(0, 2), fsrc12(0, 3), 0}}}, {{0.25f, 0.75f, 0, 0}}, B, C);
  expect("fp PK2 / UP2", {{0.25f, 0.75f, 0.25f, 0.75f}});
  // ---------------------------------------------------------------- modifiers
  frag_case("fp saturate", 0x03, {{0.7f, -0.5f, 0.2f, 2.0f}}, {{0.7f, 0.2f, 0.2f, 0.0f}}, C, {{1.0f, 0.0f, 0.4f, 1.0f}}, "xyzw", true);
  frag_case("fp scale *2", 0x02, {{0.1f, 0.2f, 0.3f, 0.4f}}, {{1, 1, 1, 1}}, C, {{0.2f, 0.4f, 0.6f, 0.8f}}, "xyzw", false, 1);
  frag_case("fp scale /2", 0x02, {{0.2f, 0.4f, 0.6f, 0.8f}}, {{1, 1, 1, 1}}, C, {{0.1f, 0.2f, 0.3f, 0.4f}}, "xyzw", false, 5);
  frag_run({{0x01, {fdst(0x01, 0, kXYZW, true), fsrc(0, 1, "xyzw", true, true), fsrc12(0, 2), fsrc12(0, 3), 0}}}, {{-0.2f, 0.4f, -0.6f, 0.8f}}, B, C);
  expect("fp source abs then negate", {{0.0f, 0.0f, 0.0f, 0.0f}});  // -abs(x) is negative: clamped to 0
  frag_run({{0x01, {fdst(0x01, 0, kXYZW, true), fsrc(0, 1, "xyzw", false, true), fsrc12(0, 2), fsrc12(0, 3), 0}}}, {{-0.2f, 0.4f, -0.6f, 0.8f}}, B, C);
  expect("fp source abs", {{0.2f, 0.4f, 0.6f, 0.8f}});
  // write mask: R0 initialised to a, then MOV R0.xz = b
  frag_run({{0x01, {fdst(0x01, 0, kXYZW, false), fsrc(0, 1), fsrc12(0, 2), fsrc12(0, 3), 0}}, {0x01, {fdst(0x01, 0, 0xA /* x z */, true), fsrc(0, 2), fsrc12(0, 2), fsrc12(0, 3), 0}}}, A, B, C);
  expect("fp write mask", {{0.5f, 0.4f, 0.9f, 0.8f}});
  // fp16 registers: MOV H0, a (not the output registers in fp32 mode, R0 stays zero) then MOV R0, H0
  frag_run({{0x01, {fdst(0x01, 4, kXYZW, false, 0, 0, false, true), fsrc(0, 1), fsrc12(0, 2), fsrc12(0, 3), 0}}, {0x01, {fdst(0x01, 0, kXYZW, true), fsrc(0, 4) | (1u << 8), fsrc12(0, 2), fsrc12(0, 3), 0}}}, A, B, C);
  expect("fp half registers", A);
  // condition codes: SLT writes CC (no destination); the following MOV runs only where the condition holds (less than: xyzw tests per lane)
  {
    // SLT with set_cond: R0 = (a < b), CC0 = R0 ; then MOV R0 = c under (GT) mask
    FpWords f;
    (void)f;
    const u32 setc = fdst(0x0A, 5, kXYZW, false) | (1u << 8);  // SLT R5, set CC0
    // conditional MOV R0.xyzw = b where CC0 > 0 : exec flags gr only (bit 20), condition swizzle xyzw
    u32 s0 = fsrc(0, 2);
    s0 = (s0 & ~(7u << 18)) | (1u << 20);
    frag_run({{0x0A, {setc, fsrc(0, 1), fsrc12(0, 2), fsrc12(0, 3), 0}}, {0x01, {fdst(0x01, 0, kXYZW, true), s0, fsrc12(0, 2), fsrc12(0, 3), 0}}}, sa, sb, C);
    // CC0 = SLT(sa, sb) = (1,0,0,1): only lanes x and w take the move of b = (0.5,0.4,0.5,1.0)
    expect("fp condition code", {{0.5f, 0.0f, 0.0f, 1.0f}});
  }
  // KIL: kill every fragment when the condition (always) holds: nothing is drawn
  frag_run({{0x12, {fdst(0x12, 0, 0, false), fsrc(0), fsrc12(0), fsrc12(0), 0}}, {0x01, {fdst(0x01, 0, kXYZW, true), fsrc(0, 1), fsrc12(0, 2), fsrc12(0, 3), 0}}}, A, B, C);
  expect("fp KIL", {{0, 0, 0, 0}});

  // per-texture-unit control register arrays: every element is a known register (0x0B60 is the ninth TEX_COORD_CONTROL; an element
  // outside the table used to abort the run with "not a known RSX method")
  h.method_vec(NV4097_SET_TEXTURE_CONTROL2, std::vector<u32>(16, 0));
  h.method_vec(NV4097_SET_TEX_COORD_CONTROL, std::vector<u32>(10, 0));
  h.submit();

  const auto unimpl = h.gpu->unimplemented_methods();
  for (const auto& u : unimpl) std::fprintf(stderr, "unimplemented method used by a test: %s\n", u.c_str());
  CHECK(unimpl.empty());
  std::printf("%d op cases\n", checked);
  return TEST_RESULT();
}
