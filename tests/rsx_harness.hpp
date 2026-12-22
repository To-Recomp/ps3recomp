// Test harness for the RSX: guest memory, a FIFO writer, a hand assembler for NV40 vertex/fragment microcode and an offscreen GL host.
#pragma once
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "../runtime/tests/check.hpp"
#include "ps3rt/memory.hpp"
#include "rsx_formats.hpp"
#include "rsx_gpu.hpp"
#include "rsx_regs.hpp"

namespace rsxtest {

using namespace ps3rt;
using namespace ps3rt::rsx;

// ---- microcode assembler (layouts documented in rsx_vp.cpp / rsx_fp.cpp) ----
inline u32 swz_x(const char* s, int i) { return s[i] == 'x' ? 0u : s[i] == 'y' ? 1u : s[i] == 'z' ? 2u : 3u; }

struct VpInst {
  u32 w[4];
};
// vertex source: type 1 temp, 2 input, 3 constant
inline u32 vsrc(u32 type, u32 reg = 0, const char* swz = "xyzw", bool neg = false) {
  return type | (reg << 2) | (swz_x(swz, 3) << 8) | (swz_x(swz, 2) << 10) | (swz_x(swz, 1) << 12) | (swz_x(swz, 0) << 14) | (neg ? 1u << 16 : 0);
}
inline VpInst vp(u32 vec_op, u32 s0, u32 s1, u32 s2, u32 input, u32 constant, u32 out_reg, u32 out_mask, bool end, u32 sca_op = 0, u32 sca_tmp = 0x3F,
                 u32 sca_mask = 0, u32 dst_tmp = 0x3F, bool vec_to_out = true) {
  VpInst i;
  const u32 cond_swz = (3u << 8) | (2u << 6) | (1u << 4) | (0u << 2);  // xyzw
  i.w[0] = cond_swz | (7u << 10) | (dst_tmp << 15) | ((vec_to_out ? 1u : 0u) << 30);
  i.w[1] = (s0 >> 9) | (input << 8) | (constant << 12) | (vec_op << 22) | (sca_op << 27);
  i.w[2] = (s2 >> 11) | (s1 << 6) | ((s0 & 0x1FF) << 23);
  i.w[3] = (end ? 1u : 0u) | (out_reg << 2) | (sca_tmp << 7) | (out_mask << 13) | (sca_mask << 17) | ((s2 & 0x7FF) << 21);
  return i;
}
constexpr u32 kXYZW = 0xF;  // write mask: x = bit3 .. w = bit0 -> all four
// MOV o[dst] = input/const (mask all)
inline VpInst vp_mov_input(u32 out, u32 in, bool end = false) { return vp(1, vsrc(2), vsrc(1), vsrc(1), in, 0, out, kXYZW, end); }
inline VpInst vp_mov_const(u32 out, u32 c, bool end = false) { return vp(1, vsrc(3), vsrc(1), vsrc(1), 0, c, out, kXYZW, end); }

struct FpWords {
  std::vector<u32> w;  // decoded words (4 per instruction, literals included as extra groups)
};
// source: type 0 temp, 1 input, 2 constant
inline u32 fsrc(u32 type, u32 reg = 0, const char* swz = "xyzw", bool neg = false, bool abs0 = false) {
  // [18:20] exec if lt/eq/gr (all set: unconditional), [21:28] condition swizzle xyzw, [29] abs
  return type | (reg << 2) | (swz_x(swz, 0) << 9) | (swz_x(swz, 1) << 11) | (swz_x(swz, 2) << 13) | (swz_x(swz, 3) << 15) | (neg ? 1u << 17 : 0) | (7u << 18) |
         (1u << 23) | (2u << 25) | (3u << 27) | (abs0 ? 1u << 29 : 0);
}
inline u32 fsrc12(u32 type, u32 reg = 0, const char* swz = "xyzw", bool neg = false) {  // src1 / src2 layout (no condition fields)
  return type | (reg << 2) | (swz_x(swz, 0) << 9) | (swz_x(swz, 1) << 11) | (swz_x(swz, 2) << 13) | (swz_x(swz, 3) << 15) | (neg ? 1u << 17 : 0);
}
inline u32 fdst(u32 opcode, u32 dest_reg, u32 mask, bool end, u32 attr = 0, u32 tex = 0, bool sat = false, bool fp16 = false) {
  // mask: bit3 x .. bit0 w
  return (end ? 1u : 0) | (dest_reg << 1) | ((fp16 ? 1u : 0) << 7) | (((mask >> 3) & 1) << 9) | (((mask >> 2) & 1) << 10) | (((mask >> 1) & 1) << 11) |
         ((mask & 1) << 12) | (attr << 13) | (tex << 17) | ((opcode & 0x3F) << 24) | ((sat ? 1u : 0) << 31);
}
inline void fp_inst(FpWords& f, u32 dst, u32 s0, u32 s1, u32 s2, u32 opcode_hi = 0, const float* literal = nullptr) {
  f.w.push_back(dst);
  f.w.push_back(s0);
  f.w.push_back(s1 | (opcode_hi << 31));
  f.w.push_back(s2);
  if (literal)
    for (int i = 0; i < 4; ++i) {
      u32 b;
      std::memcpy(&b, &literal[i], 4);
      f.w.push_back(b);
    }
}

// ---- the harness ----
constexpr ea_t kIo = 0x30000000;
constexpr u32 kIoSize = 0x400000;
constexpr u32 kLabels = 0x100000, kCtrl = 0x120000, kData = 0x200000;  // io offsets
constexpr u32 kLocalFp = 0x00400000, kLocalTex = 0x00500000;

struct Harness {
  Memory mem;
  std::unique_ptr<RsxGpu> gpu;
  std::vector<u32> cmd;
  u32 cmd_pos = 0x1000;
  u32 data_pos = kData;

