// OpenGL backend: surfaces, textures, shaders, draw / clear / present.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <set>

#include "ps3rt/host.hpp"
#include "rsx_backend.hpp"
#include "png_writer.hpp"
#include <cstdlib>
#include <cstdio>
#include "rsx_formats.hpp"

namespace ps3rt::rsx {

RsxStats g_rsx_stats;
std::atomic<u64> g_rsx_vblanks{0};

namespace {
// Section timer for draw(): SEC(n) closes the previous section and starts section n.
struct SecTimer {
  std::chrono::steady_clock::time_point t = std::chrono::steady_clock::now();
  int cur = -1;
  void mark(int next) {
    const auto n = std::chrono::steady_clock::now();
    if (cur >= 0) g_rsx_stats.sec_us[cur] += std::chrono::duration_cast<std::chrono::microseconds>(n - t).count();
    t = n;
    cur = next;
  }
};
}  // namespace

static bool debug_log_shader() {
  static const bool on = [] {
    const char* e = std::getenv("PS3RT_RSX_LOG");
    return e && std::strstr(e, "shader");
  }();
  return on;
}

// PS3RT_RSX_LOG=draw logs every draw; PS3RT_RSX_LOG=drawframe only the draws of flip number PS3RT_RSX_DUMP_FRAME (a full log slows a run down
// to a crawl).
static bool debug_log_draw(u64 frame_epoch) {
  static const char* e = std::getenv("PS3RT_RSX_LOG");
  static const bool all = e && std::strstr(e, "draw") && !std::strstr(e, "drawframe");
  static const bool one = e && std::strstr(e, "drawframe");
  static const long frame_n = std::getenv("PS3RT_RSX_DUMP_FRAME") ? std::atol(std::getenv("PS3RT_RSX_DUMP_FRAME")) : -1;
  return all || (one && static_cast<long>(frame_epoch) - 1 == frame_n);
}

static bool debug_log_draw_frames() {
  static const char* e = std::getenv("PS3RT_RSX_LOG");
  return e && std::strstr(e, "drawframe");
}

using namespace gl;

namespace {

u64 fnv(const void* data, size_t n, u64 h = 0xcbf29ce484222325ull) {
  const u8* p = static_cast<const u8*>(data);
  for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 0x100000001b3ull;
  return h;
}
u64 mix64(u64 h, u64 v) {
  h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
  return h;
}

// log each distinct message once
void note_once(const std::string& msg) {
  static std::set<std::string> seen;
  static std::mutex m;
  std::lock_guard<std::mutex> lk(m);
  if (seen.insert(msg).second) log(LogLevel::Warn, "[rsx] %s", msg.c_str());
}

GLenum swz_enum(int v, bool single_channel) {
  switch (v) {
    case 0: return GL_RED;
    case 1: return single_channel ? GL_RED : GL_GREEN;
    case 2: return single_channel ? GL_RED : GL_BLUE;
    case 3: return single_channel ? GL_RED : GL_ALPHA;
    case 4: return GL_ZERO;
    default: return GL_ONE;
  }
}

GLenum wrap_mode(u32 w) {
  switch (w) {
    case 1: return GL_REPEAT;
    case 2: return GL_MIRRORED_REPEAT;
    case 3: return GL_CLAMP_TO_EDGE;
    case 4: return GL_CLAMP_TO_BORDER;
    case 5: return GL_CLAMP_TO_EDGE;
    case 6: return GL_MIRROR_CLAMP_TO_EDGE;
    case 7: return GL_CLAMP_TO_BORDER;
    case 8: return GL_MIRROR_CLAMP_TO_EDGE;
    default: note_once("texture wrap mode " + std::to_string(w) + " is not implemented, using REPEAT"); return GL_REPEAT;
  }
}

}  // namespace

struct GlBackend::Surface {
  bool depth = false;
  u32 location = 0, offset = 0, pitch = 0, fmt = 0;
  bool swizzled = false;
  u32 w = 0, h = 0;
  GLuint tex = 0;
  u64 uid = 0;  // never reused (GL texture names are): identifies the attachment of the shared fbo
  GLenum internal = 0;
  bool dirty = false;
  u64 gen = 0;  // bumped by every change of the host image (draw, clear, upload): a copy of it made earlier is stale
  u64 used = 0;
  u32 bytes() const;
  int swz[4] = {-1, -1, -1, -1};
};

u32 GlBackend::Surface::bytes() const {
  const u32 bpp = depth ? (fmt == SURF_Z16 ? 2u : 4u) : surface_color_bytes(fmt);
  return swizzled ? w * h * bpp : pitch * h;
}

struct GlBackend::TexEntry {
  GLuint tex = 0;
  GLenum target = GL_TEXTURE_2D;
  Canon kind = Canon::Rgba8;
  u32 location = 0, offset = 0, bytes = 0;
  u64 hash = 0;
  u64 validated_frame = 0, validated_write = 0;
  u64 used = 0;
  int swz[4] = {-1, -1, -1, -1};
  bool srgb = false;
  // GPU copy of rows of a live render target (no guest memory involved): the surface (uid) and its generation the copy was made from, 0 for a texture made from guest memory
  u64 src_uid = 0, src_gen = 0;
};

struct VsEntry {
  GLuint shader = 0;
  VpTranslation info;
};
struct FsEntry {
  GLuint shader = 0;
  FpTranslation info;
};

struct GlBackend::Impl {
  Api& gl;
  GuestMem& mem;
  GLuint vao = 0, vbo = 0, ibo = 0, fbo = 0, read_fbo = 0, ubo[4] = {};
  GLuint dummy_tex[5] = {};  // 1D 2D 3D cube + vertex dummy
  GLuint frame_tex = 0, display_tex = 0;
  u32 frame_w = 0, frame_h = 0, display_w = 0, display_h = 0;
  std::vector<std::unique_ptr<Surface>> surfaces;
  std::unordered_map<u64, std::unique_ptr<TexEntry>> textures;
  std::unordered_map<u64, GLuint> samplers;
  std::unordered_map<u64, VsEntry> vs_cache;
  std::unordered_map<u64, FsEntry> fs_cache;
  std::unordered_map<u64, GLuint> prog_cache;
  u64 frame_epoch = 1, write_epoch = 1, use_counter = 1;
  // cached uniform data
  u32 vc_last[512 * 4];
  bool vc_valid = false;
  u64 vp_gen_hash_gen = ~0ull, vp_hash = 0;
  GLuint current_program = 0;
  u64 draws = 0;
  u64 surface_uid = 0;
  u64 fbo_sig = 0;
  bool fbo_sig_valid = false;  // attachments of `fbo` as last bound by bind_targets (other users of the fbo must clear this)
  GLint max_aniso_i = 0;
  float max_aniso = 1.0f;

  Impl(Api& g, GuestMem& m) : gl(g), mem(m) {}

  bool init(std::string& err);
  // ---- surfaces ----
  Surface* find_surface(bool depth, u32 loc, u32 off, u32 fmt, u32 w, u32 h, u32 pitch, bool swz);
  Surface* get_surface(bool depth, u32 loc, u32 off, u32 fmt, u32 w, u32 h, u32 pitch, bool swz);
  void create_texture(Surface& s);
  void upload_surface(Surface& s);
  void flush_surface(Surface& s);
  void drop_surface(size_t index);
  // ---- targets ----
  struct Targets {
    Surface* color[4] = {};
    Surface* depth = nullptr;
    u32 w = 0, h = 0;  // size of the host surfaces: the logical size times the sample counts below
    u32 lw = 0, lh = 0;  // logical size: what the guest's viewport, scissor and clear rectangle are in
    u32 sx = 1;  // samples per pixel across (2 for every antialiasing mode, none down): rendered as that many pixels
    int ncolor = 0;
  };
  bool bind_targets(const RegFile& rf, const SurfaceConfig& sc, Targets& t, std::string& err);
  // ---- shaders ----
  GLuint compile(GLenum type, const std::string& src, std::string& err);
  GLuint program(GLuint vs, GLuint fs, std::string& err);
  // ---- textures ----
  bool bind_texture(u32 unit, const TextureUnit& tu, bool vertex, const char* what);
  TexEntry* get_texture(const TextureUnit& tu, std::string& err);
  GLuint sampler_for(const TextureUnit& tu, bool has_mips, bool depth_tex);
  Surface* surface_for_texture(const TextureUnit& tu);
  Surface* surface_holding_rows(const TextureUnit& tu, u32 width, u32 height, u32 pitch);
  void flush_overlapping(u32 loc, u32 off, u32 size, const char* why, bool only_dirty = true);
  void set_swizzle(GLenum target, GLuint tex, int cur[4], const int want[4]);
  // ---- state ----
  void apply_state(const RegFile& rf, const SurfaceConfig& sc, const Targets& t, bool draw);
};

bool GlBackend::Impl::init(std::string& err) {
  const char* v = reinterpret_cast<const char*>(gl.glGetString(GL_VERSION));
  log(LogLevel::Info, "[rsx] OpenGL %s on %s", v ? v : "?", reinterpret_cast<const char*>(gl.glGetString(GL_RENDERER)));
  gl.glGenVertexArrays(1, &vao);
  gl.glBindVertexArray(vao);
  gl.glGenBuffers(1, &vbo);
  gl.glGenBuffers(1, &ibo);
  gl.glGenBuffers(4, ubo);
  gl.glGenFramebuffers(1, &fbo);
  gl.glGenFramebuffers(1, &read_fbo);
  const u32 ubo_size[4] = {64, 512 * 16, 64, 512 * 16};
  for (int i = 0; i < 4; ++i) {
    gl.glBindBuffer(GL_UNIFORM_BUFFER, ubo[i]);
    gl.glBufferData(GL_UNIFORM_BUFFER, ubo_size[i], nullptr, GL_DYNAMIC_DRAW);
    gl.glBindBufferBase(GL_UNIFORM_BUFFER, i, ubo[i]);
  }
  const u8 zero[4] = {0, 0, 0, 0};
  gl.glGenTextures(5, dummy_tex);
  gl.glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  gl.glBindTexture(GL_TEXTURE_1D, dummy_tex[0]);
  gl.glTexImage1D(GL_TEXTURE_1D, 0, GL_RGBA8, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, zero);
  gl.glBindTexture(GL_TEXTURE_2D, dummy_tex[1]);
  gl.glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, zero);
  gl.glBindTexture(GL_TEXTURE_3D, dummy_tex[2]);
  gl.glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA8, 1, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, zero);
  gl.glBindTexture(GL_TEXTURE_CUBE_MAP, dummy_tex[3]);
  for (int f = 0; f < 6; ++f) gl.glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + f, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, zero);
  gl.glGetIntegerv(0x84FF /*GL_MAX_TEXTURE_MAX_ANISOTROPY*/, &max_aniso_i);
  gl.glGetError();
  max_aniso = max_aniso_i > 0 ? static_cast<float>(max_aniso_i) : 1.0f;
  gl.glEnable(GL_PROGRAM_POINT_SIZE);
  if (gl.glGetError() != GL_NO_ERROR) {
    err = "OpenGL context is unusable (glEnable failed)";
    return false;
  }
  return true;
}

// ---------------------------------------------------------------- surfaces

