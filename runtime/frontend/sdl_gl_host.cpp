#include "sdl_gl_host.hpp"

#include <SDL.h>

namespace {

class SdlGlHost final : public ps3rt::rsx::GlHost {
 public:
  SdlGlHost(SDL_Window* w, bool owns) : window_(w), owns_(owns) {}
  ~SdlGlHost() override {
    if (ctx_) SDL_GL_DeleteContext(ctx_);
    if (owns_ && window_) {
      SDL_DestroyWindow(window_);
      SDL_QuitSubSystem(SDL_INIT_VIDEO);
    }
  }
  bool make_current(std::string& err) override {
    if (!ctx_) {
      ctx_ = SDL_GL_CreateContext(window_);
      if (!ctx_) {
        err = std::string("SDL_GL_CreateContext: ") + SDL_GetError();
        return false;
      }
      SDL_GL_SetSwapInterval(0);  // the RSX paces itself on its 60 Hz clock
    }
    if (SDL_GL_MakeCurrent(window_, ctx_) != 0) {
      err = std::string("SDL_GL_MakeCurrent: ") + SDL_GetError();
      return false;
    }
    return true;
  }
  void release_current() override { SDL_GL_MakeCurrent(window_, nullptr); }
  void* get_proc(const char* name) override { return SDL_GL_GetProcAddress(name); }
  void swap() override { SDL_GL_SwapWindow(window_); }
  void drawable_size(int& w, int& h) override { SDL_GL_GetDrawableSize(window_, &w, &h); }
  bool offscreen() const override { return owns_; }
  const char* name() const override { return owns_ ? "SDL hidden window" : "SDL window"; }

 private:
  SDL_Window* window_;
  SDL_GLContext ctx_ = nullptr;
  bool owns_;
};

}  // namespace

void sdl_gl_set_attributes() {
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 4);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
  SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
  SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
}

std::unique_ptr<ps3rt::rsx::GlHost> make_sdl_window_gl_host(SDL_Window* window) { return std::make_unique<SdlGlHost>(window, false); }

std::unique_ptr<ps3rt::rsx::GlHost> make_sdl_offscreen_gl_host(std::string& err) {
  if (SDL_InitSubSystem(SDL_INIT_VIDEO) != 0) {
    err = std::string("SDL_InitSubSystem(VIDEO): ") + SDL_GetError();
    return nullptr;
  }
  sdl_gl_set_attributes();
  SDL_Window* w = SDL_CreateWindow("ps3rt", 0, 0, 64, 64, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
  if (!w) {
    err = std::string("SDL_CreateWindow(hidden, OpenGL): ") + SDL_GetError();
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    return nullptr;
  }
  return std::make_unique<SdlGlHost>(w, true);
}
