// OpenGL context providers on top of SDL2 for the RSX backend (rsx/gl_host.hpp).
#pragma once
#include <memory>
#include <string>

#include "gl_host.hpp"

struct SDL_Window;

// Context for an existing window created with SDL_WINDOW_OPENGL (not owned). The context itself is created on the RSX thread.
std::unique_ptr<ps3rt::rsx::GlHost> make_sdl_window_gl_host(SDL_Window* window);
// Context on a hidden window owned by the host (headless runs and tests where EGL is not available).
std::unique_ptr<ps3rt::rsx::GlHost> make_sdl_offscreen_gl_host(std::string& err);
// Sets the context attributes (4.3 core, double buffered) that have to be in place before the window is created.
void sdl_gl_set_attributes();