GlBackend::Surface* GlBackend::Impl::find_surface(bool depth, u32 loc, u32 off, u32 fmt, u32 w, u32 h, u32 pitch, bool swz) {
  // A pitch surface at the same address and pitch that is at least as large also serves smaller clips: a draw into the top-left
  // w x h corner renders there (viewport and scissor are the clip), so a guest alternating between two clip sizes of one buffer
  // does not recreate and re-upload the surface every time.
  for (auto& s : surfaces)
    if (s->depth == depth && s->location == loc && s->offset == off && s->fmt == fmt && s->swizzled == swz && (swz || s->pitch == pitch) &&
        (swz ? (s->w == w && s->h == h) : (s->w >= w && s->h >= h)))
      return s.get();
  return nullptr;
}

void GlBackend::Impl::create_texture(Surface& s) {
  gl.glGenTextures(1, &s.tex);
  gl.glBindTexture(GL_TEXTURE_2D, s.tex);
  GLenum fmt = GL_RGBA, type = GL_UNSIGNED_BYTE;
  if (s.depth) {
    s.internal = s.fmt == SURF_Z16 ? GL_DEPTH_COMPONENT16 : GL_DEPTH24_STENCIL8;
    fmt = s.fmt == SURF_Z16 ? GL_DEPTH_COMPONENT : GL_DEPTH_STENCIL;
    type = s.fmt == SURF_Z16 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT_24_8;
  } else if (s.fmt == SURF_F_W16Z16Y16X16) {
    s.internal = GL_RGBA16F;
    type = GL_FLOAT;
  } else if (s.fmt == SURF_F_W32Z32Y32X32 || s.fmt == SURF_F_X32) {
    s.internal = GL_RGBA32F;
    type = GL_FLOAT;
  } else {
    s.internal = GL_RGBA8;
  }
  gl.glTexImage2D(GL_TEXTURE_2D, 0, s.internal, s.w, s.h, 0, fmt, type, nullptr);
  gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
  gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
}

GlBackend::Surface* GlBackend::Impl::get_surface(bool depth, u32 loc, u32 off, u32 fmt, u32 w, u32 h, u32 pitch, bool swz) {
  if (Surface* s = find_surface(depth, loc, off, fmt, w, h, pitch, swz)) {
    s->used = use_counter++;
    return s;
  }
  // same address with another geometry or format: its content is superseded
  for (size_t i = 0; i < surfaces.size();) {
    Surface& o = *surfaces[i];
    if (o.depth == depth && o.location == loc && o.offset == off) {
      if (o.dirty) flush_surface(o);
      drop_surface(i);
    } else {
      ++i;
    }
  }
  ++g_rsx_stats.sec_us[6];  // surface creations (counter, not microseconds)
  if (const char* e = std::getenv("PS3RT_RSX_LOG"); e && std::strstr(e, "surface"))
    std::fprintf(stderr, "[rsx surface] create %s loc %u off 0x%X fmt %u %ux%u pitch %u%s\n", depth ? "depth" : "colour", loc, off, fmt, w, h, pitch, swz ? " swizzled" : "");
  auto s = std::make_unique<Surface>();
  s->uid = ++surface_uid;
  s->depth = depth;
  s->location = loc;
  s->offset = off;
  s->fmt = fmt;
  s->w = w;
  s->h = h;
  s->pitch = pitch;
  s->swizzled = swz;
  s->used = use_counter++;
  create_texture(*s);
  if (!depth) upload_surface(*s);
  surfaces.push_back(std::move(s));
  return surfaces.back().get();
}

void GlBackend::Impl::drop_surface(size_t i) {
  gl.glDeleteTextures(1, &surfaces[i]->tex);
  surfaces.erase(surfaces.begin() + i);
}

void GlBackend::Impl::upload_surface(Surface& s) {
  if (s.depth) return;
  ++s.gen;
  const u32 bpp = surface_color_bytes(s.fmt);
  if (!bpp) {
    note_once("render target format " + std::to_string(s.fmt) + " has no host conversion; contents start undefined");
    return;
  }
  const u32 pitch = s.swizzled ? s.w * bpp : s.pitch;
  if (!pitch || pitch < s.w * bpp) return;
  std::vector<u8> raw(static_cast<size_t>(s.swizzled ? s.w * s.h * bpp : pitch * s.h));
  if (!mem.copy_from(s.location, s.offset, raw.data(), static_cast<u32>(raw.size()))) return;  // unmapped: stays undefined
  gl.glBindTexture(GL_TEXTURE_2D, s.tex);
  if (s.fmt == SURF_F_W16Z16Y16X16 || s.fmt == SURF_F_W32Z32Y32X32 || s.fmt == SURF_F_X32) {
    std::vector<float> px(static_cast<size_t>(s.w) * s.h * 4);
    for (u32 y = 0; y < s.h; ++y)
      for (u32 x = 0; x < s.w; ++x) {
        const u8* p = &raw[surface_pixel_offset(s.swizzled, x, y, s.w, s.h, pitch, bpp)];
        float* o = &px[(static_cast<size_t>(y) * s.w + x) * 4];
        if (s.fmt == SURF_F_W16Z16Y16X16) { for (int k = 0; k < 4; ++k) o[k] = half_to_float(be16(p + 2 * k)); }
        else if (s.fmt == SURF_F_W32Z32Y32X32) { for (int k = 0; k < 4; ++k) o[k] = bits_to_float(be32(p + 4 * k)); }
        else { o[0] = bits_to_float(be32(p)); o[1] = o[2] = 0; o[3] = 1; }
      }
    gl.glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, s.w, s.h, GL_RGBA, GL_FLOAT, px.data());
    return;
  }
  std::vector<u8> px(static_cast<size_t>(s.w) * s.h * 4);
  for (u32 y = 0; y < s.h; ++y) {
    if (!s.swizzled) {
      surface_unpack_run(s.fmt, &raw[static_cast<size_t>(y) * pitch], &px[static_cast<size_t>(y) * s.w * 4], s.w);
      continue;
    }
    for (u32 x = 0; x < s.w; ++x) surface_unpack_pixel(s.fmt, &raw[surface_pixel_offset(true, x, y, s.w, s.h, pitch, bpp)], &px[(static_cast<size_t>(y) * s.w + x) * 4]);
  }
  gl.glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, s.w, s.h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
}

void GlBackend::Impl::flush_surface(Surface& s) {
  ++g_rsx_stats.sec_us[7];  // surface write-backs (counter)
  ScopedStatUs stat_timer(g_rsx_stats.flush_us);
  s.dirty = false;
  ++write_epoch;
  gl.glBindTexture(GL_TEXTURE_2D, s.tex);
  if (s.depth) {
    if (s.fmt == SURF_Z16) {
      std::vector<u16> d(static_cast<size_t>(s.w) * s.h);
      gl.glGetTexImage(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, d.data());
      std::vector<u8> out(d.size() * 2);
      for (u32 y = 0; y < s.h; ++y)
        for (u32 x = 0; x < s.w; ++x) {
          const u32 o = surface_pixel_offset(s.swizzled, x, y, s.w, s.h, s.pitch, 2);
          if (o + 2 <= out.size()) put_be16(&out[o], d[static_cast<size_t>(y) * s.w + x]);
        }
      mem.copy_to(s.location, s.offset, out.data(), static_cast<u32>(std::min<size_t>(out.size(), s.bytes())));
    } else {
      std::vector<u32> d(static_cast<size_t>(s.w) * s.h);
      gl.glGetTexImage(GL_TEXTURE_2D, 0, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, d.data());
      std::vector<u8> out(static_cast<size_t>(s.bytes()));
      for (u32 y = 0; y < s.h; ++y)
        for (u32 x = 0; x < s.w; ++x) {
          const u32 o = surface_pixel_offset(s.swizzled, x, y, s.w, s.h, s.pitch, 4);
          if (o + 4 <= out.size()) put_be32(&out[o], d[static_cast<size_t>(y) * s.w + x]);
        }
      mem.copy_to(s.location, s.offset, out.data(), static_cast<u32>(out.size()));
    }
    return;
  }
  const u32 bpp = surface_color_bytes(s.fmt);
  if (!bpp) {
    note_once("render target format " + std::to_string(s.fmt) + " cannot be written back");
    return;
  }
  std::vector<u8> out(static_cast<size_t>(s.bytes()));
  mem.copy_from(s.location, s.offset, out.data(), static_cast<u32>(out.size()));  // keep what the surface does not cover (row padding)
  const u32 pitch = s.swizzled ? s.w * bpp : s.pitch;
  if (s.fmt == SURF_F_W16Z16Y16X16 || s.fmt == SURF_F_W32Z32Y32X32 || s.fmt == SURF_F_X32) {
    std::vector<float> px(static_cast<size_t>(s.w) * s.h * 4);
    gl.glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, px.data());
    for (u32 y = 0; y < s.h; ++y)
      for (u32 x = 0; x < s.w; ++x) {
        u8* p = &out[surface_pixel_offset(s.swizzled, x, y, s.w, s.h, pitch, bpp)];
        const float* o = &px[(static_cast<size_t>(y) * s.w + x) * 4];
        if (s.fmt == SURF_F_W16Z16Y16X16) { for (int k = 0; k < 4; ++k) put_be16(p + 2 * k, float_to_half(o[k])); }
        else if (s.fmt == SURF_F_W32Z32Y32X32) { for (int k = 0; k < 4; ++k) { u32 b; std::memcpy(&b, &o[k], 4); put_be32(p + 4 * k, b); } }
        else { u32 b; std::memcpy(&b, &o[0], 4); put_be32(p, b); }
      }
  } else {
    std::vector<u8> px(static_cast<size_t>(s.w) * s.h * 4);
    gl.glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    for (u32 y = 0; y < s.h; ++y) {
      if (!s.swizzled) {
        surface_pack_run(s.fmt, &px[static_cast<size_t>(y) * s.w * 4], &out[static_cast<size_t>(y) * pitch], s.w);
        continue;
      }
      for (u32 x = 0; x < s.w; ++x) surface_pack_pixel(s.fmt, &px[(static_cast<size_t>(y) * s.w + x) * 4], &out[surface_pixel_offset(true, x, y, s.w, s.h, pitch, bpp)]);
    }
  }
  mem.copy_to(s.location, s.offset, out.data(), static_cast<u32>(out.size()));
}

void GlBackend::Impl::flush_overlapping(u32 loc, u32 off, u32 size, const char* why, bool only_dirty) {
  static const bool log_flush = [] {
    const char* e = std::getenv("PS3RT_RSX_LOG");
    return e && std::strstr(e, "flush");
  }();
  for (auto& s : surfaces) {
    if (s->location != loc) continue;
    const u32 b = s->bytes();
    if (off < s->offset + b && s->offset < off + size && (s->dirty || !only_dirty)) {
      if (log_flush)  // PS3RT_RSX_LOG=flush: every render target written back to guest memory, and the access that needed it
        std::fprintf(stderr, "[rsx flush] flip %llu: %s needs loc %u 0x%X+0x%X; surface 0x%X fmt %u %ux%u%s\n", static_cast<unsigned long long>(frame_epoch), why, loc, off, size, s->offset,
                     s->fmt, s->w, s->h, s->depth ? " depth" : "");
      flush_surface(*s);
    }
  }
}

// ---------------------------------------------------------------- targets

