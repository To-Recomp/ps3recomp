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
      if (controller_) {
        std::fprintf(stderr, "[pad] controller: %s\n", SDL_GameControllerName(static_cast<SDL_GameController*>(controller_)));
        break;
      }
    }
  }
  SDL_AudioSpec want{}, have{};
  want.freq = 48000;
  want.format = AUDIO_F32SYS;
  want.channels = 2;
  want.samples = 512;
  want.userdata = &audio_ring_;
  want.callback = [](void* ring, Uint8* out, int bytes) { static_cast<AudioRing*>(ring)->pull(reinterpret_cast<float*>(out), static_cast<u32>(bytes) / (2 * sizeof(float))); };
  audio_dev_ = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
  if (audio_dev_) {
    frontend_set_audio_sink(rt, [this](const float* s, u32 frames) {
      ++audio_blocks_;
      audio_ring_.push(s, frames);
    });
    SDL_PauseAudioDevice(audio_dev_, 0);
  } else {
    std::fprintf(stderr, "SDL_OpenAudioDevice: %s (no sound)\n", SDL_GetError());
  }
  return true;
}

namespace {
// cellPad button bit -> the controller button a player presses for it (the reverse of update_pad, written out on its own so that a
// wrong mapping there shows in a test run).
struct VirtualButton {
  u32 bit;  // digital1 | digital2 << 8, the layout of Runtime::script_buttons
  SDL_GameControllerButton button;
};
constexpr VirtualButton kVirtualButtons[] = {
    {0x0001, SDL_CONTROLLER_BUTTON_BACK},          {0x0002, SDL_CONTROLLER_BUTTON_LEFTSTICK},  {0x0004, SDL_CONTROLLER_BUTTON_RIGHTSTICK},
    {0x0008, SDL_CONTROLLER_BUTTON_START},         {0x0010, SDL_CONTROLLER_BUTTON_DPAD_UP},    {0x0020, SDL_CONTROLLER_BUTTON_DPAD_RIGHT},
    {0x0040, SDL_CONTROLLER_BUTTON_DPAD_DOWN},     {0x0080, SDL_CONTROLLER_BUTTON_DPAD_LEFT},  {0x0400, SDL_CONTROLLER_BUTTON_LEFTSHOULDER},
    {0x0800, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER}, {0x1000, SDL_CONTROLLER_BUTTON_Y},          {0x2000, SDL_CONTROLLER_BUTTON_B},
    {0x4000, SDL_CONTROLLER_BUTTON_A},             {0x8000, SDL_CONTROLLER_BUTTON_X}};

int SDLCALL virtual_rumble(void*, Uint16 low, Uint16 high) {
  std::fprintf(stderr, "[pad] virtual controller vibrates: low %u high %u\n", low, high);
  return 0;
}
}  // namespace

bool SdlFrontend::use_virtual_pad(Runtime& rt) {
  // without it SDL ignores presses while the window has no focus (an SSH session has no desktop to give it one)
  SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
  SDL_VirtualJoystickDesc d{};
  d.version = SDL_VIRTUAL_JOYSTICK_DESC_VERSION;
  d.type = SDL_JOYSTICK_TYPE_GAMECONTROLLER;
  d.naxes = SDL_CONTROLLER_AXIS_MAX;
  d.nbuttons = SDL_CONTROLLER_BUTTON_MAX;
  d.name = "ps3rt virtual controller";
  d.Rumble = virtual_rumble;
  const int index = SDL_JoystickAttachVirtualEx(&d);
  if (index < 0 || !SDL_IsGameController(index)) {
    std::fprintf(stderr, "[pad] no virtual controller: %s\n", SDL_GetError());
    return false;
  }
  if (controller_) SDL_GameControllerClose(static_cast<SDL_GameController*>(controller_));
  controller_ = SDL_GameControllerOpen(index);
  if (!controller_) return false;
  virtual_ = SDL_GameControllerGetJoystick(static_cast<SDL_GameController*>(controller_));
  rt.script_through_frontend = true;
  std::fprintf(stderr, "[pad] controller: %s (route inputs)\n", SDL_GameControllerName(static_cast<SDL_GameController*>(controller_)));
  return true;
}

