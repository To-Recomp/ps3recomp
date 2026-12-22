// Register file of the RSX 3D engine and the decoded views the draw path needs.
#pragma once
#include <cstring>
#include <vector>

#include "rsx_program.hpp"
#include "rsx_regs.hpp"
#include "ps3rt/types.hpp"

namespace ps3rt::rsx {

constexpr u32 kRegCount = 0x10000 / 4;

struct RegFile {
  u32 r[kRegCount] = {};                         // indexed by method / 4
  u32 vp[kVertexProgramMax * 4] = {};            // transform program (native words)
  u32 vp_load = 0;                               // next instruction slot to be written (NV4097_SET_TRANSFORM_PROGRAM_LOAD)
  u32 vc[512 * 4] = {};                          // transform constants (float bits)
  u32 get(u32 method) const { return r[method >> 2]; }
  float getf(u32 method) const { float f; std::memcpy(&f, &r[method >> 2], 4); return f; }
};

// Name of a method for diagnostics, null when the number is not an RSX method.
const char* method_name(u32 method);

inline u32 dma_location(u32 dma_ctx) { return dma_ctx & 1u; }  // 0xFEED0000 local, 0xFEED0001 main

// Power-on values of the registers that libgcm programs in cellGcmInit (the HLE does not replay those commands): without them a
// guest that never sets e.g. the depth function or the DMA contexts would see zeros.
void reset_registers(RegFile& rf);

struct SurfaceTarget {
  u32 location = 0, offset = 0, pitch = 0;
};
struct SurfaceConfig {
  u32 color_format = 0, depth_format = 0, type = 0, antialias = 0;
  u32 log2w = 0, log2h = 0;
  u32 clip_x = 0, clip_y = 0, width = 0, height = 0;
  u32 color_mask = 0;  // bit i: colour target i (A,B,C,D) is written
  SurfaceTarget color[4];
  SurfaceTarget depth;
  bool swizzled() const { return type == SURF_TYPE_SWIZZLE_CONST; }
  static constexpr u32 SURF_TYPE_SWIZZLE_CONST = 2;
};
SurfaceConfig decode_surface_config(const RegFile& rf);

// One vertex attribute array as configured by the guest.
struct VertexArrayDesc {
  u32 type = 0, size = 0, stride = 0, frequency = 0;
  u32 location = 0, offset = 0;
  bool enabled() const { return size != 0; }
};
VertexArrayDesc decode_vertex_array(const RegFile& rf, u32 slot);

struct TextureUnit {
  bool enabled = false;
  u32 location = 0, offset = 0, format = 0, base_format = 0;
  bool linear = false, unnormalised = false, cube = false;
  u32 dim = 2, width = 0, height = 0, depth = 1, pitch = 0, mips = 1;
  u32 wrap_s = 1, wrap_t = 1, wrap_r = 1, zfunc = 0, unsigned_remap = 0, gamma = 0, signed_remap = 0;
  u32 remap = 0, border_color = 0, filter = 0;
  float min_lod = 0, max_lod = 12, bias = 0;
  u32 min_filter = 1, mag_filter = 1, aniso = 0;
  bool alpha_kill = false;
  u32 border_type = 1;
};
TextureUnit decode_texture_unit(const RegFile& rf, u32 unit, bool vertex);

}  // namespace ps3rt::rsx