bool GlBackend::Impl::bind_targets(const RegFile& rf, const SurfaceConfig& sc, Targets& t, std::string& err) {
  (void)rf;
  if (!sc.width || !sc.height) {
    err = "draw with an empty surface clip (" + std::to_string(sc.width) + "x" + std::to_string(sc.height) + ")";
    return false;
  }
  if (sc.clip_x || sc.clip_y) note_once("surface clip origin (" + std::to_string(sc.clip_x) + "," + std::to_string(sc.clip_y) + ") is not offset by the host renderer");
  const bool swz = sc.type == SURF_TYPE_SWIZZLE;
  t.lw = swz ? 1u << sc.log2w : sc.width;
  t.lh = swz ? 1u << sc.log2h : sc.height;
  // A multisampled surface keeps its samples side by side: pitch and texture width double, the height stays. The game reads the surface back as a
  // texture of that many texels (2560x720 for a 1280x720 surface in every antialiasing mode, 4x included: Tales of Xillia reads its 4x surface
  // that way and keeps other data right after the 2560x720 rows). The samples are rendered as that many pixels (supersampling), so the texture is
  // the surface itself.
  t.sx = sc.antialias == 0 ? 1 : 2;
  if (sc.antialias > 3) note_once("surface antialiasing mode " + std::to_string(sc.antialias) + " is not known");
  if (const char* e = std::getenv("PS3RT_RSX_LOG"); e && std::strstr(e, "surface")) {  // one line per change of the surface setup
    static u64 last = 0;
    const u64 sig = (static_cast<u64>(sc.antialias) << 56) ^ (static_cast<u64>(sc.width) << 40) ^ (static_cast<u64>(sc.height) << 24) ^ (static_cast<u64>(sc.type) << 20) ^ sc.color_format ^ (static_cast<u64>(sc.depth_format) << 8);
    if (sig != last) {
      last = sig;
      std::fprintf(stderr, "[rsx surface] setup clip %ux%u antialias %u type %u colour fmt %u depth fmt %u\n", sc.width, sc.height, sc.antialias, sc.type, sc.color_format, sc.depth_format);
    }
  }
  t.w = t.lw * t.sx;
  t.h = t.lh;
  if (sc.type != SURF_TYPE_PITCH && sc.type != SURF_TYPE_SWIZZLE) {
    err = "surface type " + std::to_string(sc.type) + " is neither pitch nor swizzle";
    return false;
  }
  for (int i = 0; i < 4; ++i) {
    if (!(sc.color_mask & (1u << i))) continue;
    if (!surface_color_bytes(sc.color_format)) {
      err = "unsupported colour surface format " + std::to_string(sc.color_format);
      return false;
    }
    const SurfaceTarget& st = sc.color[i];
    if (!swz && st.pitch < t.w * surface_color_bytes(sc.color_format)) {
      err = "colour target " + std::to_string(i) + " pitch " + std::to_string(st.pitch) + " is smaller than a row";
      return false;
    }
    t.color[i] = get_surface(false, st.location, st.offset, sc.color_format, t.w, t.h, st.pitch, swz);
    ++t.ncolor;
  }
  if (sc.depth_format == SURF_Z16 || sc.depth_format == SURF_Z24S8) {
    t.depth = get_surface(true, sc.depth.location, sc.depth.offset, sc.depth_format, t.w, t.h, sc.depth.pitch ? sc.depth.pitch : t.w * (sc.depth_format == SURF_Z16 ? 2 : 4), swz);
  }
  gl.glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  // The attachments only change when the guest switches render targets: skip the rebinds and the completeness check otherwise.
  u64 sig = 0xcbf29ce484222325ull;
  for (int i = 0; i < 4; ++i) sig = mix64(sig, t.color[i] ? t.color[i]->uid : 0);
  sig = mix64(sig, t.depth ? t.depth->uid : 0);
  if (!fbo_sig_valid || sig != fbo_sig) {
    GLenum bufs[4];
    int n = 0;
    for (int i = 0; i < 4; ++i) {
      if (t.color[i]) {
        gl.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + i, GL_TEXTURE_2D, t.color[i]->tex, 0);
        bufs[i] = GL_COLOR_ATTACHMENT0 + i;
        n = i + 1;
      } else {
        gl.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + i, GL_TEXTURE_2D, 0, 0);
        bufs[i] = GL_NONE;
      }
    }
    gl.glDrawBuffers(std::max(n, 1), bufs);
    if (n == 0) gl.glReadBuffer(GL_NONE);
    gl.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
    gl.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
    if (t.depth) {
      gl.glFramebufferTexture2D(GL_FRAMEBUFFER, t.depth->fmt == SURF_Z16 ? GL_DEPTH_ATTACHMENT : GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, t.depth->tex, 0);
    }
    if (gl.glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
      err = "render target framebuffer is incomplete (colour format " + std::to_string(sc.color_format) + ", depth " + std::to_string(sc.depth_format) + ", " + std::to_string(t.w) + "x" + std::to_string(t.h) + ")";
      return false;
    }
    fbo_sig = sig;
    fbo_sig_valid = true;
  }
  return true;
}

// ---------------------------------------------------------------- shaders

GLuint GlBackend::Impl::compile(GLenum type, const std::string& src, std::string& err) {
  ++g_rsx_stats.shader_compiles;
  GLuint s = gl.glCreateShader(type);
  const char* p = src.c_str();
  gl.glShaderSource(s, 1, &p, nullptr);
  gl.glCompileShader(s);
  GLint ok = 0;
  gl.glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
  if (!ok) {
    GLint len = 0;
    gl.glGetShaderiv(s, GL_INFO_LOG_LENGTH, &len);
    std::string logs(static_cast<size_t>(std::max(len, 1)), '\0');
    gl.glGetShaderInfoLog(s, len, nullptr, logs.data());
    err = std::string(type == GL_VERTEX_SHADER ? "vertex" : "fragment") + " shader compile error: " + logs + "\n--- source ---\n" + src;
    gl.glDeleteShader(s);
    return 0;
  }
  return s;
}

GLuint GlBackend::Impl::program(GLuint vs, GLuint fs, std::string& err) {
  const u64 key = (static_cast<u64>(vs) << 32) | fs;
  auto it = prog_cache.find(key);
  if (it != prog_cache.end()) return it->second;
  GLuint p = gl.glCreateProgram();
  gl.glAttachShader(p, vs);
  gl.glAttachShader(p, fs);
  gl.glLinkProgram(p);
  GLint ok = 0;
  gl.glGetProgramiv(p, GL_LINK_STATUS, &ok);
  if (!ok) {
    GLint len = 0;
    gl.glGetProgramiv(p, GL_INFO_LOG_LENGTH, &len);
    std::string logs(static_cast<size_t>(std::max(len, 1)), '\0');
    gl.glGetProgramInfoLog(p, len, nullptr, logs.data());
    err = "program link error: " + logs;
    gl.glDeleteProgram(p);
    return 0;
  }
  prog_cache[key] = p;
  return p;
}

// ---------------------------------------------------------------- textures

// The one pitched A8R8G8B8 render target whose newest image is on the GPU (dirty) and that holds all `height` rows of a texture of `width` texels
// starting `tu.offset - surface offset` bytes in (a whole number of rows). Null when no target or more than one target overlaps the texture.
GlBackend::Surface* GlBackend::Impl::surface_holding_rows(const TextureUnit& tu, u32 width, u32 height, u32 pitch) {
  Surface* found = nullptr;
  const u32 bytes = pitch * (height ? height - 1 : 0) + width * 4;
  for (auto& s : surfaces) {
    if (s->location != tu.location || s->depth || s->offset >= tu.offset + bytes || tu.offset >= s->offset + s->bytes()) continue;  // no overlap
    if (found || !s->dirty || s->swizzled || s->fmt != SURF_A8R8G8B8 || s->pitch != pitch || tu.offset < s->offset || (tu.offset - s->offset) % s->pitch) return nullptr;
    const u32 row0 = (tu.offset - s->offset) / s->pitch;
    if (width > s->w || row0 + height > s->h) return nullptr;
    found = s.get();
  }
  return found;
}

GlBackend::Surface* GlBackend::Impl::surface_for_texture(const TextureUnit& tu) {
  const bool depth_fmt = tu.base_format == TEX_DEPTH16 || tu.base_format == TEX_DEPTH24_D8;
  for (auto& s : surfaces) {
    if (s->location != tu.location || s->offset != tu.offset) continue;
    if (s->depth != depth_fmt) continue;
    if (s->w != tu.width || s->h != tu.height) continue;
    if (!s->depth && !s->swizzled && !tu.linear) continue;      // memory layouts differ
    if (!s->depth && s->swizzled && tu.linear) continue;
    if (!s->depth && !s->swizzled && s->pitch != tu.pitch && tu.pitch) continue;
    return s.get();
  }
  return nullptr;
}

void GlBackend::Impl::set_swizzle(GLenum target, GLuint tex, int cur[4], const int want[4]) {
  bool same = true;
  for (int i = 0; i < 4; ++i) same &= cur[i] == want[i];
  if (same) return;
  gl.glBindTexture(target, tex);
  const GLenum names[4] = {GL_TEXTURE_SWIZZLE_R, GL_TEXTURE_SWIZZLE_G, GL_TEXTURE_SWIZZLE_B, GL_TEXTURE_SWIZZLE_A};
  for (int i = 0; i < 4; ++i) {
    gl.glTexParameteri(target, names[i], want[i]);
    cur[i] = want[i];
  }
}

