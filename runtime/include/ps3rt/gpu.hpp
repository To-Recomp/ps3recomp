// Interface between the lv2/cellGcm HLE and the RSX implementation (a later component). The default implementation logs the
// call and aborts: a run that reaches the GPU without an implementation tells exactly which hook is missing.
#pragma once
#include "ps3rt/types.hpp"

namespace ps3rt {

class Memory;

struct GpuAttach {
  ea_t command_base = 0;   // start of the command buffer (guest address, io mapped)
  u32 command_size = 0;
  ea_t ctrl_ea = 0;        // CellGcmControl: u32 put, get, ref (big endian) at ctrl_ea
  ea_t io_base = 0;        // beginning of the io (main memory) mapping
  u32 io_size = 0;
  ea_t local_base = 0;     // local memory aperture (map::kRsxLocal)
  u32 local_size = 0;
  ea_t report_ea = 0;      // report/label area (cellGcm "context data")
  ea_t driver_info_ea = 0;
};

// Tile and depth-cull (zcull) regions as the guest configured them (cellGcmSetTileInfo + cellGcmBindTile, cellGcmBindZcull).
struct GpuTile {
  u32 location = 0, offset = 0, size = 0, pitch = 0, comp = 0, base = 0, bank = 0;
  bool bound = false;
};
struct GpuRegion {
  u32 offset = 0, width = 0, height = 0, cull_start = 0, zformat = 0, aaformat = 0, cull_dir = 0, cull_format = 0, sfunc = 0, sref = 0,
      smask = 0;
  bool bound = false;
};

class Gpu {
 public:
  virtual ~Gpu() = default;
  // The guest called cellGcmInit / sys_rsx_context_allocate: the FIFO lives in guest memory, the GPU thread consumes it.
  virtual void attach(Memory& mem, const GpuAttach& a) = 0;
  // cellGcmSetFlip / cellGcmSetPrepareFlip: present display buffer `buffer_id` at the next vsync.
  virtual void flip(u32 head, u32 buffer_id) = 0;
  // The guest spins on get/put (cellGcmFlush, cellGcmSetWaitFlip...): block until the GPU has consumed up to `put`.
  virtual void wait_for_fifo(u32 put) = 0;
  // cellGcmSetDisplayBuffer
  virtual void set_display_buffer(u32 id, u32 offset, u32 pitch, u32 width, u32 height) = 0;
  // io mapping (cellGcmMapMainMemory / sys_rsx_context_iomap): io offset <-> guest effective address.
  virtual void map_io(u32 io_offset, ea_t ea, u32 size) = 0;
  virtual void unmap_io(u32 io_offset, u32 size) = 0;
  // Callbacks registered by the guest (cellGcmSetFlipHandler / VBlankHandler / GraphicsHandler / QueueHandler) are called by the
  // implementation through Runtime::call_guest_async.
  virtual void set_tile(u32 index, const GpuTile& t) = 0;
  virtual void set_region(u32 index, const GpuRegion& z) = 0;
  virtual void shutdown() = 0;
};

// Report from the Gpu implementation (any host thread): a vertical blank happened / the flip queued last was displayed. They
// update the counters and flip status that cellGcmGetVBlankCount / cellGcmGetFlipStatus return and run the guest handlers
// registered with cellGcmSetVBlankHandler / cellGcmSetFlipHandler.
void gpu_report_vblank();
void gpu_report_flip_done();

// Default: every hook calls fatal() naming the hook.
class AbortingGpu final : public Gpu {
 public:
  void attach(Memory&, const GpuAttach&) override;
  void flip(u32, u32) override;
  void wait_for_fifo(u32) override;
  void set_display_buffer(u32, u32, u32, u32, u32) override;
  void map_io(u32, ea_t, u32) override;
  void unmap_io(u32, u32) override;
  void set_tile(u32, const GpuTile&) override;
  void set_region(u32, const GpuRegion&) override;
  void shutdown() override {}
};

// Bring-up GPU (ps3-run --null-gpu): consumes the command FIFO by setting get = put, completes every flip at the next 60 Hz vblank
// and draws nothing. It lets the guest run past its graphics initialisation to show what it needs next.
class NullGpu final : public Gpu {
 public:
  ~NullGpu() override { shutdown(); }
  void attach(Memory& mem, const GpuAttach& a) override;
  void flip(u32 head, u32 buffer_id) override;
  void wait_for_fifo(u32 put) override;
  void set_display_buffer(u32, u32, u32, u32, u32) override {}
  void map_io(u32, ea_t, u32) override {}
  void unmap_io(u32, u32) override {}
  void set_tile(u32, const GpuTile&) override {}
  void set_region(u32, const GpuRegion&) override {}
  void shutdown() override;

 private:
  struct Impl;
  Impl* impl_ = nullptr;
};

}  // namespace ps3rt
