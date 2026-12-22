// NV40 fragment program -> GLSL 4.30. See rsx_program.hpp for the memory layout of the ucode.
//
// Decoded word fields (after the half word exchange), LSB first:
//   w0: [0] end [1:6] dest register [7] fp16 dest [8] set condition [9:12] write mask x,y,z,w [13:16] input attribute [17:20] texture unit
//       [21] _bx2 [22:23] precision [24:29] opcode [30] no destination [31] saturate
//   w1 (src0): [0:1] type (0 temp, 1 input, 2 constant) [2:7] register [8] fp16 [9:16] swizzle x,y,z,w [17] neg [18] exec if less
//       [19] exec if equal [20] exec if greater [21:28] condition swizzle x,y,z,w [29] abs [30] condition register to update [31] condition register to test
//   w2 (src1): same first fields, [18] abs [19:21] [22:24] [25:27] precision modifiers of src0/1/2 [28:30] result scale [31] opcode bit 6
//       flow control: IFE else offset in [0:30]; LOOP/REP: [2:9] count
//   w3 (src2): same first fields, [18] abs [19:29] address register [30] indexed input [31] perspective correction;
//       flow control: end offset (words)
#include <algorithm>
#include <cstdio>
#include <functional>
#include <unordered_map>

#include "rsx_program.hpp"

namespace ps3rt::rsx {
namespace {

enum : u32 {
  OP_NOP = 0x00, OP_MOV = 0x01, OP_MUL = 0x02, OP_ADD = 0x03, OP_MAD = 0x04, OP_DP3 = 0x05, OP_DP4 = 0x06, OP_DST = 0x07, OP_MIN = 0x08,
  OP_MAX = 0x09, OP_SLT = 0x0A, OP_SGE = 0x0B, OP_SLE = 0x0C, OP_SGT = 0x0D, OP_SNE = 0x0E, OP_SEQ = 0x0F, OP_FRC = 0x10, OP_FLR = 0x11,
  OP_KIL = 0x12, OP_PK4 = 0x13, OP_UP4 = 0x14, OP_DDX = 0x15, OP_DDY = 0x16, OP_TEX = 0x17, OP_TXP = 0x18, OP_TXD = 0x19, OP_RCP = 0x1A,
  OP_RSQ = 0x1B, OP_EX2 = 0x1C, OP_LG2 = 0x1D, OP_LIT = 0x1E, OP_LRP = 0x1F, OP_STR = 0x20, OP_SFL = 0x21, OP_COS = 0x22, OP_SIN = 0x23,
  OP_PK2 = 0x24, OP_UP2 = 0x25, OP_POW = 0x26, OP_PKB = 0x27, OP_UPB = 0x28, OP_PK16 = 0x29, OP_UP16 = 0x2A, OP_DP2A = 0x2E, OP_TXL = 0x2F,
  OP_TXB = 0x31, OP_DP2 = 0x38, OP_NRM = 0x39, OP_DIV = 0x3A, OP_DIVSQ = 0x3B, OP_FENCT = 0x3D, OP_FENCB = 0x3E, OP_BRK = 0x40,
  OP_CAL = 0x41, OP_IFE = 0x42, OP_LOOP = 0x43, OP_REP = 0x44, OP_RET = 0x45,
};

inline u32 rot16(u32 be) { return (be << 16) | (be >> 16); }
inline u32 rd(const u8* p) { return rot16((u32(p[0]) << 24) | (u32(p[1]) << 16) | (u32(p[2]) << 8) | p[3]); }

bool is_flow(u32 op) { return op == OP_BRK || op == OP_CAL || op == OP_IFE || op == OP_LOOP || op == OP_REP || op == OP_RET || op == OP_FENCT || op == OP_FENCB; }
bool has_const_src(const u32* w) { return (w[1] & 3) == 2 || (w[2] & 3) == 2 || (w[3] & 3) == 2; }

}  // namespace

bool parse_fragment_program(const u8* ucode, size_t avail, FpProgram& out, std::string& err) {
  out = FpProgram();
  u32 pc = 0;
  bool end = false;
  const size_t units = avail / 16;
  while (!end) {
    if (pc >= units) {
      err = "fragment program has no END instruction within " + std::to_string(avail) + " bytes";
      return false;
    }
    u32 w[4];
    for (int i = 0; i < 4; ++i) w[i] = rd(ucode + pc * 16 + i * 4);
    end = w[0] & 1;
    const u32 op = ((w[0] >> 24) & 0x3F) | ((w[2] >> 31) << 6);
    if (op == OP_NOP) {
      pc += has_const_src(w) ? 2 : 1;
      if (end) {
        out.length_bytes = std::min<size_t>(pc * 16, avail);
      }
      continue;
    }
    FpInst in;
    in.pc = pc;
    std::copy(w, w + 4, in.w);
    in.opcode = op;
    u32 len = 1;
    if (!is_flow(op) && has_const_src(w)) {
      if (pc + 1 >= units) {
        err = "fragment program literal beyond the end of the ucode";
        return false;
      }
      in.has_literal = true;
      for (int i = 0; i < 4; ++i) in.lit[i] = rd(ucode + (pc + 1) * 16 + i * 4);
      out.literal_offsets.push_back((pc + 1) * 16);
      len = 2;
    }
    out.inst.push_back(in);
    pc += len;
    out.length_bytes = pc * 16;
  }
  return true;
}

u32 fragment_program_texture_mask(const FpProgram& prog) {
  u32 m = 0;
  for (const auto& in : prog.inst)
    if (in.opcode == OP_TEX || in.opcode == OP_TXP || in.opcode == OP_TXD || in.opcode == OP_TXL || in.opcode == OP_TXB) m |= 1u << ((in.w[0] >> 17) & 15);
  return m;
}

namespace {

struct FpGen {
  const FpProgram& prog;
  const FpTranslateState& st;
  std::string err;
  u32 tex_used = 0;
  bool uses_kill = false;
  std::unordered_map<u32, size_t> at_pc;       // pc -> index in prog.inst
  std::unordered_map<u32, u32> literal_index;  // pc -> index of its literal
  std::string code;
  int depth = 1;
  bool wpos_used = false, fogc_used = false;
  u32 tex_in_used = 0;

