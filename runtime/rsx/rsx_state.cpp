#include "rsx_state.hpp"

#include "rsx_formats.hpp"

#include <cstring>

namespace ps3rt::rsx {

void reset_registers(RegFile& rf) {
  auto set = [&](u32 m, u32 v) { rf.r[m >> 2] = v; };
  auto setf = [&](u32 m, float v) { std::memcpy(&rf.r[m >> 2], &v, 4); };
  set(NV406E_SET_CONTEXT_DMA_SEMAPHORE, 0x66616661);
  set(NV4097_SET_CONTEXT_DMA_SEMAPHORE, 0x66606660);
  set(NV4097_SET_CONTEXT_DMA_REPORT, 0x66626660);
  for (u32 m : {NV4097_SET_CONTEXT_DMA_COLOR_A, NV4097_SET_CONTEXT_DMA_COLOR_B, NV4097_SET_CONTEXT_DMA_COLOR_C, NV4097_SET_CONTEXT_DMA_COLOR_D,
                NV4097_SET_CONTEXT_DMA_ZETA, NV3062_SET_CONTEXT_DMA_IMAGE_SOURCE, NV3062_SET_CONTEXT_DMA_IMAGE_DESTIN, NV309E_SET_CONTEXT_DMA_IMAGE})
    set(m, 0xFEED0000);
  set(NV0039_SET_CONTEXT_DMA_BUFFER_IN, 0xFEED0001);
  set(NV0039_SET_CONTEXT_DMA_BUFFER_OUT, 0xFEED0000);
  set(NV4097_SET_SURFACE_FORMAT, 0x121);
  set(NV4097_SET_SURFACE_COLOR_TARGET, 1);
  set(NV4097_SET_SURFACE_PITCH_A, 0x40);
  set(NV4097_SET_SURFACE_PITCH_B, 0x40);
  set(NV4097_SET_SURFACE_PITCH_C, 0x40);
  set(NV4097_SET_SURFACE_PITCH_D, 0x40);
  set(NV4097_SET_SURFACE_PITCH_Z, 0x40);
  set(NV4097_SET_VERTEX_ATTRIB_OUTPUT_MASK, 0x3FFFFF);
  set(NV4097_SET_SHADER_WINDOW, 0x1000);
  set(NV4097_SET_ZMIN_MAX_CONTROL, 1);
  set(NV4097_SET_ALPHA_FUNC, 0x207);
  set(NV4097_SET_BACK_STENCIL_FUNC, 0x207);
  set(NV4097_SET_BACK_STENCIL_FUNC_MASK, 0xFF);
  set(NV4097_SET_BACK_STENCIL_MASK, 0xFF);
  for (u32 m : {NV4097_SET_BACK_STENCIL_OP_FAIL, NV4097_SET_BACK_STENCIL_OP_ZFAIL, NV4097_SET_BACK_STENCIL_OP_ZPASS, NV4097_SET_STENCIL_OP_FAIL,
                NV4097_SET_STENCIL_OP_ZFAIL, NV4097_SET_STENCIL_OP_ZPASS})
    set(m, 0x1E00);
  set(NV4097_SET_STENCIL_FUNC, 0x207);
  set(NV4097_SET_STENCIL_FUNC_MASK, 0xFF);
  set(NV4097_SET_STENCIL_MASK, 0xFF);
  set(NV4097_SET_BLEND_EQUATION, 0x80068006);
  set(NV4097_SET_BLEND_FUNC_SFACTOR, 0x10001);
  set(NV4097_SET_ZSTENCIL_CLEAR_VALUE, 0xFFFFFF00);
  set(NV4097_SET_COLOR_MASK, 0x01010101);
  set(NV4097_SET_CULL_FACE, 0x405);
  set(NV4097_SET_DEPTH_FUNC, 0x201);
  set(NV4097_SET_DEPTH_MASK, 1);
  setf(NV4097_SET_DEPTH_BOUNDS_MAX, 1.0f);
  set(NV4097_SET_DITHER_ENABLE, 1);
  set(NV4097_SET_FRONT_FACE, 0x901);
  set(NV4097_SET_LINE_WIDTH, 8);
  set(NV4097_SET_LOGIC_OP, 0x1503);
  setf(NV4097_SET_POINT_SIZE, 1.0f);
  set(NV4097_SET_RESTART_INDEX, 0xFFFFFFFFu);
  set(NV4097_SET_SCISSOR_HORIZONTAL, 0x10000000);
  set(NV4097_SET_SCISSOR_VERTICAL, 0x10000000);
  set(NV4097_SET_SHADE_MODE, 0x1D01);
  set(NV4097_SET_FOG_MODE, 0x800);
  set(NV4097_SET_FRONT_POLYGON_MODE, 0x1B02);
  set(NV4097_SET_BACK_POLYGON_MODE, 0x1B02);
  set(NV4097_SET_SHADER_PROGRAM, 1);
  for (u32 i = 0; i < 16; ++i) {
    set(NV4097_SET_TEXTURE_FORMAT + i * 0x20, (1u << 16) | (TEX_R5G6B5 << 8) | (2u << 4) | 1u);
    set(NV4097_SET_TEXTURE_ADDRESS + i * 0x20, 0x30101);
    set(NV4097_SET_TEXTURE_CONTROL0 + i * 0x20, 0x60000);
    set(NV4097_SET_TEXTURE_CONTROL1 + i * 0x20, 0xAAE4);
    set(NV4097_SET_TEXTURE_FILTER + i * 0x20, 0x2052000);
    set(NV4097_SET_VERTEX_DATA_ARRAY_FORMAT + i * 4, 2);
  }
  for (u32 i = 0; i < 4; ++i) set(NV4097_SET_VERTEX_TEXTURE_FORMAT + i * 0x20, (1u << 16) | ((TEX_X32_F | TEX_FLAG_LN) << 8) | (2u << 4) | 1u);
  set(NV3062_SET_COLOR_FORMAT, 0);
  set(NV3089_SET_CONTEXT_SURFACE, 0x313371C3);
}

SurfaceConfig decode_surface_config(const RegFile& rf) {
  SurfaceConfig c;
  const u32 fmt = rf.get(NV4097_SET_SURFACE_FORMAT);
  c.color_format = fmt & 0x1F;
  c.depth_format = (fmt >> 5) & 7;
  c.type = (fmt >> 8) & 0xF;
  c.antialias = (fmt >> 12) & 0xF;
  c.log2w = (fmt >> 16) & 0xFF;
  c.log2h = (fmt >> 24) & 0xFF;
  const u32 h = rf.get(NV4097_SET_SURFACE_CLIP_HORIZONTAL), v = rf.get(NV4097_SET_SURFACE_CLIP_VERTICAL);
  c.clip_x = h & 0xFFFF;
  c.width = h >> 16;
  c.clip_y = v & 0xFFFF;
  c.height = v >> 16;
  c.color_mask = rf.get(NV4097_SET_SURFACE_COLOR_TARGET) & 0xF;
  const u32 offs[4] = {NV4097_SET_SURFACE_COLOR_AOFFSET, NV4097_SET_SURFACE_COLOR_BOFFSET, NV4097_SET_SURFACE_COLOR_COFFSET, NV4097_SET_SURFACE_COLOR_DOFFSET};
  const u32 pitches[4] = {NV4097_SET_SURFACE_PITCH_A, NV4097_SET_SURFACE_PITCH_B, NV4097_SET_SURFACE_PITCH_C, NV4097_SET_SURFACE_PITCH_D};
  const u32 dmas[4] = {NV4097_SET_CONTEXT_DMA_COLOR_A, NV4097_SET_CONTEXT_DMA_COLOR_B, NV4097_SET_CONTEXT_DMA_COLOR_C, NV4097_SET_CONTEXT_DMA_COLOR_D};
  for (int i = 0; i < 4; ++i) {
    c.color[i].offset = rf.get(offs[i]);
    c.color[i].pitch = rf.get(pitches[i]);
    c.color[i].location = dma_location(rf.get(dmas[i]));
  }
  c.depth.offset = rf.get(NV4097_SET_SURFACE_ZETA_OFFSET);
  c.depth.pitch = rf.get(NV4097_SET_SURFACE_PITCH_Z);
  c.depth.location = dma_location(rf.get(NV4097_SET_CONTEXT_DMA_ZETA));
  return c;
}

VertexArrayDesc decode_vertex_array(const RegFile& rf, u32 slot) {
  VertexArrayDesc d;
  const u32 f = rf.get(NV4097_SET_VERTEX_DATA_ARRAY_FORMAT + slot * 4);
  d.type = f & 0xF;
  d.size = (f >> 4) & 0xF;
  d.stride = (f >> 8) & 0xFF;
  d.frequency = f >> 16;
  const u32 o = rf.get(NV4097_SET_VERTEX_DATA_ARRAY_OFFSET + slot * 4);
  d.location = o >> 31;
  d.offset = o & 0x7FFFFFFF;
  return d;
}

TextureUnit decode_texture_unit(const RegFile& rf, u32 unit, bool vertex) {
  TextureUnit t;
  const u32 base = vertex ? NV4097_SET_VERTEX_TEXTURE_OFFSET + unit * 0x20 : NV4097_SET_TEXTURE_OFFSET + unit * 0x20;
  const u32 off = rf.get(base), fmt = rf.get(base + 4), addr = rf.get(base + 8), c0 = rf.get(base + 12), filter = rf.get(base + 20),
            rect = rf.get(base + 24);
  t.offset = off & 0x7FFFFFFF;
  t.location = (fmt & 3) == 2 ? 1 : 0;  // value - 1: 1 = local, 2 = main
  t.cube = (fmt >> 2) & 1;
  t.border_type = (fmt >> 3) & 1;
  t.dim = (fmt >> 4) & 0xF;
  t.format = (fmt >> 8) & 0xFF;
  t.base_format = t.format & ~(TEX_FLAG_LN | TEX_FLAG_UN);
  t.linear = (t.format & TEX_FLAG_LN) != 0;
  t.unnormalised = (t.format & TEX_FLAG_UN) != 0;
  t.mips = fmt >> 16;
  t.wrap_s = addr & 0xF;
  t.wrap_t = (addr >> 8) & 0xF;
  t.wrap_r = (addr >> 16) & 0xF;
  t.unsigned_remap = (addr >> 12) & 0xF;
  t.gamma = (addr >> 20) & 0xF;
  t.signed_remap = (addr >> 24) & 0xF;
  t.zfunc = addr >> 28;
  t.enabled = (c0 >> 31) & 1;
  t.alpha_kill = (c0 >> 2) & 1;
  t.aniso = (c0 >> 4) & 7;
  t.max_lod = static_cast<float>((c0 >> 7) & 0xFFF) / 256.0f;
  t.min_lod = static_cast<float>((c0 >> 19) & 0xFFF) / 256.0f;
  t.remap = vertex ? 0xAAE4 : rf.get(base + 16);
  t.filter = filter;
  {
    s32 b = filter & 0x1FFF;
    if (b & 0x1000) b -= 0x2000;  // 13 bit signed, 8 fractional bits
    t.bias = static_cast<float>(b) / 256.0f;
  }
  t.min_filter = (filter >> 16) & 7;
  t.mag_filter = (filter >> 24) & 7;
  t.border_color = rf.get(base + 28);
  t.height = rect & 0xFFFF;
  t.width = rect >> 16;
  t.pitch = (vertex ? rf.get(base + 16) : rf.get(NV4097_SET_TEXTURE_CONTROL3 + unit * 4)) & 0xFFFFF;
  t.depth = vertex ? rf.get(base + 16) >> 20 : rf.get(NV4097_SET_TEXTURE_CONTROL3 + unit * 4) >> 20;
  if (!t.depth) t.depth = 1;
  if (t.dim == 1) t.height = 1;
  return t;
}

}  // namespace ps3rt::rsx