  // false + reason when no GL context can be had (the test then skips)
  bool init(std::string& reason) {
    std::unique_ptr<GlHost> host = create_offscreen_host(reason);
    if (!host) return false;
    mem.map(kIo, kIoSize);
    mem.map(map::kRsxLocal, 0x01000000);
    gpu.reset(new RsxGpu(std::move(host)));
    gpu->map_io(0, kIo, kIoSize);
    GpuAttach a;
    a.command_base = kIo;
    a.command_size = 0x100000;
    a.ctrl_ea = kIo + kCtrl;
    a.io_base = kIo;
    a.io_size = kIoSize;
    a.local_base = map::kRsxLocal;
    a.local_size = 0x0F900000;
    a.report_ea = kIo + kLabels;
    mem.w32(a.ctrl_ea, 0x1000);
    mem.w32(a.ctrl_ea + 4, 0x1000);
    gpu->attach(mem, a);
    return true;
  }
  ~Harness() {
    if (gpu) gpu->shutdown();
  }

  void method(u32 m, std::initializer_list<u32> v) {
    cmd.push_back((static_cast<u32>(v.size()) << 18) | m);
    for (u32 x : v) cmd.push_back(x);
  }
  void method(u32 m, u32 v) { method(m, {v}); }
  void method_vec(u32 m, const std::vector<u32>& v, bool non_inc = false) {
    for (size_t i = 0; i < v.size();) {
      const size_t n = std::min<size_t>(v.size() - i, 0x7FF);
      cmd.push_back((non_inc ? 0x40000000u : 0u) | (static_cast<u32>(n) << 18) | m);
      for (size_t k = 0; k < n; ++k) cmd.push_back(v[i + k]);
      i += n;
    }
  }
  void raw(u32 w) { cmd.push_back(w); }
  void submit(bool wait = true) {
    for (u32 w : cmd) {
      mem.w32(kIo + cmd_pos, w);
      cmd_pos += 4;
    }
    cmd.clear();
    mem.w32(kIo + kCtrl, cmd_pos);
    if (wait) CHECK(gpu->wait_idle(10000));
  }

