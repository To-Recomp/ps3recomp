// OpenGL backend of the RSX: render target / texture caches, shader cache, draw, clear and present.
#pragma once
#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "gl_api.hpp"
#include "rsx_state.hpp"

namespace ps3rt::rsx {

// Access to the memory the RSX addresses: location 0 = local memory (offset from map::kRsxLocal), 1 = main memory through the io map.
class GuestMem {
 public:
  virtual ~GuestMem() = default;
  // Host pointer to `size` bytes that are contiguous in host memory, or null.
  virtual u8* ptr(u32 location, u32 offset, u32 size) = 0;
  virtual bool copy_from(u32 location, u32 offset, void* dst, u32 size) = 0;
  virtual bool copy_to(u32 location, u32 offset, const void* src, u32 size) = 0;
};

struct DrawBatch {
  u32 prim = 0;                 // RSX primitive type 1..10
  bool indexed = false;
  bool restart = false;         // indices may hold kRestart
  std::vector<u32> indices;     // relative to the batch's vertex arrays
  u32 vertex_count = 0;
  struct Attr {
    bool array = false;
    std::vector<float> data;    // vertex_count vec4
    float value[4] = {0, 0, 0, 1};  // register value when no array is bound
  } attr[16];
  static constexpr u32 kRestart = 0xFFFFFFFFu;
};

// What a primitive type turns into on the host.
struct HostPrimitive {
  u32 gl_mode = 0;              // GL enum
  bool use_indices = false;     // `indices` holds the (generated) list
  std::vector<u32> indices;
};
// Expands quads / quad strips to triangles and maps the rest 1:1. `count` vertices (sequential) or the given indices.
// Returns false for an invalid primitive type.
bool expand_primitive(u32 rsx_prim, const std::vector<u32>* src_indices, u32 count, bool restart, HostPrimitive& out);

struct FramePixels {
  u32 width = 0, height = 0;
  std::vector<u8> rgba;  // top row first
};

// Counters of the GPU thread, printed once per second with PS3RT_RSX_STATS=1.
struct RsxStats {
  u64 draws = 0, tex_uploads = 0, tex_upload_us = 0, shader_compiles = 0, draw_us = 0, vertex_us = 0, flips = 0, flip_wait_us = 0, surface_flushes = 0, vertices = 0;
  u64 tex_gpu_copies = 0, tex_us = 0, present_us = 0, fifo_idle_us = 0, flush_us = 0;  // texture lookup+upload, present+swap, GPU thread waiting for the guest, surface write-backs
  u64 flip_gap[4] = {};  // flips by the vblanks since the previous flip was shown: 1 (on time), 2, 3, 4 or more
  u64 sec_us[8] = {};  // draw() sections: 0 targets, 1 fragment program, 2 vertex program, 3 uniforms, 4 state+textures, 5 geometry upload+draw
};
extern RsxStats g_rsx_stats;  // written by the GPU thread only
extern std::atomic<u64> g_rsx_vblanks;  // ticks of the 60 Hz clock thread
// Adds the time of its scope to one RsxStats counter (microseconds).
struct ScopedStatUs {
  u64& slot;
  std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
  explicit ScopedStatUs(u64& s) : slot(s) {}
  ~ScopedStatUs() { slot += static_cast<u64>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count()); }
};

class GlBackend {
 public:
  GlBackend(gl::Api& gl, GuestMem& mem);
  ~GlBackend();
  bool init(std::string& err);

  void clear(const RegFile& rf, u32 arg);
  // Returns false with `err` when the draw cannot be translated (the caller aborts loudly).
  bool draw(const RegFile& rf, const DrawBatch& batch, u32 vp_generation, std::string& err);
  // Draws the display buffer to the default framebuffer (window size win_w x win_h; 0 offscreen) and keeps it as the last frame.
  void present(u32 location, u32 offset, u32 pitch, u32 width, u32 height, int win_w, int win_h);
  // Writes the render targets overlapping [offset, offset + size) back to guest memory.
  void flush_range(u32 location, u32 offset, u32 size);
  // Guest memory in the range changed behind the caches: drop the textures and re-read the surfaces.
  void invalidate_range(u32 location, u32 offset, u32 size);
  void frame_end() { ++frame_epoch_; }
  bool read_last_frame(FramePixels& out);
  // Debug aid: writes every colour surface as <dir>/<tag>_rt_<location>_<offset>.png.
  void arm_draw_dump(bool on) { draw_dump_armed_ = on; }
  void dump_surfaces(const std::string& dir, const std::string& tag);
  // Test support: color surface contents as RGBA8, top row first. False when no such surface exists.
  bool read_color_surface(u32 location, u32 offset, FramePixels& out);

 private:
  struct Surface;
  struct TexEntry;
  struct Impl;
  std::unique_ptr<Impl> d_;
  gl::Api& gl_;
  GuestMem& mem_;
  u64 frame_epoch_ = 1;
  bool draw_dump_armed_ = false;
};

}  // namespace ps3rt::rsx
