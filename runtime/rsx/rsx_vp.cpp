// NV40 vertex program -> GLSL 4.30.
//
// Instruction (4 words d0..d3) layout, LSB first:
//   d0: [0:1] address swizzle  [2:9] condition swizzle w,z,y,x  [10:12] cond  [13] cond test  [14] cond update 0  [15:20] vec dest temp
//       [21] [22] [23] abs of src0 src1 src2  [24] address register select  [25] condition register select  [26] saturate
//       [27] indexed input  [29] cond update 1  [30] vec result goes to the output register (else the scalar op does)
//   d1: [0:7] src0 high  [8:11] input attribute  [12:21] constant index  [22:26] vector opcode  [27:31] scalar opcode
//   d2: [0:5] src2 high  [6:22] src1  [23:31] src0 low   (tex unit in [8:9] for TXL)
//   d3: [0] end  [1] indexed constant  [2:6] output register  [7:12] scalar dest temp  [13:16] vec write mask w,z,y,x
//       [17:20] scalar write mask w,z,y,x  [21:31] src2 low;  branches: [23:27] branch bit index [28] brb polarity [29:31] address low
// A source is 17 bits: [0:1] type (1 temp, 2 input, 3 constant) [2:7] temp index [8:15] swizzle w,z,y,x [16] negate.
#include <algorithm>
#include <cstdio>
#include <set>

#include "rsx_program.hpp"

namespace ps3rt::rsx {
namespace {

struct Vp {
  u32 d0, d1, d2, d3;
  u32 vec_op() const { return (d1 >> 22) & 31; }
  u32 sca_op() const { return (d1 >> 27) & 31; }
  u32 src(int n) const {
    if (n == 0) return ((d1 & 0xFF) << 9) | (d2 >> 23);
    if (n == 1) return (d2 >> 6) & 0x1FFFF;
    return ((d2 & 0x3F) << 11) | (d3 >> 21);
  }
  u32 cond() const { return (d0 >> 10) & 7; }
  bool cond_test() const { return (d0 >> 13) & 1; }
  u32 dst_tmp() const { return (d0 >> 15) & 0x3F; }
  u32 out_reg() const { return (d3 >> 2) & 0x1F; }
  u32 sca_tmp() const { return (d3 >> 7) & 0x3F; }
  bool end() const { return d3 & 1; }
  u32 addr() const { return (((d0 >> 23) & 1) << 9) | ((d2 & 0x3F) << 3) | (d3 >> 29); }
};

std::string mask_str(const Vp& v, bool sca) {
  const u32 m = sca ? (v.d3 >> 17) & 15 : (v.d3 >> 13) & 15;  // bit3 = x ... bit0 = w
  std::string s;
  if (m & 8) s += 'x';
  if (m & 4) s += 'y';
  if (m & 2) s += 'z';
  if (m & 1) s += 'w';
  return s.empty() ? "xyzw" : s;
}

const char* kSw = "xyzw";

struct Gen {
  const Vp* v = nullptr;
  u32 inputs = 0, vtex = 0;
  bool indexed = false;
  std::string err;
  const VpTranslateState* st = nullptr;

