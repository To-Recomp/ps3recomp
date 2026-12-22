// A source of an OpenGL 4.3 core context for the RSX backend: a window of the SDL front end, or an offscreen context for headless
// runs and tests. Only the RSX thread calls make_current / swap.
#pragma once
#include <memory>
#include <string>

namespace ps3rt::rsx {

class GlHost {
 public:
  virtual ~GlHost() = default;
  // Makes the context current on the calling thread. False (and `err` set) on failure.
  virtual bool make_current(std::string& err) = 0;
  virtual void release_current() = 0;
  virtual void* get_proc(const char* name) = 0;
  // Presents the default framebuffer (no-op offscreen).
  virtual void swap() = 0;
  // Size of the default framebuffer in pixels (the window; 0x0 offscreen).
  virtual void drawable_size(int& w, int& h) = 0;
  virtual bool offscreen() const = 0;
  virtual const char* name() const = 0;
};

// Offscreen context: EGL surfaceless on Linux (Mesa llvmpipe / a GPU render node); on other platforms the SDL front end provides
// one (see sdl_gl_host.hpp). Returns null with `err` set when none can be created.
std::unique_ptr<GlHost> create_offscreen_host(std::string& err);

}  // namespace ps3rt::rsx
