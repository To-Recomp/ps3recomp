// EGL surfaceless OpenGL 4.3 core context, loaded with dlopen so no EGL development files are needed to build.
#include <cstdint>
#include <cstring>

#include "gl_host.hpp"

#if defined(__linux__) || defined(__FreeBSD__)
#include <dlfcn.h>

namespace ps3rt::rsx {
namespace {

using EGLDisplay = void*;
using EGLConfig = void*;
using EGLContext = void*;
using EGLSurface = void*;
using EGLBoolean = unsigned int;
using EGLint = std::int32_t;
using EGLenum = unsigned int;

constexpr EGLint kNone = 0x3038, kRenderableType = 0x3040, kOpenGLBit = 0x0008, kSurfaceType = 0x3033, kPbufferBit = 0x0001,
                 kContextMajor = 0x3098, kContextMinor = 0x30FB, kProfileMask = 0x30FD, kCoreBit = 0x0001, kRedSize = 0x3024;
constexpr EGLenum kOpenGLApi = 0x30A2, kPlatformSurfaceless = 0x31DD, kPlatformDevice = 0x313F;

struct EglHost final : GlHost {
  void* lib = nullptr;
  EGLDisplay dpy = nullptr;
  EGLContext ctx = nullptr;
  EGLSurface pbuf = nullptr;
  bool ok = false;

  EGLBoolean (*eglInitialize)(EGLDisplay, EGLint*, EGLint*) = nullptr;
  EGLBoolean (*eglBindAPI)(EGLenum) = nullptr;
  EGLBoolean (*eglChooseConfig)(EGLDisplay, const EGLint*, EGLConfig*, EGLint, EGLint*) = nullptr;
  EGLContext (*eglCreateContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint*) = nullptr;
  EGLBoolean (*eglMakeCurrent)(EGLDisplay, EGLSurface, EGLSurface, EGLContext) = nullptr;
  EGLBoolean (*eglDestroyContext)(EGLDisplay, EGLContext) = nullptr;
  EGLBoolean (*eglTerminate)(EGLDisplay) = nullptr;
  EGLSurface (*eglCreatePbufferSurface)(EGLDisplay, EGLConfig, const EGLint*) = nullptr;
  EGLBoolean (*eglDestroySurface)(EGLDisplay, EGLSurface) = nullptr;
  void* (*eglGetProcAddress)(const char*) = nullptr;
  EGLint (*eglGetError)() = nullptr;
  EGLDisplay (*eglGetDisplay)(void*) = nullptr;
  EGLDisplay (*eglGetPlatformDisplayEXT)(EGLenum, void*, const EGLint*) = nullptr;

  bool open(std::string& err) {
    lib = dlopen("libEGL.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!lib) lib = dlopen("libEGL.so", RTLD_LAZY | RTLD_LOCAL);
    if (!lib) {
      err = "libEGL not found";
      return false;
    }
#define LOAD(n)                                                                  \
  n = reinterpret_cast<decltype(n)>(dlsym(lib, #n));                             \
  if (!n) {                                                                      \
    err = "libEGL lacks " #n;                                                    \
    return false;                                                                \
  }
    LOAD(eglInitialize) LOAD(eglBindAPI) LOAD(eglChooseConfig) LOAD(eglCreateContext) LOAD(eglMakeCurrent)
    LOAD(eglDestroyContext) LOAD(eglTerminate) LOAD(eglCreatePbufferSurface) LOAD(eglDestroySurface)
    LOAD(eglGetProcAddress) LOAD(eglGetError) LOAD(eglGetDisplay)
#undef LOAD
    eglGetPlatformDisplayEXT = reinterpret_cast<decltype(eglGetPlatformDisplayEXT)>(eglGetProcAddress("eglGetPlatformDisplayEXT"));
    // Surfaceless platform first (no display server needed), then the default display.
    EGLint major = 0, minor = 0;
    if (eglGetPlatformDisplayEXT) {
      dpy = eglGetPlatformDisplayEXT(kPlatformSurfaceless, nullptr, nullptr);
      if (dpy && !eglInitialize(dpy, &major, &minor)) dpy = nullptr;
    }
    if (!dpy) {
      dpy = eglGetDisplay(nullptr);
      if (!dpy || !eglInitialize(dpy, &major, &minor)) {
        err = "eglInitialize failed";
        return false;
      }
    }
    if (!eglBindAPI(kOpenGLApi)) {
      err = "eglBindAPI(OpenGL) failed";
      return false;
    }
    // A pbuffer capable config, with a tiny pbuffer, makes the context current even where surfaceless contexts are missing.
    const EGLint cfg_attr[] = {kRenderableType, kOpenGLBit, kSurfaceType, kPbufferBit, kRedSize, 8, kNone};
    EGLConfig cfg = nullptr;
    EGLint n = 0;
    if (!eglChooseConfig(dpy, cfg_attr, &cfg, 1, &n) || n < 1) {
      const EGLint cfg2[] = {kRenderableType, kOpenGLBit, kNone};
      if (!eglChooseConfig(dpy, cfg2, &cfg, 1, &n) || n < 1) {
        err = "no EGL config for desktop OpenGL";
        return false;
      }
    }
    const EGLint ctx_attr[] = {kContextMajor, 4, kContextMinor, 3, kProfileMask, kCoreBit, kNone};
    ctx = eglCreateContext(dpy, cfg, nullptr, ctx_attr);
    if (!ctx) {
      err = "eglCreateContext(4.3 core) failed";
      return false;
    }
    const EGLint pb_attr[] = {0x3057 /*EGL_WIDTH*/, 16, 0x3056 /*EGL_HEIGHT*/, 16, kNone};
    pbuf = eglCreatePbufferSurface(dpy, cfg, pb_attr);  // may fail on surfaceless: then no surface is used
    ok = true;
    return true;
  }

  ~EglHost() override {
    if (dpy) {
      eglMakeCurrent(dpy, nullptr, nullptr, nullptr);
      if (pbuf) eglDestroySurface(dpy, pbuf);
      if (ctx) eglDestroyContext(dpy, ctx);
      eglTerminate(dpy);
    }
    if (lib) dlclose(lib);
  }
  bool make_current(std::string& err) override {
    if (!eglMakeCurrent(dpy, pbuf, pbuf, ctx)) {
      err = "eglMakeCurrent failed";
      return false;
    }
    return true;
  }
  void release_current() override { eglMakeCurrent(dpy, nullptr, nullptr, nullptr); }
  void* get_proc(const char* name) override {
    void* p = eglGetProcAddress(name);
    if (!p) p = dlsym(lib, name);
    return p;
  }
  void swap() override {}
  void drawable_size(int& w, int& h) override { w = h = 0; }
  bool offscreen() const override { return true; }
  const char* name() const override { return "EGL surfaceless"; }
};

}  // namespace

std::unique_ptr<GlHost> create_offscreen_host(std::string& err) {
  auto h = std::make_unique<EglHost>();
  if (!h->open(err)) return nullptr;
  return h;
}

}  // namespace ps3rt::rsx

#else

namespace ps3rt::rsx {
std::unique_ptr<GlHost> create_offscreen_host(std::string& err) {
  err = "no EGL on this platform; use the SDL host (sdl_gl_host.hpp)";
  return nullptr;
}
}  // namespace ps3rt::rsx

#endif
