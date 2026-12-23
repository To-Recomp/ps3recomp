// RsxGpu: the RSX implementation of the Gpu interface. A GPU thread consumes the command FIFO, executes the NV406E / NV4097 / NV0039 /
// NV3062 / NV309E / NV308A / NV3089 methods and renders with the OpenGL backend; a clock thread produces the 60 Hz vertical blank.
#pragma once
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "gl_host.hpp"
#include "ps3rt/gpu.hpp"
#include "rsx_backend.hpp"

namespace ps3rt {

class RsxGpu final : public Gpu {
 public:
  // `host` provides the GL context (window or offscreen).
  explicit RsxGpu(std::unique_ptr<rsx::GlHost> host);
  ~RsxGpu() override;

  void attach(Memory& mem, const GpuAttach& a) override;
  void flip(u32 head, u32 buffer_id) override;
  void wait_for_fifo(u32 put) override;
  void set_display_buffer(u32 id, u32 offset, u32 pitch, u32 width, u32 height) override;
  void map_io(u32 io_offset, ea_t ea, u32 size) override;
  void unmap_io(u32 io_offset, u32 size) override;
  void set_tile(u32 index, const GpuTile& t) override;
  void set_region(u32 index, const GpuRegion& z) override;
  void shutdown() override;
  // Test accelerator: the guest vblank/flip clock rate in Hz (default 59.94; 'guest' time, so it is further multiplied by the time scale).
  void set_vblank_hz(double hz);

  // ---- tools and tests ----
  // Waits until the GPU consumed everything up to put (true), or the time ran out.
  bool wait_idle(unsigned timeout_ms);
  // Runs `fn` on the GPU thread (GL context current) and waits for it.
  void run_on_gpu_thread(const std::function<void()>& fn);
  bool read_last_frame(rsx::FramePixels& out);
  bool read_color_surface(u32 location, u32 offset, rsx::FramePixels& out);
  u64 frames_presented() const;
  u64 draw_calls() const;
  // Methods the guest used that the RSX does not implement (each listed once, "0xMETHOD name value").
  std::vector<std::string> unimplemented_methods() const;
  // Window mode: called after each presented frame on the GPU thread (screenshots).
  void set_frame_callback(std::function<void(rsx::GlBackend&)> cb);

 private:
  struct Impl;
  std::unique_ptr<Impl> d_;
};

}  // namespace ps3rt
