// SDL2 front end: window, keyboard / game controller to cellPad, audio output of the cellAudio mixer, close request to the game.
#pragma once
#include <string>

#include "ps3rt/runtime.hpp"

struct SDL_Window;

class SdlFrontend {
 public:
  ~SdlFrontend() { shutdown(); }
  // Opens the window (1280x720 unless the game configured another video mode) and the audio device. False when SDL is unusable
  // (no display and no dummy driver): the caller then runs without front end.
  bool init(ps3rt::Runtime& rt);
  // Handles pending events (call from the main thread, repeatedly). Sleeps a few ms when idle.
  void pump(ps3rt::Runtime& rt);
  void shutdown();
  SDL_Window* window() const { return window_; }
  // True when the window was created with an OpenGL capable surface (the RSX renders into it).
  bool gl_window() const { return gl_window_; }

 private:
  void update_pad(ps3rt::Runtime& rt);
  SDL_Window* window_ = nullptr;
  bool gl_window_ = false;
  void* controller_ = nullptr;  // SDL_GameController*
  unsigned audio_dev_ = 0;
  bool sdl_up_ = false;
  unsigned keys_d1_ = 0, keys_d2_ = 0;
  int key_axes_[4] = {0, 0, 0, 0};  // lx ly rx ry from the keyboard (-1, 0, 1)
};
