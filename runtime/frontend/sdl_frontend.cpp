#include "sdl_frontend.hpp"

#include <SDL.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>

#include "ps3rt/frontend.hpp"
#include "sdl_gl_host.hpp"

using namespace ps3rt;

namespace {
constexpr u32 kPadSelect = 0x01, kPadStart = 0x08, kPadUp = 0x10, kPadRight = 0x20, kPadDown = 0x40, kPadLeft = 0x80;
constexpr u32 kPadL2 = 0x01, kPadR2 = 0x02, kPadL1 = 0x04, kPadR1 = 0x08, kPadTriangle = 0x10, kPadCircle = 0x20, kPadCross = 0x40,
              kPadSquare = 0x80;

u8 axis_to_byte(int v) { return static_cast<u8>(std::max(0, std::min(255, (v + 32768) * 255 / 65535))); }
}  // namespace

bool SdlFrontend::init(Runtime& rt) {
  if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER | SDL_INIT_EVENTS) != 0) {
    std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
    return false;
  }
  sdl_up_ = true;
  // The RSX renders with OpenGL into this window; without an OpenGL capable video driver the window is created plain (null GPU only).
  sdl_gl_set_attributes();
  window_ = SDL_CreateWindow("ps3rt", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, static_cast<int>(rt.cfg.video_width),
                             static_cast<int>(rt.cfg.video_height), SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_OPENGL);
  if (window_) {
    gl_window_ = true;
  } else {
    std::fprintf(stderr, "SDL_CreateWindow(OpenGL): %s; trying a window without OpenGL\n", SDL_GetError());
    window_ = SDL_CreateWindow("ps3rt", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, static_cast<int>(rt.cfg.video_width),
                               static_cast<int>(rt.cfg.video_height), SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE);
  }
  if (!window_) {
    std::fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError());
    return false;
  }
  for (int i = 0; i < SDL_NumJoysticks(); ++i) {
    if (SDL_IsGameController(i)) {
      controller_ = SDL_GameControllerOpen(i);
      if (controller_) break;
    }
  }
  SDL_AudioSpec want{}, have{};
  want.freq = 48000;
  want.format = AUDIO_F32SYS;
  want.channels = 2;
  want.samples = 512;
  audio_dev_ = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
  if (audio_dev_) {
    const SDL_AudioDeviceID dev = audio_dev_;
    frontend_set_audio_sink(rt, [dev](const float* s, u32 frames) {
      // keep the latency bounded: drop when more than 8 blocks wait
      if (SDL_GetQueuedAudioSize(dev) > 8 * 256 * 2 * sizeof(float)) return;
      SDL_QueueAudio(dev, s, frames * 2 * sizeof(float));
    });
    SDL_PauseAudioDevice(audio_dev_, 0);
  } else {
    std::fprintf(stderr, "SDL_OpenAudioDevice: %s (no sound)\n", SDL_GetError());
  }
  return true;
}

void SdlFrontend::update_pad(Runtime& rt) {
  PadState p;
  p.digital1 = static_cast<u8>(keys_d1_);
  p.digital2 = static_cast<u8>(keys_d2_);
  p.left_x = static_cast<u8>(128 + 127 * key_axes_[0]);
  p.left_y = static_cast<u8>(128 + 127 * key_axes_[1]);
  p.right_x = static_cast<u8>(128 + 127 * key_axes_[2]);
  p.right_y = static_cast<u8>(128 + 127 * key_axes_[3]);
  if (controller_) {
    SDL_GameController* c = static_cast<SDL_GameController*>(controller_);
    auto b = [&](SDL_GameControllerButton btn) { return SDL_GameControllerGetButton(c, btn) != 0; };
    if (b(SDL_CONTROLLER_BUTTON_BACK)) p.digital1 |= kPadSelect;
    if (b(SDL_CONTROLLER_BUTTON_LEFTSTICK)) p.digital1 |= 0x02;
    if (b(SDL_CONTROLLER_BUTTON_RIGHTSTICK)) p.digital1 |= 0x04;
    if (b(SDL_CONTROLLER_BUTTON_START)) p.digital1 |= kPadStart;
    if (b(SDL_CONTROLLER_BUTTON_DPAD_UP)) p.digital1 |= kPadUp;
    if (b(SDL_CONTROLLER_BUTTON_DPAD_RIGHT)) p.digital1 |= kPadRight;
    if (b(SDL_CONTROLLER_BUTTON_DPAD_DOWN)) p.digital1 |= kPadDown;
    if (b(SDL_CONTROLLER_BUTTON_DPAD_LEFT)) p.digital1 |= kPadLeft;
    if (b(SDL_CONTROLLER_BUTTON_LEFTSHOULDER)) p.digital2 |= kPadL1;
    if (b(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER)) p.digital2 |= kPadR1;
    if (b(SDL_CONTROLLER_BUTTON_Y)) p.digital2 |= kPadTriangle;
    if (b(SDL_CONTROLLER_BUTTON_B)) p.digital2 |= kPadCircle;
    if (b(SDL_CONTROLLER_BUTTON_A)) p.digital2 |= kPadCross;
    if (b(SDL_CONTROLLER_BUTTON_X)) p.digital2 |= kPadSquare;
    if (SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > 16000) p.digital2 |= kPadL2;
    if (SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 16000) p.digital2 |= kPadR2;
    auto dz = [](int v) { return std::abs(v) < 4000 ? 0 : v; };
    if (key_axes_[0] == 0) p.left_x = axis_to_byte(dz(SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_LEFTX)));
    if (key_axes_[1] == 0) p.left_y = axis_to_byte(dz(SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_LEFTY)));
    if (key_axes_[2] == 0) p.right_x = axis_to_byte(dz(SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_RIGHTX)));
    if (key_axes_[3] == 0) p.right_y = axis_to_byte(dz(SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_RIGHTY)));
  }
  frontend_set_pad(rt, 0, p);
}