  FpGen(const FpProgram& p, const FpTranslateState& s) : prog(p), st(s) {
    u32 lit = 0;
    for (size_t i = 0; i < p.inst.size(); ++i) {
      at_pc[p.inst[i].pc] = i;
      if (p.inst[i].has_literal) literal_index[p.inst[i].pc] = lit++;
    }
  }

  void line(const std::string& s) { code += std::string(depth * 2, ' ') + s + "\n"; }

  static std::string swz(u32 w, int shift) {
    const char* c = "xyzw";
    std::string s(1, '.');
    for (int i = 0; i < 4; ++i) s += c[(w >> (shift + 2 * i)) & 3];
    return s == ".xyzw" ? "" : s;
  }

  std::string clamp_mod(const std::string& e, u32 p) {
    switch (p) {
      case 2: return "clamp(" + e + ", -2.0, 2.0)";
      case 3: return "clamp(" + e + ", -1.0, 1.0)";
      case 4: return "clamp(" + e + ", 0.0, 1.0)";
      default: return e;
    }
  }

  std::string source(const FpInst& in, int n) {
    const u32 w = in.w[1 + n];
    const u32 type = w & 3, reg = (w >> 2) & 63, fp16 = (w >> 8) & 1;
    u32 prec = (in.w[2] >> (19 + 3 * n)) & 7;
    std::string e;
    if (type == 0) {
      e = std::string(fp16 ? "H[" : "R[") + std::to_string(reg) + "]";
      if (fp16 && prec == 1) prec = 0;
    } else if (type == 1) {
      u32 attr = (in.w[0] >> 13) & 15;
      if ((in.w[3] >> 30) & 1) {
        err = "fragment program uses an indexed input register (src2.use_index_reg)";
        return "vec4(0.)";
      }
      switch (attr) {
        case 0: e = "wpos"; wpos_used = true; break;
        case 1: e = "clamp(col_diffuse, 0.0, 1.0)"; prec = 0; break;
        case 2: e = "clamp(col_specular, 0.0, 1.0)"; prec = 0; break;
        case 3: e = "fogc"; fogc_used = true; break;
        case 14: e = "vec4(gl_FrontFacing ? 1.0 : -1.0)"; prec = 0; break;
        default:
          if (attr >= 4 && attr <= 13) {
            e = "v_tex" + std::to_string(attr - 4);
            if ((st.texcoord_ctrl >> (attr - 4)) & 1) e = "vec4(gl_PointCoord, 1.0, 0.0)";  // point sprite texture coordinates
            else if ((in.w[3] >> 31) & 1) e = "(" + e + " * gl_FragCoord.w)";
            tex_in_used |= 1u << (attr - 4);
          } else {
            err = "fragment program reads unknown input register " + std::to_string(attr);
            return "vec4(0.)";
          }
      }
    } else if (type == 2) {
      e = "fc[" + std::to_string(literal_index.count(in.pc) ? literal_index[in.pc] : 0) + "]";
    } else {
      err = "fragment program source of register type 3";
      return "vec4(0.)";
    }
    e += swz(w, 9);
    const bool abs = n == 0 ? (w >> 29) & 1 : (w >> 18) & 1;
    if (prec == 4) e = clamp_mod(e, prec);
    if (abs) e = "abs(" + e + ")";
    if (prec && prec != 4) e = clamp_mod(e, prec);
    if ((w >> 17) & 1) e = "-" + e;
    return e;
  }

