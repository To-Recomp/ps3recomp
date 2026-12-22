// The presenter into a window: a flipped display buffer must reach the default framebuffer with guest row 0 at the top of the window.
// Uses a hidden SDL window; skips when SDL cannot create an OpenGL window (no display).
#include "rsx_harness.hpp"
#include "sdl_gl_host.hpp"

using namespace rsxtest;

int main() {
  std::string why;
  std::unique_ptr<GlHost> host = make_sdl_offscreen_gl_host(why);
  if (!host) {
    std::printf("SKIP: SDL could not create an OpenGL window (%s)\n", why.c_str());
    return 77;
  }
  GlHost* raw = host.get();
  {  // probe the context: CI machines without a GPU hand out GL 1.x contexts that lack the 4.3 entry points
    if (!raw->make_current(why)) {
      std::printf("SKIP: no current OpenGL context (%s)\n", why.c_str());
      return 77;
    }
    using GetString = const unsigned char* (*)(unsigned);
    auto gs = reinterpret_cast<GetString>(raw->get_proc("glGetString"));
    const char* ver = gs ? reinterpret_cast<const char*>(gs(0x1F02 /*GL_VERSION*/)) : nullptr;
    int major = 0, minor = 0;
    if (ver) std::sscanf(ver, "%d.%d", &major, &minor);
    const bool ok43 = major > 4 || (major == 4 && minor >= 3);
    const bool has_mask = raw->get_proc("glColorMaski") != nullptr;
    raw->release_current();
    if (!ok43 || !has_mask) {
      std::printf("SKIP: the window context is OpenGL %s, 4.3 is required\n", ver ? ver : "(unknown)");
      return 77;
    }
  }
  Memory mem;
  mem.map(kIo, kIoSize);
  mem.map(map::kRsxLocal, 0x01000000);
  RsxGpu gpu(std::move(host));
  gpu.map_io(0, kIo, kIoSize);
  GpuAttach a;
  a.command_base = kIo; a.command_size = 0x100000; a.ctrl_ea = kIo + kCtrl; a.io_base = kIo; a.io_size = kIoSize;
  a.local_base = map::kRsxLocal; a.local_size = 0x0F900000; a.report_ea = kIo + kLabels;
  mem.w32(a.ctrl_ea, 0x1000);
  mem.w32(a.ctrl_ea + 4, 0x1000);
  gpu.attach(mem, a);
  gpu.set_display_buffer(0, 0x100000, 16 * 4, 16, 16);

  std::vector<u32> cmd;
  auto method = [&](u32 m, std::initializer_list<u32> v) {
    cmd.push_back((static_cast<u32>(v.size()) << 18) | m);
    for (u32 x : v) cmd.push_back(x);
  };
  method(NV4097_SET_SURFACE_FORMAT, {SURF_A8R8G8B8 | (SURF_TYPE_PITCH << 8)});
  method(NV4097_SET_CONTEXT_DMA_COLOR_A, {0xFEED0000});
  method(NV4097_SET_SURFACE_PITCH_A, {64});
  method(NV4097_SET_SURFACE_COLOR_AOFFSET, {0x100000});
  method(NV4097_SET_SURFACE_COLOR_TARGET, {1});
  method(NV4097_SET_SURFACE_CLIP_HORIZONTAL, {16u << 16});
  method(NV4097_SET_SURFACE_CLIP_VERTICAL, {16u << 16});
  method(NV4097_SET_SCISSOR_HORIZONTAL, {16u << 16});
  method(NV4097_SET_SCISSOR_VERTICAL, {16u << 16});
  method(NV4097_SET_COLOR_CLEAR_VALUE, {0xFFFF0000});  // red everywhere
  method(NV4097_CLEAR_SURFACE, {0xF0});
  method(NV4097_SET_SCISSOR_VERTICAL, {8u | (8u << 16)});  // bottom half
  method(NV4097_SET_COLOR_CLEAR_VALUE, {0xFF0000FF});      // blue
  method(NV4097_CLEAR_SURFACE, {0xF0});
  method(0xFEAC, {0});
  u32 pos = 0x1000;
  for (u32 w : cmd) { mem.w32(kIo + pos, w); pos += 4; }
  mem.w32(kIo + kCtrl, pos);
  CHECK(gpu.wait_idle(10000));
  CHECK_EQ(gpu.frames_presented(), 1u);

  bool read_ok = false;
  u8 top[4] = {}, bottom[4] = {};
  int ww = 0, wh = 0;
  gpu.run_on_gpu_thread([&] {
    using Fn = void(*)(int, int, int, int, unsigned, unsigned, void*);
    using Fb = void(*)(unsigned, unsigned);
    auto read = reinterpret_cast<Fn>(raw->get_proc("glReadPixels"));
    auto bind = reinterpret_cast<Fb>(raw->get_proc("glBindFramebuffer"));
    raw->drawable_size(ww, wh);
    if (!read || !bind || ww <= 0 || wh <= 0) return;
    bind(0x8D40 /*GL_FRAMEBUFFER*/, 0);
    read(ww / 2, wh - 3, 1, 1, 0x1908, 0x1401, top);    // GL row wh-3 is near the top of the window
    read(ww / 2, 2, 1, 1, 0x1908, 0x1401, bottom);
    read_ok = true;
  });
  if (!read_ok) {
    std::printf("SKIP: the window has no readable drawable (%dx%d)\n", ww, wh);
    return 77;
  }
  std::fprintf(stderr, "window %dx%d top=%u,%u,%u bottom=%u,%u,%u\n", ww, wh, top[0], top[1], top[2], bottom[0], bottom[1], bottom[2]);
  CHECK(top[0] > 250 && top[1] < 5 && top[2] < 5);            // guest top half: red
  CHECK(bottom[2] > 250 && bottom[0] < 5 && bottom[1] < 5);   // guest bottom half: blue
  gpu.shutdown();
  return TEST_RESULT();
}
