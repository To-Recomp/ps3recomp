// Translation of RSX shader microcode (NV40 vertex / fragment programs) to GLSL 4.30.
//
// Fragment program ucode (in guest memory) is a sequence of 16 byte instructions. Every 32 bit word is stored big endian with its two
// 16 bit halves exchanged: the word the hardware decodes is rotl16(be32(memory word)). Word 0 holds the destination/opcode fields, words
// 1..3 the three sources. An instruction that has a constant source (register type 2) is followed by 16 bytes of literal vec4 data in
// the same word layout; the literal is read as constant data, so games patch it in place (the translation keeps literals out of the
// code and loads them through a uniform block instead).
//
// Vertex program ucode is the transform program the guest uploaded: 4 big endian words (already native here) per instruction.
#pragma once
#include <string>
#include <vector>

#include "ps3rt/types.hpp"

namespace ps3rt::rsx {

// Uniform block bindings shared between the generated shaders and the backend.
constexpr int kBindVsState = 0, kBindVsConst = 1, kBindFsState = 2, kBindFsConst = 3;
constexpr int kVertexConstCount = 468;
constexpr int kVertexProgramMax = 512;  // instructions
// std140 block of the fragment shader state (fog, alpha test, window position transform)
struct FsStateBlock {
  float fog_params[4];     // x = param0, y = param1
  u32 fog_mode, alpha_func, alpha_test, flags;  // flags bit0: window origin is the bottom
  float alpha_ref[4];      // x
  float wpos[4];           // y' = wpos[0] * y + wpos[1] (y counted from the top of the surface); x' = x + wpos[2]
};
// std140 block of the vertex shader state
struct VsStateBlock {
  float scale[4];     // clip-space transform of the viewport: x' = x * scale.x + w * bias.x ...
  float bias[4];
  float misc[4];      // x = point size
  u32 clip_bits[4];   // x = user clip plane control register, y = transform branch bits
};

// ---- fragment programs ----
struct FpInst {
  u32 pc = 0;       // index in 16 byte units (literals count)
  u32 w[4] = {};    // decoded words: dst, src0, src1, src2
  bool has_literal = false;
  u32 lit[4] = {};
  u32 opcode = 0;
};
struct FpProgram {
  std::vector<FpInst> inst;
  u32 length_bytes = 0;                 // up to and including the last instruction (and its literal)
  std::vector<u32> literal_offsets;     // byte offsets of the literal vec4s, in program order
};
// Splits the ucode into instructions. Returns false (err) when no END instruction exists within `avail` bytes.
bool parse_fragment_program(const u8* ucode, size_t avail, FpProgram& out, std::string& err);

struct FpTranslateState {
  u32 ctrl = 0;                 // NV4097_SET_SHADER_CONTROL
  u8 tex_dim[16] = {};          // 0 unused, 1 = 1D, 2 = 2D, 3 = 3D, 4 = cube
  u32 tex_unnormalised = 0;     // mask of units sampled with non normalised coordinates
  u32 tex_shadow = 0;           // mask of depth textures sampled with comparison
  u32 mrt_count = 1;
  bool flat_shading = false;
  bool two_sided_diffuse = false;   // two sided lighting is on and the vertex program writes the back diffuse colour
  bool two_sided_specular = false;  // ... and the back specular colour
  u32 texcoord_ctrl = 0;        // NV4097_SET_POINT_SPRITE_CONTROL / texcoord 2D mask bits as the guest set them (low 10 bits: point sprite)
};
struct FpTranslation {
  std::string glsl;
  u32 tex_used = 0;     // mask of texture units the program samples
  bool uses_kill = false;
  bool writes_depth = false;
  u32 literal_count = 0;
};
// Mask of the texture units the program samples (TEX/TXP/TXD/TXL/TXB), without translating it.
u32 fragment_program_texture_mask(const FpProgram& prog);
bool translate_fragment_program(const FpProgram& prog, const FpTranslateState& st, FpTranslation& out, std::string& err);

// ---- vertex programs ----
struct VpTranslateState {
  u32 start = 0;           // first instruction (NV4097_SET_TRANSFORM_PROGRAM_START)
  u32 output_mask = 0;     // NV4097_SET_VERTEX_ATTRIB_OUTPUT_MASK
  u8 tex_dim[4] = {};      // vertex texture dimensions (1D/2D/3D/cube as above)
  bool flat_shading = false;
};
struct VpTranslation {
  std::string glsl;
  u32 inputs_read = 0;     // attribute slots the program reads
  u32 vtex_used = 0;
  bool indexed_constants = false;
  u32 clip_planes = 0;     // user clip distances the shader writes (bit i = plane i)
};
bool translate_vertex_program(const u32* words, u32 instruction_count, const VpTranslateState& st, VpTranslation& out, std::string& err);

// GLSL locations of the varyings (identical in both stages).
enum : int { kVaryCol0 = 0, kVaryCol1 = 1, kVaryBfc0 = 2, kVaryBfc1 = 3, kVaryFog = 4, kVaryTex0 = 5 /* .. 14 */ };

}  // namespace ps3rt::rsx