GlBackend::TexEntry* GlBackend::Impl::get_texture(const TextureUnit& tu, std::string& err) {
  ScopedStatUs stat_timer(g_rsx_stats.tex_us);
  TexDesc d;
  d.format = tu.base_format;
  d.linear = tu.linear;
  d.cube = tu.cube;
  d.dim = tu.dim;
  d.width = std::max(tu.width, 1u);
  d.height = tu.dim == 1 ? 1 : std::max(tu.height, 1u);
  d.depth = tu.dim == 3 ? std::max(tu.depth, 1u) : 1;
  d.pitch = tu.pitch;
  const u32 maxdim = std::max(d.width, std::max(d.height, d.depth));
  u32 fullmips = 1;
  while ((maxdim >> fullmips) > 0) ++fullmips;
  d.mips = std::max(1u, std::min(tu.mips, fullmips));
  const TexFormatInfo fi = tex_format_info(d.format);
  if (!fi.valid) {
    err = "texture format 0x" + std::to_string(tu.format) + " is not implemented";
    return nullptr;
  }
  if (d.linear && !d.pitch) d.pitch = ((d.width + fi.block_texels - 1) / fi.block_texels) * fi.block_bytes;
  if (!d.linear) {
    auto pow2 = [](u32 v) { return (v & (v - 1)) == 0; };
    if (!pow2(d.width) || !pow2(d.height) || !pow2(d.depth)) {
      err = "swizzled texture with non power of two size " + std::to_string(d.width) + "x" + std::to_string(d.height) + "x" + std::to_string(d.depth);
      return nullptr;
    }
  }
  const u32 total = texture_total_bytes(d);
  const bool srgb_req = (tu.gamma & 7) == 7;
  u64 key = 0;
  key = mix64(key, tu.location);
  key = mix64(key, tu.offset);
  key = mix64(key, d.format | (d.linear << 8) | (d.cube << 9) | (d.dim << 10) | (static_cast<u64>(d.mips) << 16));
  key = mix64(key, (static_cast<u64>(d.width) << 32) | d.height);
  key = mix64(key, (static_cast<u64>(d.depth) << 32) | d.pitch);
  key = mix64(key, srgb_req);
  auto it = textures.find(key);
  TexEntry* e = it != textures.end() ? it->second.get() : nullptr;
  if (e && e->validated_frame == frame_epoch && e->validated_write == write_epoch) {
    e->used = use_counter++;
    return e;
  }
  // Rows of a render target the GPU holds newer than memory (a 1280x256 texture at the base of a 1280x720 target...): copy them on the GPU instead of
  // writing the whole target back to guest memory, decoding the texture from it and uploading that again.
  if (Surface* src = d.linear && !d.cube && d.dim == 2 && d.mips == 1 && d.depth == 1 && d.format == TEX_A8R8G8B8 && !srgb_req ? surface_holding_rows(tu, d.width, d.height, d.pitch) : nullptr) {
    const u32 row0 = (tu.offset - src->offset) / src->pitch;
    if (!e || e->kind != Canon::Rgba8 || e->target != GL_TEXTURE_2D || e->srgb) {
      auto ne = std::make_unique<TexEntry>();
      gl.glGenTextures(1, &ne->tex);
      ne->target = GL_TEXTURE_2D;
      ne->kind = Canon::Rgba8;
      gl.glBindTexture(GL_TEXTURE_2D, ne->tex);
      gl.glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, d.width, d.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
      gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
      gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
      if (e) gl.glDeleteTextures(1, &e->tex);
      e = ne.get();
      textures[key] = std::move(ne);
    }
    if (e->src_uid != src->uid || e->src_gen != src->gen) {
      gl.glCopyImageSubData(src->tex, GL_TEXTURE_2D, 0, 0, static_cast<GLint>(row0), 0, e->tex, GL_TEXTURE_2D, 0, 0, 0, 0, d.width, d.height, 1);
      e->src_uid = src->uid;
      e->src_gen = src->gen;
      ++g_rsx_stats.tex_gpu_copies;
    }
    e->location = tu.location;
    e->offset = tu.offset;
    e->bytes = total;
    e->hash = 0;
    e->validated_frame = 0;  // the next lookup compares the generation again
    e->validated_write = 0;
    e->used = use_counter++;
    return e;
  }
  flush_overlapping(tu.location, tu.offset, total, "texture");
  // contents
  std::vector<u8> tmp;
  const u8* src = mem.ptr(tu.location, tu.offset, total);
  if (!src) {
    tmp.resize(total);
    if (!mem.copy_from(tu.location, tu.offset, tmp.data(), total)) {
      err = "texture at location " + std::to_string(tu.location) + " offset 0x" + std::to_string(tu.offset) + " size " + std::to_string(total) + " is not mapped";
      return nullptr;
    }
    src = tmp.data();
  }
  // checksum: every word of small textures, a spread of 8192 samples (and the last words) of big ones
  u64 h = 0xcbf29ce484222325ull;
  if (total <= 65536) {
    h = fnv(src, total, h);
  } else {
    const u32 words = total / 8;
    const u32 step = std::max(1u, words / 8192);
    for (u32 i = 0; i < words; i += step) {
      u64 v;
      std::memcpy(&v, src + static_cast<size_t>(i) * 8, 8);
      h = (h ^ v) * 0x100000001b3ull;
    }
    h = fnv(src + total - 64, 64, h);
  }
  if (e && e->hash == h) {
    e->validated_frame = frame_epoch;
    e->validated_write = write_epoch;
    e->used = use_counter++;
    return e;
  }
  // (re)upload
  static const bool log_upload = [] {
    const char* env = std::getenv("PS3RT_RSX_LOG");
    return env && std::strstr(env, "texupload");
  }();
  if (log_upload)  // PS3RT_RSX_LOG=texupload: one line per texture upload (a new texture or changed contents), with the flip it happened at
    std::fprintf(stderr, "[rsx texupload] flip %llu loc %u @0x%X %ux%u fmt 0x%X %s\n", static_cast<unsigned long long>(frame_epoch), tu.location, tu.offset, d.width, d.height, tu.format,
                 e ? "changed" : "new");
  const auto layout = texture_layout(d);
  if (layout.empty()) {
    err = "texture layout failed";
    return nullptr;
  }
  std::vector<DecodedImage> images(layout.size());
  for (size_t i = 0; i < layout.size(); ++i) {
    if (!decode_texture_level(d, layout[i], src + layout[i].offset, images[i], err)) return nullptr;
  }
  const Canon kind = images[0].kind;
  if (!e) {
    auto ne = std::make_unique<TexEntry>();
    gl.glGenTextures(1, &ne->tex);
    e = ne.get();
    textures[key] = std::move(ne);
    if (textures.size() > 4096) {  // evict the least recently used quarter
      std::vector<std::pair<u64, u64>> order;
      for (auto& kv : textures) order.push_back({kv.second->used, kv.first});
      std::sort(order.begin(), order.end());
      for (size_t i = 0; i < order.size() / 4; ++i) {
        if (order[i].second == key) continue;
        gl.glDeleteTextures(1, &textures[order[i].second]->tex);
        textures.erase(order[i].second);
      }
    }
  }
  e->kind = kind;
  e->src_uid = 0;
  e->location = tu.location;
  e->offset = tu.offset;
  e->bytes = total;
  e->hash = h;
  e->validated_frame = frame_epoch;
  e->validated_write = write_epoch;
  e->used = use_counter++;
  e->target = d.cube ? GL_TEXTURE_CUBE_MAP : d.dim == 1 ? GL_TEXTURE_1D : d.dim == 3 ? GL_TEXTURE_3D : GL_TEXTURE_2D;
  e->srgb = srgb_req && kind == Canon::Rgba8;
  for (int i = 0; i < 4; ++i) e->swz[i] = -1;
  gl.glBindTexture(e->target, e->tex);
  gl.glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  const GLenum internal = kind == Canon::Rgba8 ? (e->srgb ? GL_SRGB8_ALPHA8 : GL_RGBA8) : kind == Canon::Rgba32f ? GL_RGBA32F : GL_R32F;
  const GLenum ext_fmt = kind == Canon::R32f ? GL_RED : GL_RGBA;
  const GLenum ext_type = kind == Canon::Rgba8 ? GL_UNSIGNED_BYTE : GL_FLOAT;
  for (size_t i = 0; i < layout.size(); ++i) {
    const TexSubLayout& l = layout[i];
    const DecodedImage& im = images[i];
    if (e->target == GL_TEXTURE_CUBE_MAP) gl.glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + l.layer, l.level, internal, im.width, im.height, 0, ext_fmt, ext_type, im.data.data());
    else if (e->target == GL_TEXTURE_3D) gl.glTexImage3D(GL_TEXTURE_3D, l.level, internal, im.width, im.height, im.depth, 0, ext_fmt, ext_type, im.data.data());
    else if (e->target == GL_TEXTURE_1D) gl.glTexImage1D(GL_TEXTURE_1D, l.level, internal, im.width, 0, ext_fmt, ext_type, im.data.data());
    else gl.glTexImage2D(GL_TEXTURE_2D, l.level, internal, im.width, im.height, 0, ext_fmt, ext_type, im.data.data());
  }
  gl.glTexParameteri(e->target, GL_TEXTURE_BASE_LEVEL, 0);
  gl.glTexParameteri(e->target, GL_TEXTURE_MAX_LEVEL, static_cast<GLint>(d.mips) - 1);
  ++g_rsx_stats.tex_uploads;
  return e;
}

GLuint GlBackend::Impl::sampler_for(const TextureUnit& tu, bool has_mips, bool depth_tex) {
  u64 key = 0;
  key = mix64(key, tu.wrap_s | (tu.wrap_t << 4) | (tu.wrap_r << 8) | (tu.min_filter << 12) | (tu.mag_filter << 16) | (tu.aniso << 20) | (has_mips << 24) | (depth_tex << 25) | (tu.unnormalised << 26));
  u32 lod[3];
  std::memcpy(&lod[0], &tu.min_lod, 4);
  std::memcpy(&lod[1], &tu.max_lod, 4);
  std::memcpy(&lod[2], &tu.bias, 4);
  key = mix64(key, lod[0]);
  key = mix64(key, lod[1]);
  key = mix64(key, lod[2]);
  key = mix64(key, tu.border_color);
  auto it = samplers.find(key);
  if (it != samplers.end()) return it->second;
  GLuint s = 0;
  gl.glGenSamplers(1, &s);
  gl.glSamplerParameteri(s, GL_TEXTURE_WRAP_S, wrap_mode(tu.wrap_s));
  gl.glSamplerParameteri(s, GL_TEXTURE_WRAP_T, wrap_mode(tu.wrap_t));
  gl.glSamplerParameteri(s, GL_TEXTURE_WRAP_R, wrap_mode(tu.wrap_r));
  GLenum minf, magf;
  switch (tu.min_filter) {
    case 1: minf = GL_NEAREST; break;
    case 2: minf = GL_LINEAR; break;
    case 3: minf = has_mips ? GL_NEAREST_MIPMAP_NEAREST : GL_NEAREST; break;
    case 4: minf = has_mips ? GL_LINEAR_MIPMAP_NEAREST : GL_LINEAR; break;
    case 5: minf = has_mips ? GL_NEAREST_MIPMAP_LINEAR : GL_NEAREST; break;
    case 6: minf = has_mips ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR; break;
    case 7: minf = has_mips ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR; note_once("texture convolution min filter is rendered as trilinear"); break;
    default: minf = GL_LINEAR; note_once("texture min filter " + std::to_string(tu.min_filter) + " is not implemented, using linear"); break;
  }
  switch (tu.mag_filter) {
    case 1: magf = GL_NEAREST; break;
    case 2: magf = GL_LINEAR; break;
    case 4: magf = GL_LINEAR; note_once("texture convolution mag filter is rendered as bilinear"); break;
    default: magf = GL_LINEAR; note_once("texture mag filter " + std::to_string(tu.mag_filter) + " is not implemented, using linear"); break;
  }
  if (depth_tex) {  // depth values must not be blended between neighbours
    minf = (minf == GL_NEAREST || minf == GL_LINEAR) ? (minf == GL_LINEAR ? GL_LINEAR : GL_NEAREST) : minf;
  }
  gl.glSamplerParameteri(s, GL_TEXTURE_MIN_FILTER, minf);
  gl.glSamplerParameteri(s, GL_TEXTURE_MAG_FILTER, magf);
  gl.glSamplerParameterf(s, GL_TEXTURE_MIN_LOD, tu.min_lod);
  gl.glSamplerParameterf(s, GL_TEXTURE_MAX_LOD, tu.max_lod);
  gl.glSamplerParameterf(s, GL_TEXTURE_LOD_BIAS, tu.bias);
  if (max_aniso > 1.0f) {
    static const float aniso[8] = {1, 2, 4, 6, 8, 10, 12, 16};
    gl.glSamplerParameterf(s, GL_TEXTURE_MAX_ANISOTROPY, std::min(aniso[tu.aniso & 7], max_aniso));
  }
  const float bc[4] = {((tu.border_color >> 16) & 0xFF) / 255.0f, ((tu.border_color >> 8) & 0xFF) / 255.0f, (tu.border_color & 0xFF) / 255.0f, ((tu.border_color >> 24) & 0xFF) / 255.0f};
  gl.glSamplerParameterfv(s, GL_TEXTURE_BORDER_COLOR, bc);
  samplers[key] = s;
  return s;
}