  // ---- memory ----
  u32 alloc_data(u32 bytes) {
    const u32 p = data_pos;
    data_pos += (bytes + 255) & ~255u;
    return p;
  }
  void put_floats(u32 io_off, const std::vector<float>& f) {
    for (size_t i = 0; i < f.size(); ++i) {
      u32 b;
      std::memcpy(&b, &f[i], 4);
      mem.w32(kIo + io_off + static_cast<u32>(i) * 4, b);
    }
  }
  void put_fp(u32 local_off, const FpWords& f) {
    for (size_t i = 0; i < f.w.size(); ++i) mem.w32(map::kRsxLocal + local_off + static_cast<u32>(i) * 4, (f.w[i] << 16) | (f.w[i] >> 16));
  }

  // ---- common state ----
  void set_surface(u32 off, u32 pitch, u32 w, u32 h, u32 fmt = SURF_A8R8G8B8, u32 depth_off = 0, u32 depth_fmt = 0) {
    method(NV4097_SET_SURFACE_FORMAT, fmt | (depth_fmt << 5) | (SURF_TYPE_PITCH << 8));
    method(NV4097_SET_CONTEXT_DMA_COLOR_A, 0xFEED0000);
    method(NV4097_SET_CONTEXT_DMA_ZETA, 0xFEED0000);
    method(NV4097_SET_SURFACE_PITCH_A, pitch);
    method(NV4097_SET_SURFACE_COLOR_AOFFSET, off);
    method(NV4097_SET_SURFACE_COLOR_TARGET, 1);
    if (depth_fmt) {
      method(NV4097_SET_SURFACE_ZETA_OFFSET, depth_off);
      method(NV4097_SET_SURFACE_PITCH_Z, w * (depth_fmt == SURF_Z16 ? 2 : 4));
    }
    method(NV4097_SET_SURFACE_CLIP_HORIZONTAL, w << 16);
    method(NV4097_SET_SURFACE_CLIP_VERTICAL, h << 16);
    // viewport covering the surface, depth range 0..1, window origin as libgcm sets it (y down)
    auto f = [](float v) { u32 b; std::memcpy(&b, &v, 4); return b; };
    method(NV4097_SET_VIEWPORT_SCALE, {f(w * 0.5f), f(h * -0.5f), f(0.5f), f(0.0f)});
    method(NV4097_SET_VIEWPORT_OFFSET, {f(w * 0.5f), f(h * 0.5f), f(0.5f), f(0.0f)});
    method(NV4097_SET_SCISSOR_HORIZONTAL, w << 16);
    method(NV4097_SET_SCISSOR_VERTICAL, h << 16);
    method(NV4097_SET_COLOR_MASK, 0x01010101);
    method(NV4097_SET_DEPTH_TEST_ENABLE, 0);
    method(NV4097_SET_BLEND_ENABLE, 0);
    method(NV4097_SET_CULL_FACE_ENABLE, 0);
    method(NV4097_SET_DEPTH_MASK, depth_fmt ? 1 : 0);
  }
  void upload_vp(const std::vector<VpInst>& prog, u32 output_mask) {
    std::vector<u32> w;
    for (const auto& i : prog) w.insert(w.end(), i.w, i.w + 4);
    method(NV4097_SET_TRANSFORM_PROGRAM_LOAD, 0);
    method(NV4097_SET_TRANSFORM_PROGRAM_START, 0);
    for (size_t i = 0; i < w.size(); i += 32) {
      const size_t n = std::min<size_t>(32, w.size() - i);
      cmd.push_back((static_cast<u32>(n) << 18) | NV4097_SET_TRANSFORM_PROGRAM);
      for (size_t k = 0; k < n; ++k) cmd.push_back(w[i + k]);
    }
    method(NV4097_SET_VERTEX_ATTRIB_OUTPUT_MASK, output_mask);
  }
  void vp_const(u32 index, float x, float y, float z, float w) {
    auto f = [](float v) { u32 b; std::memcpy(&b, &v, 4); return b; };
    method(NV4097_SET_TRANSFORM_CONSTANT_LOAD, index);
    method(NV4097_SET_TRANSFORM_CONSTANT, {f(x), f(y), f(z), f(w)});
  }
  void use_fp(const FpWords& f, u32 ctrl = 0x40) {
    put_fp(kLocalFp, f);
    method(NV4097_SET_SHADER_PROGRAM, kLocalFp | 1);  // local memory
    method(NV4097_SET_SHADER_CONTROL, ctrl);
  }
  // vertex array in main memory
  void array(u32 slot, u32 type, u32 size, u32 stride, u32 io_off) {
    method(NV4097_SET_VERTEX_DATA_ARRAY_FORMAT + slot * 4, type | (size << 4) | (stride << 8));
    method(NV4097_SET_VERTEX_DATA_ARRAY_OFFSET + slot * 4, 0x80000000u | io_off);
  }
  void draw_arrays(u32 prim, u32 first, u32 count) {
    method(NV4097_SET_BEGIN_END, prim);
    method(NV4097_DRAW_ARRAYS, first | ((count - 1) << 24));
    method(NV4097_SET_BEGIN_END, 0);
  }
  // texture unit 0 as a linear A8R8G8B8 texture of local memory
  void texture0(u32 local_off, u32 w, u32 h, u32 pitch, u32 fmt = TEX_A8R8G8B8 | TEX_FLAG_LN, u32 filter = 1) {
    method(NV4097_SET_TEXTURE_OFFSET, local_off);
    method(NV4097_SET_TEXTURE_FORMAT, 1u | (1u << 3) | (2u << 4) | (fmt << 8) | (1u << 16));
    method(NV4097_SET_TEXTURE_ADDRESS, 3u | (3u << 8) | (3u << 16));
    method(NV4097_SET_TEXTURE_CONTROL0, (1u << 31) | (0xC00u << 7));
    method(NV4097_SET_TEXTURE_CONTROL1, 0xAAE4);
    method(NV4097_SET_TEXTURE_FILTER, (filter << 16) | (filter << 24));
    method(NV4097_SET_TEXTURE_IMAGE_RECT, (w << 16) | h);
    method(NV4097_SET_TEXTURE_CONTROL3, pitch);
  }