  std::string src(int n) {
    const u32 s = v->src(n);
    const u32 type = s & 3, tmp = (s >> 2) & 0x3F;
    std::string e;
    if (type == 1) {
      e = "R[" + std::to_string(tmp) + "]";
    } else if (type == 2) {
      const u32 in = (v->d1 >> 8) & 15;
      if ((v->d0 >> 27) & 1) err = "vertex program reads an indexed input (d0.index_input)";
      inputs |= 1u << in;
      e = "in_attr" + std::to_string(in);
    } else {
      const u32 c = (v->d1 >> 12) & 0x3FF;
      if (!((v->d3 >> 1) & 1)) {
        e = c < kVertexConstCount ? "vc[" + std::to_string(c) + "]" : "vec4(0.)";
      } else {
        indexed = true;
        e = "vc[(A[" + std::to_string((v->d0 >> 24) & 1) + "]." + kSw[v->d0 & 3] + " + " + std::to_string(c) + ") & 511]";
      }
    }
    const char sw[5] = {kSw[(s >> 14) & 3], kSw[(s >> 12) & 3], kSw[(s >> 10) & 3], kSw[(s >> 8) & 3], 0};
    if (std::string(sw) != "xyzw") e += std::string(".") + sw;
    const bool abs = (v->d0 >> (21 + n)) & 1;
    if (abs) e = "abs(" + e + ")";
    if ((s >> 16) & 1) e = "-" + e;
    return e;
  }
  std::string cc() const { return "CC[" + std::to_string((v->d0 >> 25) & 1) + "]"; }
  std::string cond_bvec() const {
    static const char* ops[8] = {"lessThan", "lessThan", "equal", "lessThanEqual", "greaterThan", "notEqual", "greaterThanEqual", ""};
    const char sw[5] = {kSw[(v->d0 >> 8) & 3], kSw[(v->d0 >> 6) & 3], kSw[(v->d0 >> 4) & 3], kSw[(v->d0 >> 2) & 3], 0};
    const std::string c = cc() + "." + sw;
    return std::string(ops[v->cond()]) + "(" + c + ", vec4(0.)." + sw + ")";
  }
  // Statement(s) writing `val` (vec4 expression, ivec4 for ARL) to the destinations of the vector or scalar half.
  std::string write(bool sca, std::string val, bool arl, bool raw_vec = false) {
    std::string out;
    if (v->cond() == 0) return out;
    const std::string m = mask_str(*v, sca);
    const bool is_result = sca ? !((v->d0 >> 30) & 1) : ((v->d0 >> 30) & 1);
    const u32 tmp = sca ? v->sca_tmp() : v->dst_tmp();
    if (sca && !raw_vec) val = "vec4(" + val + ")";
    if (((v->d0 >> 26) & 1) && !arl) val = "clamp(" + val + ", 0.0, 1.0)";
    std::vector<std::string> targets;
    if (is_result && v->out_reg() != 0x1F) targets.push_back("O[" + std::to_string(v->out_reg() & 15) + "]");
    if (tmp != 0x3F) targets.push_back(arl ? "A[" + std::to_string(tmp & 1) + "]" : "R[" + std::to_string(tmp) + "]");
    else if (!is_result) targets.push_back(cc());
    if (v->out_reg() == 0x1F && tmp == 0x3F && !targets.size()) {
      if (((v->d0 >> 14) & 1) || ((v->d0 >> 29) & 1)) targets.push_back(cc());
      else return "// instruction without destination\n";
    }
    const bool predicated = v->cond_test() && v->cond() != 7;
    out += "{ " + std::string(arl ? "ivec4" : "vec4") + " t = " + val + ";";
    if (predicated) out += " bvec4 cm = " + cond_bvec() + ";";
    for (const auto& t : targets) {
      if (predicated) out += " " + t + "." + m + " = mix(" + t + "." + m + ", t." + m + ", cm." + m + ");";
      else out += " " + t + "." + m + " = t." + m + ";";
    }
    out += " }\n";
    return out;
  }
};

const char* kLit =
    "vec4 rsx_lit(vec4 s) {\n"
    "  float x = max(s.x, 0.0), y = max(s.y, 1e-10);\n"
    "  return vec4(1.0, x, x > 0.0 ? exp2(clamp(s.w, -127.9961, 127.9961) * log2(y)) : 0.0, 1.0);\n"
    "}\n";

}  // namespace

bool translate_vertex_program(const u32* words, u32 count, const VpTranslateState& st, VpTranslation& out, std::string& err) {
  if (st.start >= count) {
    err = "vertex program start " + std::to_string(st.start) + " beyond the loaded program";
    return false;
  }
  auto at = [&](u32 i) { return Vp{words[i * 4], words[i * 4 + 1], words[i * 4 + 2], words[i * 4 + 3]}; };
  auto valid_src = [&](const Vp& v) { return (v.src(0) & 3) && (v.src(1) & 3) && (v.src(2) & 3); };

  // pass 1: extent and branch targets
  std::set<u32> labels;
  u32 hi = st.start;
  auto find_end = [&](u32 from) {
    u32 i = from;
    for (; i < count; ++i) {
      const Vp v = at(i);
      if (!valid_src(v) || v.end()) break;
    }
    return std::min(i, count - 1);
  };
  hi = find_end(st.start);
  for (bool changed = true; changed;) {
    changed = false;
    for (u32 i = st.start; i <= hi; ++i) {
      const Vp v = at(i);
      if (!valid_src(v)) break;
      const u32 so = v.sca_op();
      if (so == 0x09 || so == 0x11) {  // BRI, BRB
        const u32 a = v.addr();
        if (a >= count) {
          err = "branch to instruction " + std::to_string(a) + " outside the vertex program";
          return false;
        }
        if (labels.insert(a).second && a > hi) {
          hi = find_end(a);
          changed = true;
        }
      } else if (so == 0x08) {
        err = "vertex program uses BRA (register addressed branch), not implemented";
        return false;
      } else if (so == 0x0A || so == 0x0B || so == 0x12 || so == 0x0C || so == 0x13 || so == 0x14) {
        static const char* nm[] = {"CAL", "CLI", "CLB", "RET", "PSH", "POP"};
        const int k = so == 0x0A ? 0 : so == 0x0B ? 1 : so == 0x12 ? 2 : so == 0x0C ? 3 : so == 0x13 ? 4 : 5;
        err = std::string("vertex program uses the scalar opcode ") + nm[k] + " (subroutines / stack), not implemented";
        return false;
      }
    }
  }
  u32 lo = st.start;
  if (!labels.empty()) lo = std::min(lo, *labels.begin());
  const bool branching = !labels.empty();
  std::vector<u32> label_list(labels.begin(), labels.end());
  if (std::find(label_list.begin(), label_list.end(), lo) == label_list.end()) label_list.insert(label_list.begin(), lo);
  auto label_index = [&](u32 a) { return static_cast<int>(std::find(label_list.begin(), label_list.end(), a) - label_list.begin()); };

  Gen g;
  g.st = &st;
  std::string body;
  std::string indent = "  ";
  if (branching) {
    body += "  int jump_position = " + std::to_string(label_index(st.start < lo ? lo : st.start == lo ? lo : (labels.count(st.start) ? st.start : lo))) + ";\n";
    // The entry is `start`: segments before it are skipped through jump_position, so start must be a label.
  }
  std::string seg_body;
  if (branching && !labels.count(st.start) && st.start != lo) {
    err = "vertex program start is not a branch target of a branching program";
    return false;
  }
  if (branching) {
    body.clear();
    body += "  int jump_position = " + std::to_string(label_index(st.start)) + ";\n  while (true) {\n  if (jump_position <= 0) {\n";
  }
  bool ended = false;
  for (u32 i = lo; i <= hi && !ended; ++i) {
    const Vp v = at(i);
    g.v = &v;
    if (branching && i != lo && labels.count(i)) body += "  }\n  if (jump_position <= " + std::to_string(label_index(i)) + ") {\n";
    bool program_end = false;
    std::string code;
    if (!valid_src(v)) {
      code += "  // source check failed: end of program\n";
      program_end = true;
    } else {
      const std::string s0 = g.src(0), s1 = g.src(1), s2 = g.src(2);
      const std::string fl = "vec4(1.0)";
      (void)fl;
      auto cmp = [&](const char* fn) { return "vec4(" + std::string(fn) + "(" + s0 + ", " + s1 + "))"; };
      switch (v.vec_op()) {
        case 0x00: break;
        case 0x01: code += g.write(false, s0, false); break;
        case 0x02: code += g.write(false, "(" + s0 + " * " + s1 + ")", false); break;
        case 0x03: code += g.write(false, "(" + s0 + " + " + s2 + ")", false); break;
        case 0x04: code += g.write(false, "(" + s0 + " * " + s1 + " + " + s2 + ")", false); break;
        case 0x05: code += g.write(false, "vec4(dot((" + s0 + ").xyz, (" + s1 + ").xyz))", false); break;
        case 0x06: code += g.write(false, "vec4(dot(vec4((" + s0 + ").xyz, 1.0), " + s1 + "))", false); break;
        case 0x07: code += g.write(false, "vec4(dot(" + s0 + ", " + s1 + "))", false); break;
        case 0x08: code += g.write(false, "vec4(1.0, (" + s0 + ").y * (" + s1 + ").y, (" + s0 + ").z, (" + s1 + ").w)", false); break;
        case 0x09: code += g.write(false, "min(" + s0 + ", " + s1 + ")", false); break;
        case 0x0A: code += g.write(false, "max(" + s0 + ", " + s1 + ")", false); break;
        case 0x0B: code += g.write(false, cmp("lessThan"), false); break;
        case 0x0C: code += g.write(false, cmp("greaterThanEqual"), false); break;
        case 0x0D: code += g.write(false, "ivec4(floor(" + s0 + "))", true); break;
        case 0x0E: code += g.write(false, "fract(" + s0 + ")", false); break;
        case 0x0F: code += g.write(false, "floor(" + s0 + ")", false); break;
        case 0x10: code += g.write(false, cmp("equal"), false); break;
        case 0x11: code += g.write(false, "vec4(0.0)", false); break;
        case 0x12: code += g.write(false, cmp("greaterThan"), false); break;
        case 0x13: code += g.write(false, cmp("lessThanEqual"), false); break;
        case 0x14: code += g.write(false, cmp("notEqual"), false); break;
        case 0x15: code += g.write(false, "vec4(1.0)", false); break;
        case 0x16: code += g.write(false, "sign(" + s0 + ")", false); break;
        case 0x19: {
          const u32 unit = (v.d2 >> 8) & 3;
          if (!st.tex_dim[unit]) {
            err = "vertex texture fetch from unit " + std::to_string(unit) + " that has no texture bound";
            return false;
          }
          g.vtex |= 1u << unit;
          const char* sw = st.tex_dim[unit] == 1 ? ".x" : st.tex_dim[unit] == 2 ? ".xy" : ".xyz";
          code += g.write(false, "textureLod(vtex" + std::to_string(unit) + ", (" + s0 + ")" + sw + ", 0.0)", false);
          break;
        }
        default:
          err = "unknown vertex program vector opcode 0x" + std::to_string(v.vec_op());
          return false;
      }
      const std::string x2 = "(" + s2 + ").x";
      switch (v.sca_op()) {
        case 0x00: break;
        case 0x01: code += g.write(true, x2, false); break;
        case 0x02: code += g.write(true, "1.0 / " + x2, false); break;
        case 0x03: code += g.write(true, "clamp(1.0 / " + x2 + ", 5.42101e-20, 1.884467e19)", false); break;
        case 0x04: code += g.write(true, "inversesqrt(max(abs(" + x2 + "), 1e-10))", false); break;
        case 0x05: code += g.write(true, "exp2(" + x2 + ")", false); break;
        case 0x06: code += g.write(true, "log2(max(abs(" + x2 + "), 1e-10))", false); break;
        case 0x07: code += g.write(true, "rsx_lit(" + s2 + ")", false, true); break;
        case 0x09: case 0x11: {
          std::string c;
          if (v.sca_op() == 0x09) {
            c = v.cond() == 7 ? "true" : v.cond() == 0 ? "false" : "any(" + g.cond_bvec() + ")";
          } else {
            const u32 bit = (v.d3 >> 23) & 31;
            c = "((transform_branch_bits & " + std::to_string(1u << bit) + "u) " + (((v.d3 >> 28) & 1) ? "!=" : "==") + " 0u)";
          }
          code += "  if (" + c + ") { jump_position = " + std::to_string(label_index(v.addr())) + "; continue; }\n";
          break;
        }
        case 0x0D: code += g.write(true, "log2(max(abs(" + x2 + "), 1e-10))", false); break;
        case 0x0E: code += g.write(true, "exp2(" + x2 + ")", false); break;
        case 0x0F: code += g.write(true, "sin(" + x2 + ")", false); break;
        case 0x10: code += g.write(true, "cos(" + x2 + ")", false); break;
        default:
          err = "unknown vertex program scalar opcode 0x" + std::to_string(v.sca_op());
          return false;
      }
      if (!g.err.empty()) {
        err = g.err;
        return false;
      }
    }
    body += code;
    if (program_end || v.end()) {
      if (branching) body += "  break;\n";
      ended = !branching || i >= hi;
      if (!branching) ended = true;
    }
  }
  if (branching) body += "  }\n  break;\n  }\n";

  // ---- assemble ----
  std::string s;
  s += "#version 430 core\n";
  s += "layout(std140, binding = " + std::to_string(kBindVsState) + ") uniform VsState { vec4 vp_scale; vec4 vp_bias; vec4 vs_misc; uvec4 vs_clip; };\n";
  s += "layout(std140, binding = " + std::to_string(kBindVsConst) + ") uniform VsConst { vec4 vc[512]; };\n";
  s += "#define transform_branch_bits vs_clip.y\n";
  for (u32 i = 0; i < 16; ++i)
    if (g.inputs & (1u << i)) s += "layout(location = " + std::to_string(i) + ") in vec4 in_attr" + std::to_string(i) + ";\n";
  const char* flat = st.flat_shading ? "flat " : "";
  s += std::string("layout(location = 0) ") + flat + "out vec4 v_col0;\nlayout(location = 1) " + flat + "out vec4 v_col1;\n";
  s += std::string("layout(location = 2) ") + flat + "out vec4 v_bfc0;\nlayout(location = 3) " + flat + "out vec4 v_bfc1;\n";
  s += "layout(location = 4) out vec4 v_fog;\n";
  for (int i = 0; i < 10; ++i) s += "layout(location = " + std::to_string(5 + i) + ") out vec4 v_tex" + std::to_string(i) + ";\n";
  for (u32 i = 0; i < 4; ++i)
    if (g.vtex & (1u << i)) {
      const char* t = st.tex_dim[i] == 1 ? "sampler1D" : st.tex_dim[i] == 2 ? "sampler2D" : st.tex_dim[i] == 3 ? "sampler3D" : "samplerCube";
      s += "layout(binding = " + std::to_string(16 + i) + ") uniform " + t + " vtex" + std::to_string(i) + ";\n";
    }
  s += kLit;
  s += "void main() {\n  vec4 R[64]; for (int i = 0; i < 64; ++i) R[i] = vec4(0.0);\n";
  s += "  vec4 O[16]; for (int i = 0; i < 16; ++i) O[i] = vec4(0.0, 0.0, 0.0, 1.0);\n";
  s += "  ivec4 A[2] = ivec4[2](ivec4(0), ivec4(0)); vec4 CC[2] = vec4[2](vec4(0.0), vec4(0.0));\n";
  s += body;
  const u32 om = st.output_mask;
  auto bit = [&](int b) { return ((om >> b) & 1) != 0; };
  auto out_or = [&](bool on, const char* reg) { return on ? std::string(reg) : std::string("vec4(0.0, 0.0, 0.0, 1.0)"); };
  s += "  v_col0 = " + out_or(bit(0) || bit(2), "O[1]") + ";\n";
  s += "  v_col1 = " + out_or(bit(1) || bit(3), "O[2]") + ";\n";
  s += "  v_bfc0 = " + out_or(bit(2), "O[3]") + ";\n";
  s += "  v_bfc1 = " + out_or(bit(3), "O[4]") + ";\n";
  s += "  v_fog = " + out_or(bit(4), "O[5].xxxx") + ";\n";
  for (int i = 0; i < 8; ++i) s += "  v_tex" + std::to_string(i) + " = " + out_or(bit(14 + i), ("O[" + std::to_string(7 + i) + "]").c_str()) + ";\n";
  s += "  v_tex8 = " + out_or(bit(12), "O[15]") + ";\n";
  s += "  v_tex9 = " + out_or(bit(13), "O[6]") + ";\n";
  s += "  vec4 p = O[0];\n";
  s += "  gl_Position = vec4(p.x * vp_scale.x + p.w * vp_bias.x, p.y * vp_scale.y + p.w * vp_bias.y, p.z * vp_scale.z + p.w * vp_bias.z, p.w);\n";
  for (int i = 0; i < 6; ++i) {
    if (!bit(6 + i)) continue;
    const char* reg = i < 3 ? "O[5]" : "O[6]";
    const char comp = "yzw"[i % 3];
    s += "  { uint c = (vs_clip.x >> " + std::to_string(2 * i) + ") & 3u; gl_ClipDistance[" + std::to_string(i) + "] = c != 0u ? " + reg + "." + comp + " * (float(c) - 1.0) : 0.5; }\n";
  }
  s += "  gl_PointSize = " + std::string(bit(5) ? "O[6].x" : "vs_misc.x") + ";\n";
  s += "}\n";
  out.glsl = s;
  out.inputs_read = g.inputs;
  out.vtex_used = g.vtex;
  out.indexed_constants = g.indexed;
  out.clip_planes = (om >> 6) & 0x3F;
  return true;
}

}  // namespace ps3rt::rsx