  // condition register comparison as a bvec4 (already swizzled), or "" for always / "false" for never
  std::string cond(const FpInst& in) {
    const u32 w = in.w[1];
    const bool lt = (w >> 18) & 1, eq = (w >> 19) & 1, gr = (w >> 20) & 1;
    if (lt && eq && gr) return "";
    if (!lt && !eq && !gr) return "false";
    const std::string c = "CC[" + std::to_string((w >> 31) & 1) + "]" + swz(w, 21);
    const char* fn = (gr && eq) ? "greaterThanEqual" : (lt && eq) ? "lessThanEqual" : (gr && lt) ? "notEqual" : gr ? "greaterThan" : lt ? "lessThan" : "equal";
    return std::string(fn) + "(" + c + ", vec4(0.0)" + swz(w, 21) + ")";
  }

  std::string tex_expr(const FpInst& in, u32 op, const std::string& s0, const std::string& s1, const std::string& s2, bool& ok) {
    const u32 unit = (in.w[0] >> 17) & 15;
    const u32 dim = st.tex_dim[unit];
    if (!dim) {
      err = "fragment program samples texture unit " + std::to_string(unit) + " which has no texture bound";
      ok = false;
      return "";
    }
    tex_used |= 1u << unit;
    const std::string t = "tex" + std::to_string(unit);
    const bool unnorm = (st.tex_unnormalised >> unit) & 1;
    std::string c;  // coordinate expression
    switch (dim) {
      case 1: c = "(" + s0 + ").x"; if (op == OP_TXP) c = "((" + s0 + ").x / (" + s0 + ").w)"; if (unnorm) c = "(" + c + " / float(textureSize(" + t + ", 0)))"; break;
      case 2: c = "(" + s0 + ").xy"; if (op == OP_TXP) c = "((" + s0 + ").xy / (" + s0 + ").w)"; if (unnorm) c = "(" + c + " / vec2(textureSize(" + t + ", 0)))"; break;
      default: c = "(" + s0 + ").xyz"; if (op == OP_TXP) c = "((" + s0 + ").xyz / (" + s0 + ").w)"; if (unnorm && dim == 3) c = "(" + c + " / vec3(textureSize(" + t + ", 0)))"; break;
    }
    const char* g = dim == 1 ? ".x" : dim == 2 ? ".xy" : ".xyz";
    switch (op) {
      case OP_TXL: return "textureLod(" + t + ", " + c + ", (" + s1 + ").x)";
      case OP_TXB: return "texture(" + t + ", " + c + ", (" + s1 + ").x)";
      case OP_TXD: return "textureGrad(" + t + ", " + c + ", (" + s1 + ")" + g + ", (" + s2 + ")" + g + ")";
      default: return "texture(" + t + ", " + c + ")";
    }
  }