  bool surface(u32 off, FramePixels& fp) { return gpu->read_color_surface(0, off, fp); }
};

inline bool px_eq(const FramePixels& f, u32 x, u32 y, int r, int g, int b, int a, int tol = 0) {
  const u8* p = &f.rgba[(static_cast<size_t>(y) * f.width + x) * 4];
  return std::abs(p[0] - r) <= tol && std::abs(p[1] - g) <= tol && std::abs(p[2] - b) <= tol && std::abs(p[3] - a) <= tol;
}
inline void print_px(const FramePixels& f, u32 x, u32 y) {
  const u8* p = &f.rgba[(static_cast<size_t>(y) * f.width + x) * 4];
  std::fprintf(stderr, "    pixel(%u,%u) = %u,%u,%u,%u\n", x, y, p[0], p[1], p[2], p[3]);
}
#define CHECK_PX(f, x, y, r, g, b, a, tol)                                                                          \
  do {                                                                                                              \
    if (!rsxtest::px_eq(f, x, y, r, g, b, a, tol)) {                                                                \
      std::fprintf(stderr, "%s:%d: CHECK_PX failed at (%d,%d) expected %d,%d,%d,%d\n", __FILE__, __LINE__, x, y, r, g, b, a); \
      rsxtest::print_px(f, x, y);                                                                                   \
      ++ps3rt_test_failures();                                                                                      \
    }                                                                                                               \
  } while (0)

}  // namespace rsxtest