bool GlBackend::Impl::bind_texture(u32 unit, const TextureUnit& tu, bool vertex, const char* what) {
  const u32 slot = vertex ? 16 + unit : unit;
  gl.glActiveTexture(GL_TEXTURE0 + slot);
  const u32 dim = tu.cube ? 4 : tu.dim;
  auto bind_dummy = [&]() {
    const GLenum target = dim == 1 ? GL_TEXTURE_1D : dim == 3 ? GL_TEXTURE_3D : dim == 4 ? GL_TEXTURE_CUBE_MAP : GL_TEXTURE_2D;
    gl.glBindTexture(target, dummy_tex[dim == 1 ? 0 : dim == 3 ? 2 : dim == 4 ? 3 : 1]);
    gl.glBindSampler(slot, 0);
    gl.glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    gl.glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  };
  if (!tu.enabled) {
    note_once(std::string(what) + " texture unit " + std::to_string(unit) + " is sampled while disabled; reading transparent black");
    bind_dummy();
    return true;
  }
  int out[4];
  decode_remap(tu.remap, out);
  if (Surface* s = surface_for_texture(tu)) {
    s->used = use_counter++;
    gl.glBindTexture(GL_TEXTURE_2D, s->tex);
    int want[4];
    for (int i = 0; i < 4; ++i) want[i] = swz_enum(out[i], s->depth);
    if (s->depth) {
      gl.glTexParameteri(GL_TEXTURE_2D, GL_DEPTH_STENCIL_TEXTURE_MODE, GL_DEPTH_COMPONENT);
      gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_NONE);
    }
    set_swizzle(GL_TEXTURE_2D, s->tex, s->swz, want);
    gl.glBindSampler(slot, sampler_for(tu, false, s->depth));
    return true;
  }
  std::string err;
  TexEntry* e = get_texture(tu, err);
  if (!e) {
    fatal("RSX: %s texture unit %u: %s", what, unit, err.c_str());
  }
  gl.glBindTexture(e->target, e->tex);
  int want[4];
  for (int i = 0; i < 4; ++i) want[i] = swz_enum(out[i], e->kind == Canon::R32f);
  set_swizzle(e->target, e->tex, e->swz, want);
  TexDesc d;
  d.width = std::max(tu.width, 1u);
  d.height = std::max(tu.height, 1u);
  const bool has_mips = tu.mips > 1 && (d.width > 1 || d.height > 1);
  gl.glBindSampler(slot, sampler_for(tu, has_mips, e->kind == Canon::R32f));
  return true;
}

// ---------------------------------------------------------------- state

void GlBackend::Impl::apply_state(const RegFile& rf, const SurfaceConfig& sc, const Targets& t, bool draw) {
  (void)sc;
  gl.glViewport(0, 0, t.w, t.h);
  // scissor: x,w low/high 16 bits; y from the top of the surface
  const u32 sh = rf.get(NV4097_SET_SCISSOR_HORIZONTAL), sv = rf.get(NV4097_SET_SCISSOR_VERTICAL);
  gl.glEnable(GL_SCISSOR_TEST);
  {
    u32 x = (sh & 0xFFFF) * t.sx, w = (sh >> 16) * t.sx, y = sv & 0xFFFF, h = sv >> 16;
    if (x > t.w) x = t.w;
    if (y > t.h) y = t.h;
    w = std::min(w, t.w - x);
    h = std::min(h, t.h - y);
    gl.glScissor(x, y, w, h);
  }
  gl.glDepthRange(0.0, 1.0);
  if (!draw) return;
  // depth
  if (rf.get(NV4097_SET_DEPTH_TEST_ENABLE) & 1) gl.glEnable(GL_DEPTH_TEST); else gl.glDisable(GL_DEPTH_TEST);
  const u32 df = rf.get(NV4097_SET_DEPTH_FUNC);
  gl.glDepthFunc(compare_func_valid(df) ? df : GL_LESS);
  gl.glDepthMask((rf.get(NV4097_SET_DEPTH_MASK) & 1) ? GL_TRUE : GL_FALSE);
  const u32 zc = rf.get(NV4097_SET_ZMIN_MAX_CONTROL);
  if (!(zc & 0xF) || (zc & 0xF0)) gl.glEnable(GL_DEPTH_CLAMP); else gl.glDisable(GL_DEPTH_CLAMP);
  // colour mask / blend / logic op
  const u32 cm = rf.get(NV4097_SET_COLOR_MASK), cmm = rf.get(NV4097_SET_COLOR_MASK_MRT);
  const u32 be = rf.get(NV4097_SET_BLEND_ENABLE), bem = rf.get(NV4097_SET_BLEND_ENABLE_MRT);
  const u32 sf = rf.get(NV4097_SET_BLEND_FUNC_SFACTOR), dfc = rf.get(NV4097_SET_BLEND_FUNC_DFACTOR), beq = rf.get(NV4097_SET_BLEND_EQUATION);
  auto factor = [](u32 f) -> GLenum {
    if (!blend_factor_valid(f)) return GL_ONE;
    return f;
  };
  auto equation = [](u32 e) -> GLenum {
    switch (e) {
      case 0xF005: note_once("blend equation REVERSE_SUBTRACT_SIGNED is rendered as REVERSE_SUBTRACT"); return GL_FUNC_REVERSE_SUBTRACT;
      case 0xF006: case 0xF007: note_once("signed blend equations are rendered as FUNC_ADD"); return GL_FUNC_ADD;
      default: return blend_equation_valid(e) ? e : GL_FUNC_ADD;
    }
  };
  for (int i = 0; i < 4; ++i) {
    if (!t.color[i]) continue;
    const bool r = i == 0 ? (cm >> 16) & 0xFF : (cmm >> (4 * i + 1)) & 1;
    const bool g = i == 0 ? (cm >> 8) & 0xFF : (cmm >> (4 * i + 2)) & 1;
    const bool b = i == 0 ? cm & 0xFF : (cmm >> (4 * i + 3)) & 1;
    const bool a = i == 0 ? (cm >> 24) & 0xFF : (cmm >> (4 * i)) & 1;
    gl.glColorMaski(i, r, g, b, a);
    const bool bl = i == 0 ? (be & 1) : ((bem >> i) & 1);
    if (bl && !surface_color_is_float(t.color[i]->fmt) ? true : bl) gl.glEnablei(GL_BLEND, i); else gl.glDisablei(GL_BLEND, i);
    gl.glBlendFuncSeparatei(i, factor(sf & 0xFFFF), factor(dfc & 0xFFFF), factor(sf >> 16), factor(dfc >> 16));
    gl.glBlendEquationSeparatei(i, equation(beq & 0xFFFF), equation(beq >> 16));
  }
  {
    const u32 bc = rf.get(NV4097_SET_BLEND_COLOR);
    gl.glBlendColor(((bc >> 16) & 0xFF) / 255.0f, ((bc >> 8) & 0xFF) / 255.0f, (bc & 0xFF) / 255.0f, ((bc >> 24) & 0xFF) / 255.0f);
  }
  if (rf.get(NV4097_SET_LOGIC_OP_ENABLE) & 1) {
    gl.glEnable(GL_COLOR_LOGIC_OP);
    const u32 op = rf.get(NV4097_SET_LOGIC_OP);
    gl.glLogicOp(logic_op_valid(op) ? op : GL_COPY);
  } else {
    gl.glDisable(GL_COLOR_LOGIC_OP);
  }
  // culling
  static const bool no_cull = std::getenv("PS3RT_RSX_NOCULL") != nullptr;  // debugging aid: never cull
  if ((rf.get(NV4097_SET_CULL_FACE_ENABLE) & 1) && !no_cull) {
    gl.glEnable(GL_CULL_FACE);
    const u32 cf = rf.get(NV4097_SET_CULL_FACE);
    gl.glCullFace(cf == GL_FRONT || cf == GL_FRONT_AND_BACK ? cf : GL_BACK);
  } else {
    gl.glDisable(GL_CULL_FACE);
  }
  // The host window y axis is mirrored against the guest's (row 0 = top), which swaps the sense of a winding order.
  gl.glFrontFace(rf.get(NV4097_SET_FRONT_FACE) == GL_CW ? GL_CCW : GL_CW);
  // polygon offset
  const float pf = rf.getf(NV4097_SET_POLYGON_OFFSET_SCALE_FACTOR), pb = rf.getf(NV4097_SET_POLYGON_OFFSET_BIAS);
  gl.glPolygonOffset(pf, pb);
  rf.get(NV4097_SET_POLY_OFFSET_FILL_ENABLE) & 1 ? gl.glEnable(GL_POLYGON_OFFSET_FILL) : gl.glDisable(GL_POLYGON_OFFSET_FILL);
  rf.get(NV4097_SET_POLY_OFFSET_LINE_ENABLE) & 1 ? gl.glEnable(GL_POLYGON_OFFSET_LINE) : gl.glDisable(GL_POLYGON_OFFSET_LINE);
  rf.get(NV4097_SET_POLY_OFFSET_POINT_ENABLE) & 1 ? gl.glEnable(GL_POLYGON_OFFSET_POINT) : gl.glDisable(GL_POLYGON_OFFSET_POINT);
  const u32 pm = rf.get(NV4097_SET_FRONT_POLYGON_MODE);
  if (pm != rf.get(NV4097_SET_BACK_POLYGON_MODE)) note_once("different front and back polygon modes are drawn with the front mode");
  gl.glPolygonMode(GL_FRONT_AND_BACK, pm == GL_POINT || pm == GL_LINE ? pm : GL_FILL);
  // stencil
  if (rf.get(NV4097_SET_STENCIL_TEST_ENABLE) & 1) {
    gl.glEnable(GL_STENCIL_TEST);
    auto op = [](u32 v) -> GLenum { return stencil_op_valid(v) && v ? v : GL_KEEP; };
    auto func = [](u32 v) -> GLenum { return compare_func_valid(v) ? v : GL_ALWAYS; };
    gl.glStencilMaskSeparate(GL_FRONT, rf.get(NV4097_SET_STENCIL_MASK) & 0xFF);
    gl.glStencilFuncSeparate(GL_FRONT, func(rf.get(NV4097_SET_STENCIL_FUNC)), rf.get(NV4097_SET_STENCIL_FUNC_REF) & 0xFF, rf.get(NV4097_SET_STENCIL_FUNC_MASK) & 0xFF);
    gl.glStencilOpSeparate(GL_FRONT, op(rf.get(NV4097_SET_STENCIL_OP_FAIL)), op(rf.get(NV4097_SET_STENCIL_OP_ZFAIL)), op(rf.get(NV4097_SET_STENCIL_OP_ZPASS)));
    if (rf.get(NV4097_SET_TWO_SIDED_STENCIL_TEST_ENABLE) & 1) {
      gl.glStencilMaskSeparate(GL_BACK, rf.get(NV4097_SET_BACK_STENCIL_MASK) & 0xFF);
      gl.glStencilFuncSeparate(GL_BACK, func(rf.get(NV4097_SET_BACK_STENCIL_FUNC)), rf.get(NV4097_SET_BACK_STENCIL_FUNC_REF) & 0xFF, rf.get(NV4097_SET_BACK_STENCIL_FUNC_MASK) & 0xFF);
      gl.glStencilOpSeparate(GL_BACK, op(rf.get(NV4097_SET_BACK_STENCIL_OP_FAIL)), op(rf.get(NV4097_SET_BACK_STENCIL_OP_ZFAIL)), op(rf.get(NV4097_SET_BACK_STENCIL_OP_ZPASS)));
    } else {
      gl.glStencilMaskSeparate(GL_BACK, rf.get(NV4097_SET_STENCIL_MASK) & 0xFF);
      gl.glStencilFuncSeparate(GL_BACK, func(rf.get(NV4097_SET_STENCIL_FUNC)), rf.get(NV4097_SET_STENCIL_FUNC_REF) & 0xFF, rf.get(NV4097_SET_STENCIL_FUNC_MASK) & 0xFF);
      gl.glStencilOpSeparate(GL_BACK, op(rf.get(NV4097_SET_STENCIL_OP_FAIL)), op(rf.get(NV4097_SET_STENCIL_OP_ZFAIL)), op(rf.get(NV4097_SET_STENCIL_OP_ZPASS)));
    }
  } else {
    gl.glDisable(GL_STENCIL_TEST);
  }
  if (rf.get(NV4097_SET_DEPTH_BOUNDS_TEST_ENABLE) & 1) note_once("depth bounds test is not implemented (ignored)");
}

