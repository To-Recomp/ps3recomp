// Shader microcode front ends: instruction decoding of hand assembled programs and the diagnostics for unsupported ones.
#include <cstring>

#include "rsx_harness.hpp"
#include "rsx_program.hpp"

using namespace rsxtest;

// The fragment program memory image: every 32 bit word big endian with its 16 bit halves exchanged.
static std::vector<u8> fp_image(const FpWords& f) {
  std::vector<u8> m;
  for (u32 w : f.w) {
    const u32 s = (w << 16) | (w >> 16);
    m.push_back(static_cast<u8>(s >> 24)); m.push_back(static_cast<u8>(s >> 16)); m.push_back(static_cast<u8>(s >> 8)); m.push_back(static_cast<u8>(s));
  }
  return m;
}

static bool contains(const std::string& s, const char* t) { return s.find(t) != std::string::npos; }

int main() {
  // ---- the half word exchange: a MOV R0, COL0 whose destination word is 0x01000209... (end|dest 0|mask xyzw|attr 1|opcode MOV)
  {
    FpWords f;
    fp_inst(f, fdst(0x01, 0, kXYZW, true, 1), fsrc(1), fsrc12(0), fsrc12(0));
    const u32 w0 = f.w[0];
    CHECK_EQ(w0, 0x01001E01u | (1u << 13));  // opcode 1 at bit 24, mask xyzw bits 9..12 = 0x1E00, attr 1 at bit 13, end bit 0
    const auto img = fp_image(f);
    // memory bytes of word 0: the halves of 0x01003E01 exchanged -> 3E 01 01 00
    CHECK_EQ(img[0], 0x3Eu); CHECK_EQ(img[1], 0x01u); CHECK_EQ(img[2], 0x01u); CHECK_EQ(img[3], 0x00u);
    FpProgram p;
    std::string err;
    CHECK(parse_fragment_program(img.data(), img.size(), p, err));
    CHECK_EQ(p.inst.size(), 1u);
    CHECK_EQ(p.inst[0].opcode, 1u);
    CHECK_EQ(p.inst[0].w[0], w0);
    CHECK_EQ(p.length_bytes, 16u);
    CHECK(p.literal_offsets.empty());
  }
  // ---- literal constants follow their instruction; a NOP with a constant source masks the next unit off
  {
    FpWords f;
    const float lit[4] = {1, 2, 3, 4};
    fp_inst(f, fdst(0x01, 1, kXYZW, false), fsrc(2), fsrc12(0), fsrc12(0), 0, lit);
    fp_inst(f, fdst(0x00, 0, 0, false), fsrc(2), fsrc12(0), fsrc12(0), 0, lit);  // NOP using a constant: its data unit is skipped
    fp_inst(f, fdst(0x01, 0, kXYZW, true), fsrc(0, 1), fsrc12(0), fsrc12(0));
    const auto img = fp_image(f);
    FpProgram p;
    std::string err;
    CHECK(parse_fragment_program(img.data(), img.size(), p, err));
    CHECK_EQ(p.inst.size(), 2u);                 // the NOP is not an instruction
    CHECK_EQ(p.inst[0].pc, 0u);
    CHECK_EQ(p.inst[1].pc, 4u);                  // after MOV (2 units) and NOP + data (2 units)
    CHECK_EQ(p.literal_offsets.size(), 1u);
    CHECK_EQ(p.literal_offsets[0], 16u);
    CHECK_EQ(p.length_bytes, 5u * 16);
    // the literal value is decoded back
    float v;
    std::memcpy(&v, &p.inst[0].lit[1], 4);
    CHECK(v == 2.0f);
  }
  // ---- no END instruction -> error
  {
    FpWords f;
    fp_inst(f, fdst(0x01, 0, kXYZW, false), fsrc(1), fsrc12(0), fsrc12(0));
    const auto img = fp_image(f);
    FpProgram p;
    std::string err;
    CHECK(!parse_fragment_program(img.data(), img.size(), p, err));
    CHECK(contains(err, "END"));
  }
  // ---- fragment translation: structure and diagnostics
  {
    FpWords f;
    fp_inst(f, fdst(0x17, 0, kXYZW, true, 4, 2), fsrc(1), fsrc12(0), fsrc12(0));  // TEX R0, TEX0, tex2
    const auto img = fp_image(f);
    FpProgram p;
    std::string err;
    CHECK(parse_fragment_program(img.data(), img.size(), p, err));
    FpTranslateState st;
    FpTranslation out;
    CHECK(!translate_fragment_program(p, st, out, err));  // unit 2 has no texture bound
    CHECK(contains(err, "texture unit 2"));
    st.tex_dim[2] = 2;
    CHECK(translate_fragment_program(p, st, out, err));
    CHECK_EQ(out.tex_used, 4u);
    CHECK(contains(out.glsl, "uniform sampler2D tex2;"));
    CHECK(contains(out.glsl, "texture(tex2, (v_tex0).xy)"));
    CHECK_EQ(fragment_program_texture_mask(p), 4u);
    st.tex_dim[2] = 4;
    CHECK(translate_fragment_program(p, st, out, err));
    CHECK(contains(out.glsl, "uniform samplerCube tex2;"));
    CHECK(contains(out.glsl, "(v_tex0).xyz"));
    st.tex_dim[2] = 2;
    st.tex_unnormalised = 4;
    CHECK(translate_fragment_program(p, st, out, err));
    CHECK(contains(out.glsl, "textureSize(tex2, 0)"));
  }
  {
    FpWords f;
    fp_inst(f, fdst(0x2B /*BEM*/, 0, kXYZW, true), fsrc(0), fsrc12(0), fsrc12(0));
    const auto img = fp_image(f);
    FpProgram p;
    std::string err;
    CHECK(parse_fragment_program(img.data(), img.size(), p, err));
    FpTranslation out;
    CHECK(!translate_fragment_program(p, FpTranslateState(), out, err));
    CHECK(contains(err, "unknown fragment program opcode"));
  }
  // ---- fragment flow control: IFE with else, LOOP
  {
    FpWords f;
    // 0: IFE (condition always true), else at unit 3, end at unit 4; offsets are in words (unit * 4); opcode 0x42 needs word 2 bit 31
    fp_inst(f, fdst(0x42, 0, 0, false), fsrc(0), 3u * 4, 4u * 4, 1);
    fp_inst(f, fdst(0x01, 0, kXYZW, false), fsrc(0, 1), fsrc12(0), fsrc12(0));  // 1: then
    fp_inst(f, fdst(0x00, 0, 0, false), fsrc(0), fsrc12(0), fsrc12(0));          // 2: padding NOP
    fp_inst(f, fdst(0x01, 0, kXYZW, true), fsrc(0, 2), fsrc12(0), fsrc12(0));   // 3: else (end of program flag on the last one)
    fp_inst(f, fdst(0x01, 3, kXYZW, true), fsrc(0, 2), fsrc12(0), fsrc12(0));   // 4: after the if
    const auto img = fp_image(f);
    FpProgram p;
    std::string err;
    CHECK(parse_fragment_program(img.data(), img.size(), p, err));
    CHECK_EQ(p.inst[0].opcode, 0x42u);
    FpTranslation out;
    CHECK(translate_fragment_program(p, FpTranslateState(), out, err));
    CHECK(contains(out.glsl, "if (true) {"));
    CHECK(contains(out.glsl, "} else {"));
  }
  {
    FpWords f;
    fp_inst(f, fdst(0x43, 0, 0, false), fsrc(0), 5u << 2, 2u * 4, 1);  // LOOP 5 iterations, end at unit 2
    fp_inst(f, fdst(0x01, 0, kXYZW, false), fsrc(0, 1), fsrc12(0), fsrc12(0));
    fp_inst(f, fdst(0x01, 0, kXYZW, true), fsrc(0, 1), fsrc12(0), fsrc12(0));
    const auto img = fp_image(f);
    FpProgram p;
    std::string err;
    CHECK(parse_fragment_program(img.data(), img.size(), p, err));
    FpTranslation out;
    CHECK(translate_fragment_program(p, FpTranslateState(), out, err));
    CHECK(contains(out.glsl, "< 5;"));
  }
  // ---- vertex programs
  {
    std::vector<u32> w;
    auto add = [&](const VpInst& i) { w.insert(w.end(), i.w, i.w + 4); };
    add(vp_mov_input(0, 0));
    add(vp_mov_const(1, 3, true));
    VpTranslateState st;
    st.output_mask = 1;
    VpTranslation out;
    std::string err;
    CHECK(translate_vertex_program(w.data(), 2, st, out, err));
    CHECK_EQ(out.inputs_read, 1u);
    CHECK(contains(out.glsl, "in vec4 in_attr0;"));
    CHECK(contains(out.glsl, "vc[3]"));
    CHECK(contains(out.glsl, "v_col0 = O[1];"));
    CHECK(contains(out.glsl, "v_col1 = vec4(0.0, 0.0, 0.0, 1.0);"));  // not in the output mask
    // an END-less program ends where the sources stop being valid (all zero words)
    w.resize(16, 0);
    w[7] = 0;
    CHECK(translate_vertex_program(w.data(), 4, st, out, err));
    // unsupported scalar opcodes are named
    std::vector<u32> w2;
    auto add2 = [&](const VpInst& i) { w2.insert(w2.end(), i.w, i.w + 4); };
    add2(vp(0, vsrc(1), vsrc(1), vsrc(1), 0, 0, 0x1F, 0, true, 0x0A /*CAL*/));
    CHECK(!translate_vertex_program(w2.data(), 1, st, out, err));
    CHECK(contains(err, "CAL"));
    w2.clear();
    add2(vp(0x17 /*undefined vector opcode*/, vsrc(1), vsrc(1), vsrc(1), 0, 0, 0, kXYZW, true));
    CHECK(!translate_vertex_program(w2.data(), 1, st, out, err));
    CHECK(contains(err, "unknown vertex program vector opcode"));
    // indexed constants and a branch (BRI to instruction 2 when the condition holds)
    w2.clear();
    VpInst idx = vp_mov_const(1, 5, false);
    idx.w[3] |= 2;  // d3.index_const
    add2(vp_mov_input(0, 0));
    add2(idx);
    add2(vp(0, vsrc(1), vsrc(1), vsrc(1, 0, "xxxx"), 0, 0, 0x1F, 0, false, 0x09 /*BRI: the address bits alias the upper bits of src2, so src2 uses an all x swizzle*/));
    add2(vp_mov_const(1, 0, true));
    st.output_mask = 1;
    // BRI target 3: d3[29:31] low 3 bits = 3
    w2[2 * 4 + 3] |= 3u << 29;
    CHECK(translate_vertex_program(w2.data(), 4, st, out, err));
    CHECK(out.indexed_constants);
    CHECK(contains(out.glsl, "jump_position"));
    CHECK(contains(out.glsl, "A[0]."));
  }
  return TEST_RESULT();
}
