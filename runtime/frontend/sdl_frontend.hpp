// SDL2 front end: window, keyboard / game controller to cellPad, audio output of the cellAudio mixer, close request to the game.
#pragma once
#include <string>

#include <atomic>

#include "ps3rt/audio_ring.hpp"
#include "ps3rt/frontend.hpp"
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
  // Test input (ps3-run --virtual-pad): attaches an SDL virtual game controller, makes it the pad and plays the route's buttons and
  // left stick on it, so they take the same way as a real controller's (SDL mapping -> this front end -> cellPad). Vibration the game
  // asks for is logged. Call after init(). False when SDL cannot create it.
  bool use_virtual_pad(ps3rt::Runtime& rt);
  SDL_Window* window() const { return window_; }
  // The state of the window's audio output so far; empty without an audio device. Any thread.
  std::string audio_summary() const;
  // True when the window was created with an OpenGL capable surface (the RSX renders into it).
  bool gl_window() const { return gl_window_; }

 private:
  void update_pad(ps3rt::Runtime& rt);
  void drive_virtual_pad(ps3rt::Runtime& rt);
  void update_rumble(ps3rt::Runtime& rt);
  void* virtual_ = nullptr;  // SDL_Joystick* of the virtual controller
  ps3rt::PadRumble rumble_{};
  unsigned rumble_at_ = 0;  // SDL_GetTicks of the last command: a long vibration is renewed
  SDL_Window* window_ = nullptr;
  bool gl_window_ = false;
  void* controller_ = nullptr;  // SDL_GameController*
  unsigned audio_dev_ = 0;
  ps3rt::AudioRing audio_ring_{1024, 4096};  // 21 ms of cushion, 85 ms at most
  std::atomic<unsigned> audio_blocks_{0};  // mixer blocks received
  bool sdl_up_ = false;
  unsigned keys_d1_ = 0, keys_d2_ = 0;
  int key_axes_[4] = {0, 0, 0, 0};  // lx ly rx ry from the keyboard (-1, 0, 1)
};