// ---------------------------------------------------------------- GlBackend

GlBackend::GlBackend(Api& gl, GuestMem& mem) : d_(new Impl(gl, mem)), gl_(gl), mem_(mem) {}
GlBackend::~GlBackend() = default;

bool GlBackend::init(std::string& err) { return d_->init(err); }

void GlBackend::clear(const RegFile& rf, u32 arg) {
  Impl& d = *d_;
  const SurfaceConfig sc = decode_surface_config(rf);
  Impl::Targets t;
  std::string err;
  if (!d.bind_targets(rf, sc, t, err)) fatal("RSX clear: %s", err.c_str());
  d.apply_state(rf, sc, t, false);
  Api& gl = d.gl;
  const u32 cc = rf.get(NV4097_SET_COLOR_CLEAR_VALUE), zc = rf.get(NV4097_SET_ZSTENCIL_CLEAR_VALUE);
  // clear rectangle (when set) narrows the scissor
  const u32 ch = rf.get(NV4097_SET_CLEAR_RECT_HORIZONTAL), cv = rf.get(NV4097_SET_CLEAR_RECT_VERTICAL);
  if (ch || cv) {
    const u32 x = (ch & 0xFFFF) * t.sx, w = (ch >> 16) * t.sx, y = cv & 0xFFFF, h = cv >> 16;
    if (w && h) gl.glScissor(x, y, std::min(w, t.w - std::min(x, t.w)), std::min(h, t.h - std::min(y, t.h)));
  }
  for (int i = 0; i < 4; ++i) {
    if (!t.color[i]) continue;
    gl.glColorMaski(i, (arg & 0x10) != 0, (arg & 0x20) != 0, (arg & 0x40) != 0, (arg & 0x80) != 0);
    t.color[i]->dirty = true;
    ++t.color[i]->gen;
  }
  if (arg & 0xF0) {
    // channels not selected keep their value: clear through a colour mask
    float col[4] = {((cc >> 16) & 0xFF) / 255.0f, ((cc >> 8) & 0xFF) / 255.0f, (cc & 0xFF) / 255.0f, ((cc >> 24) & 0xFF) / 255.0f};
    static const bool magenta = std::getenv("PS3RT_RSX_CLEARCOLOR") != nullptr;  // debugging aid: colour clears paint magenta, so pixels no triangle covers show
    if (magenta) col[0] = 1.0f, col[1] = 0.0f, col[2] = 1.0f, col[3] = 1.0f;
    for (int i = 0; i < 4; ++i)
      if (t.color[i]) gl.glClearBufferfv(GL_COLOR, i, col);
  }
  if (t.depth && (arg & 3)) {
    t.depth->dirty = true;
    ++t.depth->gen;
    const bool z24 = t.depth->fmt == SURF_Z24S8;
    const float z = z24 ? static_cast<float>(zc >> 8) / 16777215.0f : static_cast<float>(zc & 0xFFFF) / 65535.0f;
    gl.glDepthMask(GL_TRUE);
    gl.glStencilMaskSeparate(GL_FRONT_AND_BACK, 0xFF);
    if (z24 && (arg & 3) == 3) gl.glClearBufferfi(GL_DEPTH_STENCIL, 0, z, zc & 0xFF);
    else if (arg & 1) {
      gl.glClearBufferfv(GL_DEPTH, 0, &z);
    } else if ((arg & 2) && z24) {
      const GLint s = zc & 0xFF;
      gl.glClearStencil(s);
      gl.glClear(GL_STENCIL_BUFFER_BIT);
    }
  }
  gl.glScissor(0, 0, t.w, t.h);
}