void SdlFrontend::drive_virtual_pad(Runtime& rt) {
  SDL_Joystick* j = static_cast<SDL_Joystick*>(virtual_);
  const u32 pressed = rt.script_buttons.load(std::memory_order_relaxed);
  for (const VirtualButton& v : kVirtualButtons) SDL_JoystickSetVirtualButton(j, v.button, (pressed & v.bit) ? 1 : 0);
  const s32 stick = rt.script_stick.load(std::memory_order_relaxed);
  auto axis = [](u32 byte) { return static_cast<Sint16>(static_cast<int>(byte) * 257 - 32768); };
  SDL_JoystickSetVirtualAxis(j, SDL_CONTROLLER_AXIS_LEFTX, stick < 0 ? 0 : axis(stick & 0xFF));
  SDL_JoystickSetVirtualAxis(j, SDL_CONTROLLER_AXIS_LEFTY, stick < 0 ? 0 : axis((stick >> 8) & 0xFF));
  const s32 rstick = rt.script_rstick.load(std::memory_order_relaxed);
  SDL_JoystickSetVirtualAxis(j, SDL_CONTROLLER_AXIS_RIGHTX, rstick < 0 ? 0 : axis(rstick & 0xFF));
  SDL_JoystickSetVirtualAxis(j, SDL_CONTROLLER_AXIS_RIGHTY, rstick < 0 ? 0 : axis((rstick >> 8) & 0xFF));
  // triggers rest at the low end of the joystick range
  SDL_JoystickSetVirtualAxis(j, SDL_CONTROLLER_AXIS_TRIGGERLEFT, (pressed & 0x0100) ? 32767 : -32768);
  SDL_JoystickSetVirtualAxis(j, SDL_CONTROLLER_AXIS_TRIGGERRIGHT, (pressed & 0x0200) ? 32767 : -32768);
  SDL_GameControllerUpdate();
}

void SdlFrontend::update_rumble(Runtime& rt) {
  if (!controller_) return;
  const PadRumble want = frontend_get_rumble(rt, 0);
  const Uint32 now = SDL_GetTicks();
  if (want == rumble_ && (want == PadRumble{} || now - rumble_at_ < 30000)) return;
  rumble_ = want;
  rumble_at_ = now;
  // the large motor is the low frequency one; the game sets and clears, so each command lasts until the next
  SDL_GameControllerRumble(static_cast<SDL_GameController*>(controller_), static_cast<Uint16>(want.large * 257), want.small ? 0xFFFF : 0, 60000);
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
          rumble_ = {};
        }
        break;
      default:
        break;
    }
  }
  if (virtual_) drive_virtual_pad(rt);
  update_pad(rt);
  update_rumble(rt);
  if (!any) SDL_Delay(4);
}

std::string SdlFrontend::audio_summary() const {
  if (!audio_blocks_) return {};
  const AudioRing::Stats a = audio_ring_.stats();
  char b[160];
  std::snprintf(b, sizeof b, "[audio] window device: %u blocks, %u gaps (%.0f ms of silence), %.0f ms dropped", audio_blocks_.load(), a.gaps,
                static_cast<double>(a.missing) / 48.0, static_cast<double>(a.dropped) / 48.0);
  return b;
}

void SdlFrontend::shutdown() {
  if (audio_dev_) {
    SDL_CloseAudioDevice(audio_dev_);
    audio_dev_ = 0;
    std::fprintf(stderr, "%s\n", audio_summary().c_str());
  }
  if (controller_) {
    SDL_GameControllerClose(static_cast<SDL_GameController*>(controller_));
    controller_ = nullptr;
    virtual_ = nullptr;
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