void SdlFrontend::pump(Runtime& rt) {
  SDL_Event e;
  bool any = false;
  while (SDL_PollEvent(&e)) {
    any = true;
    switch (e.type) {
      case SDL_QUIT:
        sysutil_post_event(rt, SYSUTIL_REQUEST_EXITGAME, 0);
        break;
      case SDL_KEYDOWN:
      case SDL_KEYUP: {
        const bool down = e.type == SDL_KEYDOWN;
        auto bit = [&](unsigned& reg, unsigned mask) { reg = down ? (reg | mask) : (reg & ~mask); };
        switch (e.key.keysym.sym) {
          case SDLK_UP: bit(keys_d1_, kPadUp); break;
          case SDLK_DOWN: bit(keys_d1_, kPadDown); break;
          case SDLK_LEFT: bit(keys_d1_, kPadLeft); break;
          case SDLK_RIGHT: bit(keys_d1_, kPadRight); break;
          case SDLK_RETURN: bit(keys_d1_, kPadStart); break;
          case SDLK_BACKSPACE: bit(keys_d1_, kPadSelect); break;
          case SDLK_z: bit(keys_d2_, kPadCross); break;
          case SDLK_x: bit(keys_d2_, kPadCircle); break;
          case SDLK_a: bit(keys_d2_, kPadSquare); break;
          case SDLK_s: bit(keys_d2_, kPadTriangle); break;
          case SDLK_q: bit(keys_d2_, kPadL1); break;
          case SDLK_w: bit(keys_d2_, kPadR1); break;
          case SDLK_1: bit(keys_d2_, kPadL2); break;
          case SDLK_2: bit(keys_d2_, kPadR2); break;
          case SDLK_j: key_axes_[0] = down ? -1 : (key_axes_[0] == -1 ? 0 : key_axes_[0]); break;
          case SDLK_l: key_axes_[0] = down ? 1 : (key_axes_[0] == 1 ? 0 : key_axes_[0]); break;
          case SDLK_i: key_axes_[1] = down ? -1 : (key_axes_[1] == -1 ? 0 : key_axes_[1]); break;
          case SDLK_k: key_axes_[1] = down ? 1 : (key_axes_[1] == 1 ? 0 : key_axes_[1]); break;
          default: break;
        }
        break;
      }
      case SDL_CONTROLLERDEVICEADDED:
        if (!controller_) controller_ = SDL_GameControllerOpen(e.cdevice.which);
        break;
      case SDL_CONTROLLERDEVICEREMOVED:
        if (controller_ && SDL_GameControllerFromInstanceID(e.cdevice.which) == controller_) {
          SDL_GameControllerClose(static_cast<SDL_GameController*>(controller_));
          controller_ = nullptr;
        }
        break;
      default:
        break;
    }
  }
  update_pad(rt);
  if (!any) SDL_Delay(4);
}

void SdlFrontend::shutdown() {
  if (audio_dev_) {
    SDL_CloseAudioDevice(audio_dev_);
    audio_dev_ = 0;
  }
  if (controller_) {
    SDL_GameControllerClose(static_cast<SDL_GameController*>(controller_));
    controller_ = nullptr;
  }
  if (window_) {
    SDL_DestroyWindow(window_);
    window_ = nullptr;
  }
  if (sdl_up_) {
    SDL_Quit();
    sdl_up_ = false;
  }
}