bool GlBackend::draw(const RegFile& rf, const DrawBatch& b, u32 vp_generation, std::string& err) {
  Impl& d = *d_;
  // A cached texture is trusted for the rest of the frame it was last compared with guest memory in; the comparison repeats every flip
  // (the guest streams textures and video planes into memory the cache has already seen).
  d.frame_epoch = frame_epoch_;
  Api& gl = d.gl;
  SecTimer sec;
  sec.mark(0);
  const SurfaceConfig sc = decode_surface_config(rf);
  Impl::Targets t;
  if (!d.bind_targets(rf, sc, t, err)) return false;
  for (int i = 0; i < 4; ++i)
    if (t.color[i]) {
      t.color[i]->dirty = true;
      ++t.color[i]->gen;
    }
  if (t.depth && ((rf.get(NV4097_SET_DEPTH_MASK) & 1) || (rf.get(NV4097_SET_STENCIL_TEST_ENABLE) & 1))) {
    t.depth->dirty = true;
    ++t.depth->gen;
  }

  // ---- texture units ----
  TextureUnit tex[16];
  FpTranslateState fst;
  for (u32 i = 0; i < 16; ++i) tex[i] = decode_texture_unit(rf, i, false);

  sec.mark(1);
  // ---- fragment program ----
  const u32 sp = rf.get(NV4097_SET_SHADER_PROGRAM);
  const u32 fp_loc = (sp & 3) == 2 ? 1 : 0, fp_off = sp & ~3u;
  std::vector<u8> ucode(4096);
  size_t avail = 0;
  for (size_t want : {size_t(4096), size_t(2048), size_t(1024), size_t(512), size_t(256), size_t(128), size_t(64), size_t(32), size_t(16)}) {
    if (d.mem.copy_from(fp_loc, fp_off, ucode.data(), static_cast<u32>(want))) { avail = want; break; }
  }
  if (!avail) {
    err = "fragment program at location " + std::to_string(fp_loc) + " offset 0x" + std::to_string(fp_off) + " is not readable";
    return false;
  }
  FpProgram fp;
  if (!parse_fragment_program(ucode.data(), avail, fp, err)) return false;
  const u32 used = fragment_program_texture_mask(fp);
  fst.ctrl = rf.get(NV4097_SET_SHADER_CONTROL);
  fst.mrt_count = 1;
  for (u32 i = 0; i < 4; ++i)
    if (sc.color_mask & (1u << i)) fst.mrt_count = i + 1;
  fst.flat_shading = rf.get(NV4097_SET_SHADE_MODE) == 0x1D00;
  if ((rf.get(NV4097_SET_POINT_SPRITE_CONTROL) & 1) && b.prim == 1) fst.texcoord_ctrl = (rf.get(NV4097_SET_POINT_SPRITE_CONTROL) >> 8) & 0x3FF;
  const u32 out_mask = rf.get(NV4097_SET_VERTEX_ATTRIB_OUTPUT_MASK);
  const bool two = (rf.get(NV4097_SET_TWO_SIDE_LIGHT_EN) & 1) != 0;
  fst.two_sided_diffuse = two && (out_mask & 4);
  fst.two_sided_specular = two && (out_mask & 8);
  for (u32 i = 0; i < 16; ++i) {
    if (!(used & (1u << i))) continue;
    fst.tex_dim[i] = !tex[i].enabled ? 2 : tex[i].cube ? 4 : static_cast<u8>(tex[i].dim);
    if (tex[i].unnormalised) fst.tex_unnormalised |= 1u << i;
  }
  u64 fkey = 0;
  {
    // code words without the literals (those are loaded as constants)
    std::vector<u8> code(ucode.begin(), ucode.begin() + fp.length_bytes);
    for (u32 off : fp.literal_offsets) std::memset(code.data() + off, 0, 16);
    fkey = fnv(code.data(), code.size());
  }
  for (u32 i = 0; i < 16; ++i) fkey = mix64(fkey, fst.tex_dim[i]);
  fkey = mix64(fkey, fst.ctrl);
  fkey = mix64(fkey, fst.tex_unnormalised);
  fkey = mix64(fkey, fst.texcoord_ctrl);
  fkey = mix64(fkey, fst.mrt_count | (fst.flat_shading << 4) | (fst.two_sided_diffuse << 5) | (fst.two_sided_specular << 6));
  auto fit = d.fs_cache.find(fkey);
  if (fit == d.fs_cache.end()) {
    FsEntry fe;
    if (!translate_fragment_program(fp, fst, fe.info, err)) {
      err = "fragment program translation: " + err;
      return false;
    }
    if (debug_log_shader()) std::fprintf(stderr, "[rsx fragment shader %016llx]\n%s\n", static_cast<unsigned long long>(fkey), fe.info.glsl.c_str());
    fe.shader = d.compile(GL_FRAGMENT_SHADER, fe.info.glsl, err);
    if (!fe.shader) return false;
    fit = d.fs_cache.emplace(fkey, std::move(fe)).first;
  }
  FsEntry& fs = fit->second;

  sec.mark(2);
  // ---- vertex program ----
  const u32 vstart = rf.get(NV4097_SET_TRANSFORM_PROGRAM_START);
  TextureUnit vtex[4];
  VpTranslateState vst;
  vst.start = vstart;
  vst.output_mask = out_mask;
  vst.flat_shading = fst.flat_shading;
  for (u32 i = 0; i < 4; ++i) {
    vtex[i] = decode_texture_unit(rf, i, true);
    if (vtex[i].enabled) vst.tex_dim[i] = vtex[i].cube ? 4 : static_cast<u8>(vtex[i].dim);
  }
  if (d.vp_gen_hash_gen != vp_generation) {
    d.vp_hash = fnv(rf.vp, sizeof(rf.vp));
    d.vp_gen_hash_gen = vp_generation;
  }
  u64 vkey = mix64(d.vp_hash, vstart);
  vkey = mix64(vkey, out_mask);
  vkey = mix64(vkey, vst.flat_shading);
  for (u32 i = 0; i < 4; ++i) vkey = mix64(vkey, vst.tex_dim[i]);
  auto vit = d.vs_cache.find(vkey);
  if (vit == d.vs_cache.end()) {
    VsEntry ve;
    if (!translate_vertex_program(rf.vp, kVertexProgramMax, vst, ve.info, err)) {
      err = "vertex program translation: " + err;
      return false;
    }
    if (debug_log_shader()) std::fprintf(stderr, "[rsx vertex shader %016llx]\n%s\n", static_cast<unsigned long long>(vkey), ve.info.glsl.c_str());
    ve.shader = d.compile(GL_VERTEX_SHADER, ve.info.glsl, err);
    if (!ve.shader) return false;
    vit = d.vs_cache.emplace(vkey, std::move(ve)).first;
  }
  VsEntry& vs = vit->second;
  const GLuint prog = d.program(vs.shader, fs.shader, err);
  if (!prog) return false;
  if (d.current_program != prog) {
    gl.glUseProgram(prog);
    d.current_program = prog;
  }

  sec.mark(3);
  // ---- uniforms ----
  VsStateBlock vsb{};
  {
    const float sx = rf.getf(NV4097_SET_VIEWPORT_SCALE), sy = rf.getf(NV4097_SET_VIEWPORT_SCALE + 4), sz = rf.getf(NV4097_SET_VIEWPORT_SCALE + 8);
    const float ox = rf.getf(NV4097_SET_VIEWPORT_OFFSET), oy = rf.getf(NV4097_SET_VIEWPORT_OFFSET + 4), oz = rf.getf(NV4097_SET_VIEWPORT_OFFSET + 8);
    const float hw = t.lw * 0.5f, hh = t.lh * 0.5f;  // window coordinates are logical pixels; the host viewport maps them to the larger surface
    vsb.scale[0] = sx / hw;
    vsb.scale[1] = sy / hh;
    vsb.scale[2] = 2.0f * sz;
    vsb.bias[0] = ox / hw - 1.0f;
    vsb.bias[1] = oy / hh - 1.0f;
    vsb.bias[2] = 2.0f * oz - 1.0f;
    vsb.misc[0] = rf.getf(NV4097_SET_POINT_SIZE);
    if (vsb.misc[0] <= 0) vsb.misc[0] = 1.0f;
    vsb.clip_bits[0] = rf.get(NV4097_SET_USER_CLIP_PLANE_CONTROL);
    vsb.clip_bits[1] = rf.get(NV4097_SET_TRANSFORM_BRANCH_BITS);
    if (rf.get(NV4097_SET_WINDOW_OFFSET)) note_once("window offset 0x" + std::to_string(rf.get(NV4097_SET_WINDOW_OFFSET)) + " is not applied");
  }
  gl.glBindBuffer(GL_UNIFORM_BUFFER, d.ubo[kBindVsState]);
  gl.glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(vsb), &vsb);
  if (!d.vc_valid || std::memcmp(d.vc_last, rf.vc, sizeof(d.vc_last)) != 0) {
    gl.glBindBuffer(GL_UNIFORM_BUFFER, d.ubo[kBindVsConst]);
    gl.glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(rf.vc), rf.vc);
    std::memcpy(d.vc_last, rf.vc, sizeof(d.vc_last));
    d.vc_valid = true;
  }
  FsStateBlock fsb{};
  {
    fsb.fog_params[0] = rf.getf(NV4097_SET_FOG_PARAMS);
    fsb.fog_params[1] = rf.getf(NV4097_SET_FOG_PARAMS + 4);
    switch (rf.get(NV4097_SET_FOG_MODE)) {
      case 0x2601: fsb.fog_mode = 0; break;
      case 0x0800: fsb.fog_mode = 1; break;
      case 0x0801: fsb.fog_mode = 2; break;
      case 0x0802: fsb.fog_mode = 3; break;
      case 0x0803: fsb.fog_mode = 4; break;
      case 0x0804: fsb.fog_mode = 5; break;
      default: fsb.fog_mode = 0; break;
    }
    const u32 af = rf.get(NV4097_SET_ALPHA_FUNC);
    fsb.alpha_func = compare_func_valid(af) ? af - 0x200 : 7;
    static const bool no_atest = std::getenv("PS3RT_RSX_NOATEST") != nullptr;  // debugging aid: never alpha test
    fsb.alpha_test = (rf.get(NV4097_SET_ALPHA_TEST_ENABLE) & 1) && !no_atest;
    const bool fl = t.color[0] && surface_color_is_float(t.color[0]->fmt);
    fsb.alpha_ref[0] = fl ? rf.getf(NV4097_SET_ALPHA_REF) : (rf.get(NV4097_SET_ALPHA_REF) & 0xFF) / 255.0f;
    const u32 sw = rf.get(NV4097_SET_SHADER_WINDOW);
    const bool bottom = ((sw >> 12) & 0xF) == 1, integer_center = ((sw >> 16) & 0xF) == 1;
    const float c = integer_center ? 0.5f : 0.0f;
    fsb.flags = bottom ? 1 : 0;
    fsb.wpos[0] = bottom ? -1.0f : 1.0f;
    fsb.wpos[1] = bottom ? t.h + c : -c;
    fsb.wpos[2] = -c;
  }
  gl.glBindBuffer(GL_UNIFORM_BUFFER, d.ubo[kBindFsState]);
  gl.glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(fsb), &fsb);
  if (!fp.literal_offsets.empty()) {
    std::vector<float> lits(fp.literal_offsets.size() * 4);
    for (size_t i = 0; i < fp.literal_offsets.size(); ++i) {
      const FpInst* in = nullptr;
      for (const auto& x : fp.inst)
        if (x.has_literal && (x.pc + 1) * 16 == fp.literal_offsets[i]) { in = &x; break; }
      for (int k = 0; k < 4; ++k) std::memcpy(&lits[i * 4 + k], &in->lit[k], 4);
    }
    gl.glBindBuffer(GL_UNIFORM_BUFFER, d.ubo[kBindFsConst]);
    gl.glBufferSubData(GL_UNIFORM_BUFFER, 0, std::min<size_t>(lits.size() * 4, 512 * 16), lits.data());
  }

  sec.mark(4);
  // ---- state and textures ----
  d.apply_state(rf, sc, t, true);
  for (u32 i = 0; i < 16; ++i)
    if (fs.info.tex_used & (1u << i)) d.bind_texture(i, tex[i], false, "fragment");
  for (u32 i = 0; i < 4; ++i)
    if (vs.info.vtex_used & (1u << i)) d.bind_texture(i, vtex[i], true, "vertex");
  for (int i = 0; i < 6; ++i) {
    if (vs.info.clip_planes & (1u << i)) gl.glEnable(GL_CLIP_DISTANCE0 + i); else gl.glDisable(GL_CLIP_DISTANCE0 + i);
  }

  sec.mark(5);
  // ---- geometry ----
  HostPrimitive hp;
  if (!expand_primitive(b.prim, b.indexed ? &b.indices : nullptr, b.vertex_count, b.restart, hp)) {
    err = "invalid primitive type " + std::to_string(b.prim);
    return false;
  }
  if (b.vertex_count == 0) return true;
  std::vector<float> stream;
  GLintptr attr_off[16];
  for (int i = 0; i < 16; ++i) {
    attr_off[i] = -1;
    if (!b.attr[i].array || !(vs.info.inputs_read & (1u << i))) continue;
    attr_off[i] = static_cast<GLintptr>(stream.size() * 4);
    stream.insert(stream.end(), b.attr[i].data.begin(), b.attr[i].data.end());
  }
  gl.glBindBuffer(GL_ARRAY_BUFFER, d.vbo);
  gl.glBufferData(GL_ARRAY_BUFFER, std::max<size_t>(stream.size() * 4, 16), stream.empty() ? nullptr : stream.data(), GL_STREAM_DRAW);
  for (u32 i = 0; i < 16; ++i) {
    if (!(vs.info.inputs_read & (1u << i))) {
      gl.glDisableVertexAttribArray(i);
      continue;
    }
    if (attr_off[i] >= 0) {
      gl.glEnableVertexAttribArray(i);
      gl.glVertexAttribPointer(i, 4, GL_FLOAT, GL_FALSE, 16, reinterpret_cast<const void*>(attr_off[i]));
    } else {
      gl.glDisableVertexAttribArray(i);
      gl.glVertexAttrib4fv(i, b.attr[i].value);
    }
  }
  if (hp.use_indices) {
    gl.glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, d.ibo);
    gl.glBufferData(GL_ELEMENT_ARRAY_BUFFER, hp.indices.size() * 4, hp.indices.data(), GL_STREAM_DRAW);
    if (b.restart && b.prim != 8 && b.prim != 9) {
      gl.glEnable(GL_PRIMITIVE_RESTART);
      gl.glPrimitiveRestartIndex(DrawBatch::kRestart);
    } else {
      gl.glDisable(GL_PRIMITIVE_RESTART);
    }
    gl.glDrawElements(hp.gl_mode, static_cast<GLsizei>(hp.indices.size()), GL_UNSIGNED_INT, nullptr);
  } else {
    gl.glDisable(GL_PRIMITIVE_RESTART);
    gl.glDrawArrays(hp.gl_mode, 0, static_cast<GLsizei>(b.vertex_count));
  }
  sec.mark(-1);
  if (debug_log_draw(frame_epoch_) || (draw_dump_armed_ && debug_log_draw_frames())) {  // drawframe also logs the frame armed by PS3RT_RSX_DUMP_AFTER
    char line[1400];
    int n = std::snprintf(line, sizeof line, "[rsx draw #%llu] prim=%u n=%u%s rt=", static_cast<unsigned long long>(d.draws), b.prim, b.vertex_count, b.indexed ? " idx" : "");
    for (int i = 0; i < 4; ++i)
      if (t.color[i]) n += std::snprintf(line + n, sizeof line - n, "[%d:%u:0x%X pitch %u fmt %u %ux%u] ", i, t.color[i]->location, t.color[i]->offset, t.color[i]->pitch, t.color[i]->fmt, t.color[i]->w, t.color[i]->h);
    if (t.depth) n += std::snprintf(line + n, sizeof line - n, "z[0x%X fmt %u] ", t.depth->offset, t.depth->fmt);
    n += std::snprintf(line + n, sizeof line - n, "vp.scale=%g,%g,%g off=%g,%g,%g scissor=0x%X,0x%X ", rf.getf(NV4097_SET_VIEWPORT_SCALE), rf.getf(NV4097_SET_VIEWPORT_SCALE + 4),
                       rf.getf(NV4097_SET_VIEWPORT_SCALE + 8), rf.getf(NV4097_SET_VIEWPORT_OFFSET), rf.getf(NV4097_SET_VIEWPORT_OFFSET + 4),
                       rf.getf(NV4097_SET_VIEWPORT_OFFSET + 8), rf.get(NV4097_SET_SCISSOR_HORIZONTAL), rf.get(NV4097_SET_SCISSOR_VERTICAL));
    n += std::snprintf(line + n, sizeof line - n, "vs=%016llx fs=%016llx blend=%u(sf 0x%X df 0x%X eq 0x%X) cmask=0x%X ztest=%u(0x%X mask %u) atest=%u cull=%u zmm=0x%X front=0x%X cullf=0x%X ",
                       static_cast<unsigned long long>(vkey), static_cast<unsigned long long>(fkey), rf.get(NV4097_SET_BLEND_ENABLE) & 1, rf.get(NV4097_SET_BLEND_FUNC_SFACTOR),
                       rf.get(NV4097_SET_BLEND_FUNC_DFACTOR), rf.get(NV4097_SET_BLEND_EQUATION), rf.get(NV4097_SET_COLOR_MASK), rf.get(NV4097_SET_DEPTH_TEST_ENABLE) & 1,
                       rf.get(NV4097_SET_DEPTH_FUNC), rf.get(NV4097_SET_DEPTH_MASK) & 1, rf.get(NV4097_SET_ALPHA_TEST_ENABLE) & 1, rf.get(NV4097_SET_CULL_FACE_ENABLE) & 1, rf.get(NV4097_SET_ZMIN_MAX_CONTROL), rf.get(NV4097_SET_FRONT_FACE), rf.get(NV4097_SET_CULL_FACE));
    for (u32 i = 0; i < 16; ++i)
      if ((fs.info.tex_used & (1u << i)) && n < static_cast<int>(sizeof line) - 120)
        n += std::snprintf(line + n, sizeof line - n, "tex%u[%s fmt 0x%X %ux%ux%u dim %u mips %u loc %u @0x%X pitch %u remap 0x%X] ", i, tex[i].enabled ? "on" : "OFF", tex[i].format, tex[i].width,
                           tex[i].height, tex[i].depth, tex[i].dim, tex[i].mips, tex[i].location, tex[i].offset, tex[i].pitch, tex[i].remap);
    std::fprintf(stderr, "%s\n", line);
    static const bool verts = [] {
      const char* e = std::getenv("PS3RT_RSX_LOG");
      return e && std::strstr(e, "verts");
    }();
    if (verts) {  // PS3RT_RSX_LOG=drawframe,verts: the index list (-1 = restart) and attribute 0 of every vertex, as the vertex program receives them
      std::string v = "[rsx draw indices]";
      for (u32 i : b.indices) v += i == DrawBatch::kRestart ? " R" : " " + std::to_string(i);
      std::fprintf(stderr, "%s\n", v.c_str());
      for (u32 i = 0; i < b.vertex_count && b.attr[0].array && (i + 1) * 4 <= b.attr[0].data.size(); ++i)
        std::fprintf(stderr, "[rsx draw v%u] %g %g %g %g\n", i, b.attr[0].data[i * 4], b.attr[0].data[i * 4 + 1], b.attr[0].data[i * 4 + 2], b.attr[0].data[i * 4 + 3]);
    }
  }
  ++d.draws;
  {  // PS3RT_RSX_DUMP_FRAME=<n> with PS3RT_RSX_DUMP=<dir>: every colour surface after each draw of flip number n
    static const long frame_n = std::getenv("PS3RT_RSX_DUMP_FRAME") ? std::atol(std::getenv("PS3RT_RSX_DUMP_FRAME")) : -1;
    static const char* dir = std::getenv("PS3RT_RSX_DUMP");
    // PS3RT_RSX_DUMP_TEXONLY=1: no colour surfaces, only the textures. PS3RT_RSX_DUMP_DRAWS=<lo>-<hi>: only the draws of the frame whose position in it (0 = first) lies in the range
    static const std::pair<u64, u64> range = [] {
      const char* e = std::getenv("PS3RT_RSX_DUMP_DRAWS");
      unsigned long long lo = 0, hi = ~0ull;
      if (e) std::sscanf(e, "%llu-%llu", &lo, &hi);
      return std::make_pair(static_cast<u64>(lo), static_cast<u64>(hi));
    }();
    static u64 epoch_seen = 0, first_draw = 0;
    if (epoch_seen != frame_epoch_) {
      epoch_seen = frame_epoch_;
      first_draw = d.draws;
    }
    const u64 in_frame = d.draws - first_draw;
    if (dir && in_frame >= range.first && in_frame <= range.second && ((frame_n >= 0 && static_cast<long>(frame_epoch_) - 1 == frame_n) || draw_dump_armed_)) {
      char tag[64];
      std::snprintf(tag, sizeof tag, "draw%06llu", static_cast<unsigned long long>(d.draws));
      static const bool tex_only = std::getenv("PS3RT_RSX_DUMP_TEXONLY") != nullptr;  // only the textures: a frame has hundreds of draws
      if (!tex_only) dump_surfaces(dir, tag);
      // the 2D textures the draw samples, once each (PNG, level 0, as the host sees them after decoding)
      for (u32 u = 0; u < 16; ++u) {
        if (!(fs.info.tex_used & (1u << u)) || !tex[u].enabled || (tex[u].dim != 2 && tex[u].dim != 3) || tex[u].cube || d.surface_for_texture(tex[u])) continue;
        char name[256];
        std::snprintf(name, sizeof name, "%s/tex_%u_%X_%ux%u.png", dir, tex[u].location, tex[u].offset, tex[u].width, tex[u].height);
        if (FILE* have = std::fopen(name, "rb")) { std::fclose(have); continue; }
        std::string terr;
        TexEntry* e = d.get_texture(tex[u], terr);
        if (e && e->target == GL_TEXTURE_3D) {  // a volume: its slices one below the other, level 0
          FramePixels f;
          f.width = tex[u].width;
          f.height = tex[u].height * tex[u].depth;
          f.rgba.resize(static_cast<size_t>(f.width) * f.height * 4);
          d.gl.glBindTexture(GL_TEXTURE_3D, e->tex);
          d.gl.glPixelStorei(GL_PACK_ALIGNMENT, 1);
          d.gl.glGetTexImage(GL_TEXTURE_3D, 0, GL_RGBA, GL_UNSIGNED_BYTE, f.rgba.data());
          write_png(name, f.width, f.height, f.rgba.data(), terr);
          continue;
        }
        if (!e || e->target != GL_TEXTURE_2D) {
          std::fprintf(stderr, "[rsx dump] texture %u @0x%X not dumped: %s\n", u, tex[u].offset, e ? "not a 2D texture" : terr.c_str());
          continue;
        }
        FramePixels f;
        f.width = tex[u].width;
        f.height = tex[u].height;
        f.rgba.resize(static_cast<size_t>(f.width) * f.height * 4);
        d.gl.glBindTexture(GL_TEXTURE_2D, e->tex);
        d.gl.glPixelStorei(GL_PACK_ALIGNMENT, 1);
        d.gl.glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, f.rgba.data());
        write_png(name, f.width, f.height, f.rgba.data(), terr);
      }
    }
  }
  return true;
}

