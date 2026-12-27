// Host front-end API: what a window / controller / audio backend (SDL or a test) calls into the run-time.
#pragma once
#include <functional>

#include "ps3rt/types.hpp"

namespace ps3rt {

class Runtime;

// Pad state in the guest's terms (cellPad button bits). digital1: SELECT 0x01 L3 0x02 R3 0x04 START 0x08 UP 0x10 RIGHT 0x20
// DOWN 0x40 LEFT 0x80; digital2: L2 0x01 R2 0x02 L1 0x04 R1 0x08 TRIANGLE 0x10 CIRCLE 0x20 CROSS 0x40 SQUARE 0x80.
// Analog sticks are 0..255, centre 128.
struct PadState {
  bool connected = true;
  u8 digital1 = 0, digital2 = 0;
  u8 right_x = 128, right_y = 128, left_x = 128, left_y = 128;
};
void frontend_set_pad(Runtime& r, int port, const PadState& s);

// The motors the game asked for with cellPadSetActDirect: `small` is off (0) or on, `large` is a strength 0..255. The front end reads
// them and drives the controller.
struct PadRumble {
  u8 small = 0, large = 0;
  bool operator==(const PadRumble& o) const { return small == o.small && large == o.large; }
};
PadRumble frontend_get_rumble(Runtime& r, int port);

// Mixed stereo float samples, 48 kHz interleaved, delivered from the mixer thread every 256 frames while a cellAudio port runs.
using AudioSink = std::function<void(const float* stereo, u32 frames)>;
void frontend_set_audio_sink(Runtime& r, AudioSink sink);
// A second consumer of the same blocks that works without a sink (headless runs, recordings); see audio_capture.hpp.
void frontend_set_audio_tap(Runtime& r, AudioSink tap);

// cellSysutil events (delivered to the registered callbacks by cellSysutilCheckCallback).
enum : u64 {
  SYSUTIL_REQUEST_EXITGAME = 0x0101,
  SYSUTIL_DRAWING_BEGIN = 0x0121,
  SYSUTIL_DRAWING_END = 0x0122,
  SYSUTIL_SYSTEM_MENU_OPEN = 0x0131,
  SYSUTIL_SYSTEM_MENU_CLOSE = 0x0132,
};
void sysutil_post_event(Runtime& r, u64 status, u64 param);

}  // namespace ps3rt
