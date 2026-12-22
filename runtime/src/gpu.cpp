#include "ps3rt/gpu.hpp"

#include <atomic>
#include <chrono>
#include <thread>

#include "ps3rt/host.hpp"
#include "ps3rt/memory.hpp"

namespace ps3rt {

void AbortingGpu::attach(Memory&, const GpuAttach& a) {
  fatal("Gpu::attach(cmd=0x%08x size=0x%x ctrl=0x%08x io=0x%08x+0x%x): no RSX implementation is linked", a.command_base, a.command_size,
        a.ctrl_ea, a.io_base, a.io_size);
}
void AbortingGpu::flip(u32 head, u32 buffer) { fatal("Gpu::flip(head=%u, buffer=%u): no RSX implementation is linked", head, buffer); }
void AbortingGpu::wait_for_fifo(u32 put) { fatal("Gpu::wait_for_fifo(put=0x%x): no RSX implementation is linked", put); }
void AbortingGpu::set_display_buffer(u32 id, u32 off, u32 pitch, u32 w, u32 h) {
  fatal("Gpu::set_display_buffer(id=%u off=0x%x pitch=%u %ux%u): no RSX implementation is linked", id, off, pitch, w, h);
}
void AbortingGpu::map_io(u32 io, ea_t ea, u32 size) {
  fatal("Gpu::map_io(io=0x%x ea=0x%08x size=0x%x): no RSX implementation is linked", io, ea, size);
}
void AbortingGpu::unmap_io(u32 io, u32 size) { fatal("Gpu::unmap_io(io=0x%x size=0x%x): no RSX implementation is linked", io, size); }

void AbortingGpu::set_tile(u32 i, const GpuTile&) { fatal("Gpu::set_tile(%u): no RSX implementation is linked", i); }
void AbortingGpu::set_region(u32 i, const GpuRegion&) { fatal("Gpu::set_region(%u): no RSX implementation is linked", i); }

struct NullGpu::Impl {
  Memory* mem = nullptr;
  ea_t ctrl = 0;
  std::atomic<bool> stop{false};
  std::atomic<u32> pending_flips{0};
  std::thread th;
};

void NullGpu::attach(Memory& mem, const GpuAttach& a) {
  if (impl_) return;
  impl_ = new Impl;
  impl_->mem = &mem;
  impl_->ctrl = a.ctrl_ea;
  Impl* im = impl_;
  im->th = std::thread([im] {
    while (!im->stop) {
      std::this_thread::sleep_for(std::chrono::microseconds(16667));
      // The command stream is not interpreted: everything the guest put is declared consumed.
      im->mem->w32(im->ctrl + 4, im->mem->r32(im->ctrl));
      gpu_report_vblank();
      if (im->pending_flips.exchange(0) != 0) gpu_report_flip_done();
    }
  });
}

void NullGpu::flip(u32, u32) {
  if (impl_) ++impl_->pending_flips;
}

void NullGpu::wait_for_fifo(u32) {
  if (impl_) impl_->mem->w32(impl_->ctrl + 4, impl_->mem->r32(impl_->ctrl));
}

void NullGpu::shutdown() {
  if (!impl_) return;
  impl_->stop = true;
  if (impl_->th.joinable()) impl_->th.join();
  delete impl_;
  impl_ = nullptr;
}

}  // namespace ps3rt