void GlBackend::dump_surfaces(const std::string& dir, const std::string& tag) {
  Impl& d = *d_;
  // PS3RT_RSX_DUMP_ONLY=<hex offset>: dump only the colour surface at that offset (a frame has hundreds of draws and seven surfaces)
  static const long only = std::getenv("PS3RT_RSX_DUMP_ONLY") ? std::strtol(std::getenv("PS3RT_RSX_DUMP_ONLY"), nullptr, 16) : -1;
  for (auto& s : d.surfaces) {
    if (s->depth || surface_color_is_float(s->fmt)) continue;
    if (only >= 0 && s->offset != static_cast<u32>(only)) continue;
    FramePixels f;
    f.width = s->w;
    f.height = s->h;
    f.rgba.resize(static_cast<size_t>(s->w) * s->h * 4);
    d.gl.glBindTexture(GL_TEXTURE_2D, s->tex);
    d.gl.glPixelStorei(GL_PACK_ALIGNMENT, 1);
    d.gl.glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, f.rgba.data());
    std::string err;
    char name[256];
    std::snprintf(name, sizeof name, "%s/%s_rt_%u_%X.png", dir.c_str(), tag.c_str(), s->location, s->offset);
    write_png(name, f.width, f.height, f.rgba.data(), err);
  }
}

void GlBackend::present(u32 location, u32 offset, u32 pitch, u32 width, u32 height, int win_w, int win_h) {
  Impl& d = *d_;
  Api& gl = d.gl;
  if (!width || !height) return;
  GLuint src = 0;
  for (auto& s : d.surfaces)
    if (!s->depth && s->location == location && s->offset == offset && s->w >= width && s->h >= height && !surface_color_is_float(s->fmt)) {
      src = s->tex;
      break;
    }
  if (!src) {
    if (!d.display_tex || d.display_w != width || d.display_h != height) {
      if (d.display_tex) gl.glDeleteTextures(1, &d.display_tex);
      gl.glGenTextures(1, &d.display_tex);
      gl.glBindTexture(GL_TEXTURE_2D, d.display_tex);
      gl.glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
      d.display_w = width;
      d.display_h = height;
    }
    d.flush_overlapping(location, offset, pitch * height, "present");
    std::vector<u8> raw(static_cast<size_t>(pitch) * height), px(static_cast<size_t>(width) * height * 4);
    if (pitch >= width * 4 && d.mem.copy_from(location, offset, raw.data(), static_cast<u32>(raw.size()))) {
      for (u32 y = 0; y < height; ++y) surface_unpack_run(SURF_A8R8G8B8, &raw[static_cast<size_t>(y) * pitch], &px[static_cast<size_t>(y) * width * 4], width);
    }
    gl.glBindTexture(GL_TEXTURE_2D, d.display_tex);
    gl.glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    gl.glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    src = d.display_tex;
  }
  if (!d.frame_tex || d.frame_w != width || d.frame_h != height) {
    if (d.frame_tex) gl.glDeleteTextures(1, &d.frame_tex);
    gl.glGenTextures(1, &d.frame_tex);
    gl.glBindTexture(GL_TEXTURE_2D, d.frame_tex);
    gl.glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    d.frame_w = width;
    d.frame_h = height;
  }
  gl.glDisable(GL_SCISSOR_TEST);
  gl.glDisable(GL_FRAMEBUFFER_SRGB);
  gl.glBindFramebuffer(GL_READ_FRAMEBUFFER, d.read_fbo);
  gl.glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, src, 0);
  gl.glReadBuffer(GL_COLOR_ATTACHMENT0);
  gl.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, d.fbo);
  d.fbo_sig_valid = false;  // the shared fbo is re-attached below
  gl.glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, d.frame_tex, 0);
  for (int i = 1; i < 4; ++i) gl.glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + i, GL_TEXTURE_2D, 0, 0);
  gl.glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
  gl.glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
  const GLenum db = GL_COLOR_ATTACHMENT0;
  gl.glDrawBuffers(1, &db);
  gl.glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  gl.glDisable(GL_BLEND);
  gl.glBlitFramebuffer(0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
  if (win_w > 0 && win_h > 0) {
    // letterboxed copy to the window; guest row 0 is the top, GL window row 0 the bottom: flip while blitting
    const float sx = static_cast<float>(win_w) / width, sy = static_cast<float>(win_h) / height, s = std::min(sx, sy);
    const int dw = static_cast<int>(width * s), dh = static_cast<int>(height * s), dx = (win_w - dw) / 2, dy = (win_h - dh) / 2;
    gl.glBindFramebuffer(GL_READ_FRAMEBUFFER, d.fbo);
    gl.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    gl.glClearColor(0, 0, 0, 1);
    gl.glClear(GL_COLOR_BUFFER_BIT);
    gl.glBlitFramebuffer(0, 0, width, height, dx, dy + dh, dx + dw, dy, GL_COLOR_BUFFER_BIT, s == 1.0f ? GL_NEAREST : GL_LINEAR);
  }
}

void GlBackend::flush_range(u32 location, u32 offset, u32 size) { d_->flush_overlapping(location, offset, size, "transfer"); }

void GlBackend::invalidate_range(u32 location, u32 offset, u32 size) {
  Impl& d = *d_;
  ++d.write_epoch;
  for (size_t i = 0; i < d.surfaces.size();) {
    Surface& s = *d.surfaces[i];
    const u32 b = s.bytes();
    if (s.location == location && offset < s.offset + b && s.offset < offset + size) {
      if (s.dirty) d.flush_surface(s);  // keeps the parts the guest did not overwrite
      if (!s.depth) {
        d.upload_surface(s);
        ++i;
      } else {
        d.drop_surface(i);
      }
    } else {
      ++i;
    }
  }
}

bool GlBackend::read_last_frame(FramePixels& out) {
  Impl& d = *d_;
  if (!d.frame_tex) return false;
  out.width = d.frame_w;
  out.height = d.frame_h;
  out.rgba.resize(static_cast<size_t>(d.frame_w) * d.frame_h * 4);
  d.gl.glBindTexture(GL_TEXTURE_2D, d.frame_tex);
  d.gl.glPixelStorei(GL_PACK_ALIGNMENT, 1);
  d.gl.glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, out.rgba.data());
  // Scan-out ignores the alpha channel (the display buffer is effectively X8R8G8B8): the frame is opaque.
  for (size_t i = 3; i < out.rgba.size(); i += 4) out.rgba[i] = 255;
  return true;
}

bool GlBackend::read_color_surface(u32 location, u32 offset, FramePixels& out) {
  Impl& d = *d_;
  for (auto& s : d.surfaces) {
    if (s->depth || s->location != location || s->offset != offset || surface_color_is_float(s->fmt)) continue;
    out.width = s->w;
    out.height = s->h;
    out.rgba.resize(static_cast<size_t>(s->w) * s->h * 4);
    d.gl.glBindTexture(GL_TEXTURE_2D, s->tex);
    d.gl.glPixelStorei(GL_PACK_ALIGNMENT, 1);
    d.gl.glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, out.rgba.data());
    return true;
  }
  return false;
}

}  // namespace ps3rt::rsx
