// Pure data-format helpers of the RSX: texture layouts (linear / Morton swizzled), texel decoding to a canonical form, vertex
// attribute decoding, render target pixel packing and the GCM -> host state tables. No GL, no guest memory: everything here is
// tested with hand computed vectors.
#pragma once
#include <cstring>
#include <string>
#include <vector>

#include "ps3rt/types.hpp"

namespace ps3rt::rsx {

// ---- bit helpers ----
inline u16 be16(const u8* p) { return static_cast<u16>((p[0] << 8) | p[1]); }
inline u32 be32(const u8* p) { return (u32(p[0]) << 24) | (u32(p[1]) << 16) | (u32(p[2]) << 8) | p[3]; }
inline void put_be16(u8* p, u32 v) { p[0] = static_cast<u8>(v >> 8); p[1] = static_cast<u8>(v); }
inline void put_be32(u8* p, u32 v) { p[0] = static_cast<u8>(v >> 24); p[1] = static_cast<u8>(v >> 16); p[2] = static_cast<u8>(v >> 8); p[3] = static_cast<u8>(v); }
float half_to_float(u16 h);
u16 float_to_half(float f);
inline float bits_to_float(u32 v) { float f; std::memcpy(&f, &v, 4); return f; }

// ---- texture formats (CELL_GCM_TEXTURE_*, without the LN / UN flag bits) ----
enum : u32 {
  TEX_B8 = 0x81, TEX_A1R5G5B5 = 0x82, TEX_A4R4G4B4 = 0x83, TEX_R5G6B5 = 0x84, TEX_A8R8G8B8 = 0x85, TEX_DXT1 = 0x86, TEX_DXT23 = 0x87,
  TEX_DXT45 = 0x88, TEX_G8B8 = 0x8B, TEX_B8R8_G8R8 = 0x8D, TEX_R8B8_R8G8 = 0x8E, TEX_R6G5B5 = 0x8F, TEX_DEPTH24_D8 = 0x90,
  TEX_DEPTH24_D8_FLOAT = 0x91, TEX_DEPTH16 = 0x92, TEX_DEPTH16_FLOAT = 0x93, TEX_X16 = 0x94, TEX_Y16_X16 = 0x95, TEX_R5G5B5A1 = 0x97,
  TEX_HILO8 = 0x98, TEX_HILO_S8 = 0x99, TEX_W16Z16Y16X16_F = 0x9A, TEX_W32Z32Y32X32_F = 0x9B, TEX_X32_F = 0x9C, TEX_D1R5G5B5 = 0x9D,
  TEX_D8R8G8B8 = 0x9E, TEX_Y16_X16_F = 0x9F,
  TEX_FLAG_LN = 0x20,  // linear (pitched); absent = swizzled
  TEX_FLAG_UN = 0x40,  // unnormalised coordinates
};

struct TexFormatInfo {
  u32 block_bytes = 0;   // bytes of one block (one texel, or a 4x4 block for DXT)
  u32 block_texels = 1;  // block edge in texels: 1, or 4 for DXT
  bool compressed = false;
  bool depth = false;
  bool valid = false;
};
TexFormatInfo tex_format_info(u32 base_format);

// Index of texel (x, y, z) in Morton (swizzled) order of a w x h x d image of power-of-two sizes: bits of x, y, z are interleaved from
// the least significant bit up (x first); once the smaller dimensions run out of bits the remaining bits of the larger ones follow
// linearly. Result is a texel (block) index, to be multiplied by the block size.
u32 morton_index(u32 x, u32 y, u32 z, u32 w, u32 h, u32 d);

struct TexDesc {
  u32 format = 0;  // base format (flags removed)
  bool linear = false;
  bool cube = false;
  u32 dim = 2;     // 1, 2 or 3
  u32 width = 1, height = 1, depth = 1;
  u32 pitch = 0;   // bytes, linear only
  u32 mips = 1;
};

struct TexSubLayout {
  u32 layer = 0, level = 0;
  u32 offset = 0;       // byte offset from the texture base
  u32 width = 1, height = 1, depth = 1;  // texels of this level
  u32 pitch = 0;        // bytes per block row
  u32 bytes = 0;        // size of the level
};
// Offsets of every (layer, level) following the hardware layout: mips follow each other without padding, cube faces start on
// 128 byte boundaries (swizzled) and linear levels use the texture pitch for the first level and tightly packed rows after it.
std::vector<TexSubLayout> texture_layout(const TexDesc& d);
// Total bytes the texture covers.
u32 texture_total_bytes(const TexDesc& d);

enum class Canon { Rgba8, Rgba32f, R32f };
struct DecodedImage {
  Canon kind = Canon::Rgba8;
  u32 width = 0, height = 0, depth = 0;
  std::vector<u8> data;  // Rgba8: R,G,B,A bytes; Rgba32f: 4 floats; R32f: 1 float. Rows top to bottom, slices front to back.
};
// Decodes one level to the canonical form. `src` points at the level data (TexSubLayout::offset applied). The result already holds the
// format's default channel order: ARGB source channels of the hardware become R,G,B,A of the host image (B8 -> A=1, R=G=B=value, ...).
// Returns false and sets `err` for formats that are not implemented.
bool decode_texture_level(const TexDesc& d, const TexSubLayout& l, const u8* src, DecodedImage& out, std::string& err);

// For each host output channel (R,G,B,A) the canonical channel it reads after the guest's remap register (TEXTURE_CONTROL1): 0..3 =
// R,G,B,A of the canonical image, 4 = constant 0, 5 = constant 1. The remap register holds, for output A,R,G,B in 2-bit fields at bit
// 0,2,4,6, the source channel (0=A 1=R 2=G 3=B) and at bit 8,10,12,14 the control (0 = output 0, 1 = output 1, 2 = remap).
void decode_remap(u32 remap_reg, int out_rgba[4]);

// DXT block decoders (4x4 RGBA8 output)
void decode_dxt1_block(const u8* b, u8 out[16][4]);
void decode_dxt3_block(const u8* b, u8 out[16][4]);
void decode_dxt5_block(const u8* b, u8 out[16][4]);

// ---- render target pixel formats ----
enum : u32 {
  SURF_X1R5G5B5_Z1R5G5B5 = 1, SURF_X1R5G5B5_O1R5G5B5 = 2, SURF_R5G6B5 = 3, SURF_X8R8G8B8_Z8R8G8B8 = 4, SURF_X8R8G8B8_O8R8G8B8 = 5,
  SURF_A8R8G8B8 = 8, SURF_B8 = 9, SURF_G8B8 = 10, SURF_F_W16Z16Y16X16 = 11, SURF_F_W32Z32Y32X32 = 12, SURF_F_X32 = 13,
  SURF_X8B8G8R8_Z8B8G8R8 = 14, SURF_X8B8G8R8_O8B8G8R8 = 15, SURF_A8B8G8R8 = 16,
  SURF_Z16 = 1, SURF_Z24S8 = 2,  // depth formats
  SURF_TYPE_PITCH = 1, SURF_TYPE_SWIZZLE = 2,
};
u32 surface_color_bytes(u32 fmt);  // 0 when unknown
bool surface_color_is_float(u32 fmt);
// Host image of a colour target: Rgba8 for the integer formats, Rgba16f / Rgba32f for float ones.
// Conversion between one pixel of host RGBA (floats 0..1 for integer formats) lives in the pack/unpack functions below.
void surface_pack_pixel(u32 fmt, const u8 rgba[4], u8* dst);          // integer formats: host RGBA8 -> guest BE bytes
void surface_unpack_pixel(u32 fmt, const u8* src, u8 rgba[4]);        // guest bytes -> host RGBA8
// The same for `n` consecutive pixels of one row (format dispatch once per run, a tight loop per format): host RGBA8 <-> guest bytes.
void surface_pack_run(u32 fmt, const u8* rgba, u8* dst, u32 n);
void surface_unpack_run(u32 fmt, const u8* src, u8* rgba, u32 n);
// Pixel (x, y) address inside a surface: pitched: y*pitch + x*bpp; swizzled: Morton index of the w x h surface times bpp.
u32 surface_pixel_offset(bool swizzled, u32 x, u32 y, u32 w, u32 h, u32 pitch, u32 bpp);

// ---- vertex attributes ----
enum : u32 { VTX_S1 = 1, VTX_F = 2, VTX_SF = 3, VTX_UB = 4, VTX_S32K = 5, VTX_CMP = 6, VTX_UB256 = 7 };
// Bytes one vertex of this attribute occupies in the guest array (size = component count 1..4); 0 for an invalid combination.
u32 vertex_attrib_bytes(u32 type, u32 size);
// Decodes the vertex at `src` to four floats; missing components are (0,0,0,1). False for an invalid type/size.
bool decode_vertex_attrib(u32 type, u32 size, const u8* src, float out[4]);

// ---- GCM -> host state (0 / false when the guest value is not a valid enum) ----
bool blend_factor_valid(u32 gcm);
bool blend_equation_valid(u32 gcm);
bool compare_func_valid(u32 gcm);  // CELL_GCM_NEVER..ALWAYS: equal to the GL values
bool stencil_op_valid(u32 gcm);
bool logic_op_valid(u32 gcm);

}  // namespace ps3rt::rsx