  void emit_inst(const FpInst& in) {
    const u32 op = in.opcode;
    std::string s0, s1, s2;
    bool have0 = false, have1 = false, have2 = false;
    auto S0 = [&]() { if (!have0) { s0 = source(in, 0); have0 = true; } return s0; };
    auto S1 = [&]() { if (!have1) { s1 = source(in, 1); have1 = true; } return s1; };
    auto S2 = [&]() { if (!have2) { s2 = source(in, 2); have2 = true; } return s2; };
    const std::string cnd = cond(in);
    if (cnd == "false") return;
    if (op == OP_KIL) {
      uses_kill = true;
      line(cnd.empty() ? "discard;" : "if (any(" + cnd + ")) discard;");
      return;
    }
    if (op == OP_FENCT || op == OP_FENCB) return;
    if (op == OP_BRK) {
      line(cnd.empty() ? "break;" : "if (any(" + cnd + ")) break;");
      return;
    }
    if (op == OP_RET) {
      line(cnd.empty() ? "return;" : "if (any(" + cnd + ")) return;");
      return;
    }
    if (op == OP_CAL) {
      err = "fragment program uses CAL (subroutines are not emitted by the RSX compiler); not implemented";
      return;
    }
    std::string v;
    bool vec_result = true;  // value is a vec4 expression
    switch (op) {
      case OP_MOV: v = S0(); break;
      case OP_MUL: v = "(" + S0() + " * " + S1() + ")"; break;
      case OP_ADD: v = "(" + S0() + " + " + S1() + ")"; break;
      case OP_MAD: v = "(" + S0() + " * " + S1() + " + " + S2() + ")"; break;
      case OP_DP3: v = "vec4(dot((" + S0() + ").xyz, (" + S1() + ").xyz))"; break;
      case OP_DP4: v = "vec4(dot(" + S0() + ", " + S1() + "))"; break;
      case OP_DP2: v = "vec4(dot((" + S0() + ").xy, (" + S1() + ").xy))"; break;
      case OP_DP2A: v = "vec4(dot((" + S0() + ").xy, (" + S1() + ").xy) + (" + S2() + ").x)"; break;
      case OP_DST: v = "vec4(1.0, (" + S0() + ").y * (" + S1() + ").y, (" + S0() + ").z, (" + S1() + ").w)"; break;
      case OP_MIN: v = "min(" + S0() + ", " + S1() + ")"; break;
      case OP_MAX: v = "max(" + S0() + ", " + S1() + ")"; break;
      case OP_SLT: v = "vec4(lessThan(" + S0() + ", " + S1() + "))"; break;
      case OP_SGE: v = "vec4(greaterThanEqual(" + S0() + ", " + S1() + "))"; break;
      case OP_SLE: v = "vec4(lessThanEqual(" + S0() + ", " + S1() + "))"; break;
      case OP_SGT: v = "vec4(greaterThan(" + S0() + ", " + S1() + "))"; break;
      case OP_SNE: v = "vec4(notEqual(" + S0() + ", " + S1() + "))"; break;
      case OP_SEQ: v = "vec4(equal(" + S0() + ", " + S1() + "))"; break;
      case OP_FRC: v = "fract(" + S0() + ")"; break;
      case OP_FLR: v = "floor(" + S0() + ")"; break;
      case OP_PK4: v = "vec4(uintBitsToFloat(packSnorm4x8(" + S0() + ")))"; break;
      case OP_UP4: v = "unpackSnorm4x8(floatBitsToUint((" + S0() + ").x))"; break;
      case OP_PK2: v = "vec4(uintBitsToFloat(packHalf2x16((" + S0() + ").xy)))"; break;
      case OP_UP2: v = "unpackHalf2x16(floatBitsToUint((" + S0() + ").x)).xyxy"; break;
      case OP_PKB: v = "vec4(uintBitsToFloat(packUnorm4x8(" + S0() + ")))"; break;
      case OP_UPB: v = "unpackUnorm4x8(floatBitsToUint((" + S0() + ").x))"; break;
      case OP_PK16: v = "vec4(uintBitsToFloat(packUnorm2x16((" + S0() + ").xy)))"; break;
      case OP_UP16: v = "unpackUnorm2x16(floatBitsToUint((" + S0() + ").x)).xyxy"; break;
      case OP_DDX: v = "dFdx(" + S0() + ")"; break;
      case OP_DDY: v = "dFdy(" + S0() + ")"; break;
      case OP_TEX: case OP_TXP: case OP_TXD: case OP_TXL: case OP_TXB: {
        bool ok = true;
        const std::string a = S0();
        const std::string b = (op == OP_TXD || op == OP_TXL || op == OP_TXB) ? S1() : "";
        const std::string c = op == OP_TXD ? S2() : "";
        v = tex_expr(in, op, a, b, c, ok);
        if (!ok) return;
        break;
      }
      case OP_RCP: v = "vec4(1.0 / (" + S0() + ").x)"; break;
      case OP_RSQ: v = "vec4(1.0 / sqrt(abs((" + S0() + ").x)))"; break;
      case OP_EX2: v = "vec4(exp2((" + S0() + ").x))"; break;
      case OP_LG2: v = "vec4(log2((" + S0() + ").x))"; break;
      case OP_LIT: v = "rsx_lit(" + S0() + ")"; break;
      case OP_LRP: v = "mix(" + S2() + ", " + S1() + ", " + S0() + ")"; break;
      case OP_STR: v = "vec4(1.0)"; break;
      case OP_SFL: v = "vec4(0.0)"; break;
      case OP_COS: v = "vec4(cos((" + S0() + ").x))"; break;
      case OP_SIN: v = "vec4(sin((" + S0() + ").x))"; break;
      case OP_POW: v = "vec4(pow((" + S0() + ").x, (" + S1() + ").x))"; break;
      case OP_NRM: v = "vec4(normalize((" + S0() + ").xyz), 0.0).xyzz"; break;
      case OP_DIV: v = "(" + S0() + " / (" + S1() + ").x)"; break;
      case OP_DIVSQ: v = "(" + S0() + " / sqrt((" + S1() + ").x))"; break;
      default:
        err = "unknown fragment program opcode 0x" + std::to_string(op);
        return;
    }
    (void)vec_result;
    const u32 scale = (in.w[2] >> 28) & 7;
    static const char* scl[8] = {"", " * 2.0", " * 4.0", " * 8.0", "", " / 2.0", " / 4.0", " / 8.0"};
    if (scale && scl[scale][0]) v = "(" + v + ")" + scl[scale];
    if ((in.w[0] >> 31) & 1) v = "clamp(" + v + ", 0.0, 1.0)";
    else if (((in.w[0] >> 22) & 3) == 2) v = "clamp(" + v + ", -2.0, 2.0)";
    else if (((in.w[0] >> 22) & 3) == 3) v = "clamp(" + v + ", -1.0, 1.0)";
    std::string m;
    const u32 w0 = in.w[0];
    if (w0 & (1u << 9)) m += 'x';
    if (w0 & (1u << 10)) m += 'y';
    if (w0 & (1u << 11)) m += 'z';
    if (w0 & (1u << 12)) m += 'w';
    if (m.empty()) m = "xyzw";
    const bool no_dest = (w0 >> 30) & 1;
    const bool set_cond = (w0 >> 8) & 1;
    const std::string ccreg = "CC[" + std::to_string((in.w[1] >> 30) & 1) + "]";
    std::string dest;
    if (!no_dest) dest = std::string((w0 >> 7) & 1 ? "H[" : "R[") + std::to_string((w0 >> 1) & 63) + "]";
    std::string stmt = "{ vec4 t = " + v + ";";
    if (!cnd.empty()) stmt += " bvec4 cm = " + cnd + ";";
    if (!dest.empty()) {
      if (cnd.empty()) stmt += " " + dest + "." + m + " = t." + m + ";";
      else stmt += " " + dest + "." + m + " = mix(" + dest + "." + m + ", t." + m + ", cm." + m + ");";
    }
    if (set_cond) {
      if (!dest.empty()) stmt += " " + ccreg + "." + m + " = " + dest + "." + m + ";";
      else stmt += " " + ccreg + "." + m + " = t." + m + ";";
    }
    stmt += " }";
    line(stmt);
  }

  // Emits the instructions with pc in [from, to).
  void emit_range(u32 from, u32 to) {
    u32 pc = from;
    while (pc < to && err.empty()) {
      const auto it = at_pc.find(pc);
      if (it == at_pc.end()) {
        ++pc;  // NOP / literal slot
        continue;
      }
      const FpInst& in = prog.inst[it->second];
      if (in.opcode == OP_IFE) {
        const u32 end_pc = in.w[3] >> 2, else_pc = (in.w[2] & 0x7FFFFFFF) >> 2;
        const std::string c = cond(in);
        line("if (" + (c.empty() ? std::string("true") : c == "false" ? c : "any(" + c + ")") + ") {");
        ++depth;
        emit_range(in.pc + 1, else_pc < end_pc ? else_pc : end_pc);
        --depth;
        if (else_pc < end_pc) {
          line("} else {");
          ++depth;
          emit_range(else_pc, end_pc);
          --depth;
        }
        line("}");
        pc = end_pc;
        continue;
      }
      if (in.opcode == OP_LOOP || in.opcode == OP_REP) {
        const u32 end_pc = in.w[3] >> 2, count = (in.w[2] >> 2) & 0xFF;
        const std::string lv = "li" + std::to_string(depth);
        line("for (int " + lv + " = 0; " + lv + " < " + std::to_string(count) + "; ++" + lv + ") {");
        ++depth;
        emit_range(in.pc + 1, end_pc);
        --depth;
        line("}");
        pc = end_pc;
        continue;
      }
      emit_inst(in);
      pc = in.pc + (in.has_literal ? 2 : 1);
    }
  }
};

const char* kFpCommon =
    "vec4 rsx_lit(vec4 s) {\n"
    "  float x = max(s.x, 0.0), y = max(s.y, 1e-10);\n"
    "  return vec4(1.0, x, x > 0.0 ? exp2(clamp(s.w, -127.9961, 127.9961) * log2(y)) : 0.0, 1.0);\n"
    "}\n"
    "bool rsx_cmp(uint f, float a, float b) {\n"
    "  switch (f) {\n"
    "    case 0u: return false; case 1u: return a < b; case 2u: return a == b; case 3u: return a <= b;\n"
    "    case 4u: return a > b; case 5u: return a != b; case 6u: return a >= b; default: return true;\n"
    "  }\n"
    "}\n"
    "vec4 rsx_fog(float x) {\n"
    "  // fog_mode: 0 linear, 1 exp, 2 exp2, 3 exp abs, 4 exp2 abs, 5 linear abs\n"
    "  float r;\n"
    "  float lin = fog_params.y * x + (fog_params.x - 1.0);\n"
    "  float e = fog_params.y * x + fog_params.x - 1.5;\n"
    "  switch (fog_mode) {\n"
    "    case 0u: r = lin; break;\n"
    "    case 1u: r = exp(11.084 * e); break;\n"
    "    case 2u: r = exp(-pow(4.709 * e, 2.0)); break;\n"
    "    case 3u: { float ea = fog_params.y * abs(x) + fog_params.x - 1.5; r = exp(11.084 * ea); break; }\n"
    "    case 4u: { float ea = fog_params.y * abs(x) + fog_params.x - 1.5; r = exp(-pow(4.709 * ea, 2.0)); break; }\n"
    "    default: r = fog_params.y * abs(x) + (fog_params.x - 1.0); break;\n"
    "  }\n"
    "  return vec4(clamp(r, 0.0, 1.0));\n"
    "}\n";

}  // namespace

bool translate_fragment_program(const FpProgram& prog, const FpTranslateState& st, FpTranslation& out, std::string& err) {
  FpGen g(prog, st);
  g.emit_range(0, prog.length_bytes / 16 + 1);
  if (!g.err.empty()) {
    err = g.err;
    return false;
  }
  const bool fp32 = (st.ctrl & 0x40) != 0;
  const bool depth_export = (st.ctrl & 0x0E) != 0;
  std::string s = "#version 430 core\n";
  s += "layout(std140, binding = " + std::to_string(kBindFsState) + ") uniform FsState {\n"
       "  vec4 fog_params; uvec4 fs_misc; vec4 alpha_ref; vec4 wpos_xform; };\n";
  s += "#define fog_mode fs_misc.x\n#define alpha_func fs_misc.y\n#define alpha_test fs_misc.z\n#define window_bottom ((fs_misc.w & 1u) != 0u)\n";
  const size_t nlit = std::max<size_t>(1, prog.literal_offsets.size());
  s += "layout(std140, binding = " + std::to_string(kBindFsConst) + ") uniform FsConst { vec4 fc[" + std::to_string(nlit) + "]; };\n";
  const char* flat = st.flat_shading ? "flat " : "";
  s += std::string("layout(location = 0) ") + flat + "in vec4 v_col0;\nlayout(location = 1) " + flat + "in vec4 v_col1;\n";
  s += std::string("layout(location = 2) ") + flat + "in vec4 v_bfc0;\nlayout(location = 3) " + flat + "in vec4 v_bfc1;\n";
  s += "layout(location = 4) in vec4 v_fog;\n";
  for (int i = 0; i < 10; ++i) s += "layout(location = " + std::to_string(5 + i) + ") in vec4 v_tex" + std::to_string(i) + ";\n";
  for (u32 i = 0; i < 16; ++i) {
    if (!(g.tex_used & (1u << i))) continue;
    const u32 d = st.tex_dim[i];
    const char* t = d == 1 ? "sampler1D" : d == 2 ? "sampler2D" : d == 3 ? "sampler3D" : "samplerCube";
    s += "layout(binding = " + std::to_string(i) + ") uniform " + t + " tex" + std::to_string(i) + ";\n";
  }
  const u32 mrt = std::max<u32>(1, std::min<u32>(4, st.mrt_count));
  for (u32 i = 0; i < mrt; ++i) s += "layout(location = " + std::to_string(i) + ") out vec4 o_col" + std::to_string(i) + ";\n";
  s += kFpCommon;
  s += "void main() {\n";
  s += "  vec4 R[64]; vec4 H[64]; for (int i = 0; i < 64; ++i) { R[i] = vec4(0.0); H[i] = vec4(0.0); }\n";
  s += "  vec4 CC[2] = vec4[2](vec4(0.0), vec4(0.0));\n";
  s += "  vec4 wpos = vec4(gl_FragCoord.x + wpos_xform.z, gl_FragCoord.y * wpos_xform.x + wpos_xform.y, gl_FragCoord.z, gl_FragCoord.w);\n";
  s += std::string("  vec4 col_diffuse = ") + (st.two_sided_diffuse ? "gl_FrontFacing ? v_col0 : v_bfc0" : "v_col0") + ";\n";
  s += std::string("  vec4 col_specular = ") + (st.two_sided_specular ? "gl_FrontFacing ? v_col1 : v_bfc1" : "v_col1") + ";\n";
  s += "  vec4 fogc = rsx_fog(v_fog.x);\n";
  s += g.code;
  const char* regs32[4] = {"R[0]", "R[2]", "R[3]", "R[4]"};
  const char* regs16[4] = {"H[0]", "H[4]", "H[6]", "H[8]"};
  s += std::string("  vec4 out0 = ") + (fp32 ? regs32[0] : regs16[0]) + ";\n";
  s += "  if (alpha_test != 0u && !rsx_cmp(alpha_func, out0.a, alpha_ref.x)) discard;\n";
  for (u32 i = 0; i < mrt; ++i) s += "  o_col" + std::to_string(i) + " = " + (fp32 ? regs32[i] : regs16[i]) + ";\n";
  if (depth_export) s += "  gl_FragDepth = R[1].z;\n";
  s += "}\n";
  out.glsl = s;
  out.tex_used = g.tex_used;
  out.uses_kill = g.uses_kill;
  out.writes_depth = depth_export;
  out.literal_count = static_cast<u32>(prog.literal_offsets.size());
  return true;
}

}  // namespace ps3rt::rsx
