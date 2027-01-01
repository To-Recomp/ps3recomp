// sys_io (cellPad, cellKb, cellMouse) and cellAudio (ports, mixer thread).
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

#include "libs.hpp"
#include "ps3rt/profile.hpp"

namespace ps3rt {

namespace {

Runtime& RT() { return Runtime::get(); }
Runtime::Libs& L() { return *Runtime::get().libs; }

// ---- cellPad ----

constexpr u32 CELL_PAD_ERROR_INVALID_PARAMETER = 0x80121102, CELL_PAD_ERROR_ALREADY_INITIALIZED = 0x80121103,
              CELL_PAD_ERROR_UNINITIALIZED = 0x80121104, CELL_PAD_ERROR_NO_DEVICE = 0x80121107;
constexpr u32 kMaxPorts = 7;

u64 cellPadInit(Args& a) {
  auto& p = L().pad;
  std::lock_guard<std::mutex> lk(p.m);
  if (p.initialised) return R(CELL_PAD_ERROR_ALREADY_INITIALIZED);
  const u32 max = a.u32_(0);
  if (max == 0 || max > kMaxPorts) return R(CELL_PAD_ERROR_INVALID_PARAMETER);
  p.initialised = true;
  p.max_connect = max;
  return R(CELL_OK);
}

u64 cellPadEnd(Args&) {
  auto& p = L().pad;
  std::lock_guard<std::mutex> lk(p.m);
  if (!p.initialised) return R(CELL_PAD_ERROR_UNINITIALIZED);
  p.initialised = false;
  return R(CELL_OK);
}

u64 cellPadClearBuf(Args& a) {
  auto& p = L().pad;
  std::lock_guard<std::mutex> lk(p.m);
  if (!p.initialised) return R(CELL_PAD_ERROR_UNINITIALIZED);
  if (a.u32_(0) >= p.max_connect) return R(CELL_PAD_ERROR_INVALID_PARAMETER);
  return R(CELL_OK);
}

u64 cellPadGetData(Args& a) {
  // (port, CellPadData*) { s32 len; u16 button[64] }: button[2] digital1, [3] digital2, [4..7] right x/y, left x/y
  auto& p = L().pad;
  std::lock_guard<std::mutex> lk(p.m);
  if (!p.initialised) return R(CELL_PAD_ERROR_UNINITIALIZED);
  const u32 port = a.u32_(0);
  if (port >= p.max_connect || !a.ptr(1)) return R(CELL_PAD_ERROR_INVALID_PARAMETER);
  if (!a.mem.is_mapped(a.ptr(1), 132)) return R(CELL_EFAULT);
  PadState s = p.pad[port];
  // Scripted input (Config::pad_script) is ORed on top of the real state; a stick event overrides the left stick while it is active.
  {
    const double t = Runtime::get().cfg.pad_clock_flips ? static_cast<double>(Runtime::get().flips.load(std::memory_order_relaxed)) / 60.0
                                                         : std::chrono::duration<double>(std::chrono::steady_clock::now() - Runtime::get().started).count();
    // route inputs go straight in, unless the front end plays them on its virtual controller (they are then part of the pad state)
    const bool direct = !Runtime::get().script_through_frontend.load(std::memory_order_relaxed);
    const u32 sb = direct ? Runtime::get().script_buttons.load(std::memory_order_relaxed) : 0;
    const s32 ss = direct ? Runtime::get().script_stick.load(std::memory_order_relaxed) : -1;
    s.digital1 |= sb & 0xFF;
    s.digital2 |= (sb >> 8) & 0xFF;
    if (ss >= 0) {
      s.left_x = ss & 0xFF;
      s.left_y = (ss >> 8) & 0xFF;
    }
    const s32 rs = direct ? Runtime::get().script_rstick.load(std::memory_order_relaxed) : -1;
    if (rs >= 0) {
      s.right_x = rs & 0xFF;
      s.right_y = (rs >> 8) & 0xFF;
    }
    for (const auto& e : Runtime::get().cfg.pad_script) {
      if (t < e.start || t >= e.start + e.hold) continue;
      if (e.stick) {
        s.left_x = e.lx;
        s.left_y = e.ly;
      } else {
        s.digital1 |= e.digital1;
        s.digital2 |= e.digital2;
      }
    }
  }
  a.mem.fill(a.ptr(1), 0, 132);
  if (!s.connected) {
    a.mem.w32(a.ptr(1), 0);
    return R(CELL_OK);
  }
  // len follows the port setting like the real library: 8 words (digital + sticks), +12 pressure values, +4 sensor values
  const u32 len = 8 + ((p.setting[port] & 1) ? 12 : 0) + ((p.setting[port] & 2) ? 4 : 0);
  a.mem.w32(a.ptr(1), len);
  const ea_t b = a.ptr(1) + 4;
  a.mem.w16(b + 2 * 2, s.digital1);
  a.mem.w16(b + 3 * 2, s.digital2);
  a.mem.w16(b + 4 * 2, s.right_x);
  a.mem.w16(b + 5 * 2, s.right_y);
  a.mem.w16(b + 6 * 2, s.left_x);
  a.mem.w16(b + 7 * 2, s.left_y);
  if (p.setting[port] & 1) {
    // pressure: RIGHT LEFT UP DOWN TRIANGLE CIRCLE CROSS SQUARE L1 R1 L2 R2 (0..255)
    const u8 d1 = static_cast<u8>(s.digital1), d2 = static_cast<u8>(s.digital2);
    const u16 pr[12] = {u16(d1 & 0x20 ? 0xFF : 0), u16(d1 & 0x80 ? 0xFF : 0), u16(d1 & 0x10 ? 0xFF : 0), u16(d1 & 0x40 ? 0xFF : 0),
                        u16(d2 & 0x10 ? 0xFF : 0), u16(d2 & 0x20 ? 0xFF : 0), u16(d2 & 0x40 ? 0xFF : 0), u16(d2 & 0x80 ? 0xFF : 0),
                        u16(d2 & 0x04 ? 0xFF : 0), u16(d2 & 0x08 ? 0xFF : 0), u16(d2 & 0x01 ? 0xFF : 0), u16(d2 & 0x02 ? 0xFF : 0)};
    for (int i = 0; i < 12; ++i) a.mem.w16(b + (8 + i) * 2, pr[i]);
  }
  if (p.setting[port] & 2) {  // sensors at rest: X 512, Y 512, Z 512 (+gravity), gyro 512
    for (int i = 0; i < 4; ++i) a.mem.w16(b + (((p.setting[port] & 1) ? 20 : 8) + i) * 2, 512);
  }
  return R(CELL_OK);
}

u64 pad_info(Args& a, bool info2) {
  auto& p = L().pad;
  std::lock_guard<std::mutex> lk(p.m);
  if (!p.initialised) return R(CELL_PAD_ERROR_UNINITIALIZED);
  const ea_t d = a.ptr(0);
  const u32 size = info2 ? 12 + 4 * 7 * 4 : 12 + 4 * 7 + 4 * 7 + 4 * 7 + 4 * 7;
  if (!d || !a.mem.is_mapped(d, size)) return R(CELL_EFAULT);
  a.mem.fill(d, 0, size);
  u32 now = 0;
  const ea_t status = d + 12, setting = status + 4 * 7, caps = setting + 4 * 7, type = caps + 4 * 7;
  for (u32 i = 0; i < p.max_connect; ++i) {
    if (!p.pad[i].connected) continue;
    ++now;
    a.mem.w32(status + 4 * i, 1);   // CELL_PAD_STATUS_CONNECTED
    a.mem.w32(caps + 4 * i, 0x1B);  // PS3 conformity | pressure | sensor | actuator... without sensor: 0x1B
    a.mem.w32(type + 4 * i, 0);     // standard pad
  }
  a.mem.w32(d, p.max_connect);
  a.mem.w32(d + 4, now);
  a.mem.w32(d + 8, 0);
  return R(CELL_OK);
}
u64 cellPadGetInfo2(Args& a) { return pad_info(a, true); }
u64 cellPadGetInfo(Args& a) { return pad_info(a, false); }

u64 cellPadSetActDirect(Args& a) {
  auto& p = L().pad;
  std::lock_guard<std::mutex> lk(p.m);
  if (!p.initialised) return R(CELL_PAD_ERROR_UNINITIALIZED);
  // (port, CellPadActParam*) { u8 motor[2]; u8 reserved[6] }: motor 0 is the small one (on / off), motor 1 the large one (0..255)
  const u32 port = a.u32_(0);
  if (port >= p.max_connect || !a.ptr(1)) return R(CELL_PAD_ERROR_INVALID_PARAMETER);
  if (!a.mem.is_mapped(a.ptr(1), 8)) return R(CELL_EFAULT);
  p.rumble[port] = {a.mem.r8(a.ptr(1)), a.mem.r8(a.ptr(1) + 1)};
  return R(CELL_OK);
}
u64 cellPadSetPortSetting(Args& a) {
  auto& p = L().pad;
  std::lock_guard<std::mutex> lk(p.m);
  if (!p.initialised) return R(CELL_PAD_ERROR_UNINITIALIZED);
  if (a.u32_(0) >= p.max_connect) return R(CELL_PAD_ERROR_INVALID_PARAMETER);
  p.setting[a.u32_(0)] = a.u32_(1);
  return R(CELL_OK);
}

// ---- keyboard and mouse: no device ----

u64 ret_ok(Args&) { return R(CELL_OK); }
u64 cellKbGetInfo(Args& a) {
  // (CellKbInfo*) { u32 max_connect; u32 now_connect; u32 info; u8 status[127] }
  if (a.ptr(0) && a.mem.is_mapped(a.ptr(0), 12)) {
    a.mem.fill(a.ptr(0), 0, 12 + 127);
    a.mem.w32(a.ptr(0), 127);
  }
  return R(CELL_OK);
}
u64 cellKbGetData(Args& a) {
  if (a.ptr(1) && a.mem.is_mapped(a.ptr(1), 8)) a.mem.fill(a.ptr(1), 0, 8);  // no key
  return R(CELL_OK);
}
u64 cellMouseGetInfo(Args& a) {
  if (a.ptr(0) && a.mem.is_mapped(a.ptr(0), 12)) {
    a.mem.fill(a.ptr(0), 0, 12 + 127 + 4 * 127);
    a.mem.w32(a.ptr(0), 127);
  }
  return R(CELL_OK);
}
u64 cellMouseGetData(Args& a) {
  if (a.ptr(1) && a.mem.is_mapped(a.ptr(1), 8)) a.mem.fill(a.ptr(1), 0, 8);
  return R(CELL_OK);
}

// ---- cellAudio ----

constexpr u32 CELL_AUDIO_ERROR_ALREADY_INIT = 0x80310701, CELL_AUDIO_ERROR_NOT_INIT = 0x80310703, CELL_AUDIO_ERROR_PARAM = 0x80310704,
              CELL_AUDIO_ERROR_PORT_FULL = 0x80310705, CELL_AUDIO_ERROR_PORT_ALREADY_RUN = 0x80310706,
              CELL_AUDIO_ERROR_PORT_NOT_OPEN = 0x80310707, CELL_AUDIO_ERROR_PORT_NOT_RUN = 0x80310708;
constexpr u32 kBlockFrames = 256;

void mixer_main() {
  set_thread_name("audio");
  Runtime::Libs::Audio& au = L().audio;
  Memory& m = RT().mem;
  auto next = std::chrono::steady_clock::now();
  std::vector<float> out(kBlockFrames * 2);
  while (!au.stop) {
    next += std::chrono::nanoseconds(1000000000ll * kBlockFrames / 48000);
    std::this_thread::sleep_until(next);
    std::fill(out.begin(), out.end(), 0.0f);
    bool any = false;
    {
      std::lock_guard<std::mutex> lk(au.m);
      for (auto& p : au.ports) {
        if (!p.open || !p.running) continue;
        any = true;
        const u32 blk = static_cast<u32>(p.position % p.blocks);
        const ea_t base = p.buffer + blk * kBlockFrames * p.channels * 4;
        for (u32 f = 0; f < kBlockFrames; ++f) {
          float c[8] = {};
          for (u32 ch = 0; ch < p.channels; ++ch) {
            const u32 bits = m.r32(base + (f * p.channels + ch) * 4);
            std::memcpy(&c[ch], &bits, 4);
          }
          float l, r;
          if (p.channels == 2) {
            l = c[0]; r = c[1];
          } else {  // L R C LFE Ls Rs (Lb Rb) -> stereo
            l = c[0] + 0.707f * c[2] + 0.707f * c[4] + (p.channels == 8 ? 0.707f * c[6] : 0.0f);
            r = c[1] + 0.707f * c[2] + 0.707f * c[5] + (p.channels == 8 ? 0.707f * c[7] : 0.0f);
          }
          out[f * 2] += l * p.level;
          out[f * 2 + 1] += r * p.level;
        }
        if (p.touched[blk]) {  // data added with cellAudioAddData is consumed
          m.fill(base, 0, kBlockFrames * p.channels * 4);
          p.touched[blk] = false;
        }
        ++p.position;
        m.w64(p.read_index, p.position % p.blocks);
      }
    }
    std::vector<u64> keys;
    {
      std::lock_guard<std::mutex> lk(au.m);
      keys = au.notify_keys;
    }
    for (u64 key : keys)
      if (auto q = RT().kernel.queue_by_key(key)) {
        KEvent e;
        e.source = 0;
        q->send(e);  // a full queue drops the tick, as the console does when the game is late
      }
    if (any) {
      for (float& v : out) v = std::max(-1.0f, std::min(1.0f, v));
      AudioSink sink, tap;
      {
        std::lock_guard<std::mutex> lk(au.m);
        sink = au.sink;
        tap = au.tap;
      }
      if (tap) tap(out.data(), kBlockFrames);
      if (sink) sink(out.data(), kBlockFrames);
    }
  }
}

u64 cellAudioInit(Args&) {
  Runtime::Libs::Audio& au = L().audio;
  std::lock_guard<std::mutex> lk(au.m);
  if (au.initialised) return R(CELL_AUDIO_ERROR_ALREADY_INIT);
  au.initialised = true;
  au.stop = false;
  au.mixer = std::thread(mixer_main);
  return R(CELL_OK);
}

u64 cellAudioQuit(Args&) {
  Runtime::Libs::Audio& au = L().audio;
  {
    std::lock_guard<std::mutex> lk(au.m);
    if (!au.initialised) return R(CELL_AUDIO_ERROR_NOT_INIT);
    au.initialised = false;
    au.notify_keys.clear();
  }
  au.stop = true;
  if (au.mixer.joinable()) au.mixer.join();
  std::lock_guard<std::mutex> lk(au.m);
  for (auto& p : au.ports) {
    if (p.open) L().libc.heap.free(p.buffer);
    p = Runtime::Libs::AudioPort();
  }
  return R(CELL_OK);
}

u64 cellAudioPortOpen(Args& a) {
  // (CellAudioPortParam* {u64 nChannel; u64 nBlock; u64 attr; f32 level}, u32* portNum)
  Runtime::Libs::Audio& au = L().audio;
  if (!a.ptr(0) || !a.ptr(1) || !a.mem.is_mapped(a.ptr(0), 28) || !a.mem.is_mapped(a.ptr(1), 4)) return R(CELL_AUDIO_ERROR_PARAM);
  const u64 ch = a.mem.r64(a.ptr(0)), blocks = a.mem.r64(a.ptr(0) + 8);
  const u32 level_bits = a.mem.r32(a.ptr(0) + 24);
  if ((ch != 2 && ch != 8) || (blocks != 2 && blocks != 4 && blocks != 8 && blocks != 16 && blocks != 32)) return R(CELL_AUDIO_ERROR_PARAM);
  std::lock_guard<std::mutex> lk(au.m);
  if (!au.initialised) return R(CELL_AUDIO_ERROR_NOT_INIT);
  for (u32 i = 0; i < 8; ++i) {
    auto& p = au.ports[i];
    if (p.open) continue;
    const u32 size = static_cast<u32>(ch * blocks * kBlockFrames * 4);
    p.buffer = L().libc.heap.alloc(size + 16, 0x1000);
    p.read_index = L().libc.heap.alloc(0x10, 0x10);
    if (!p.buffer || !p.read_index) fatal("cellAudioPortOpen: out of guest memory");
    a.mem.fill(p.buffer, 0, size);
    a.mem.w64(p.read_index, 0);
    p.open = true;
    p.running = false;
    p.channels = static_cast<u32>(ch);
    p.blocks = static_cast<u32>(blocks);
    p.status = 1;  // READY
    p.position = 0;
    p.touched.assign(p.blocks, false);
    std::memcpy(&p.level, &level_bits, 4);
    if (!(p.level >= 0.0f)) p.level = 1.0f;
    a.mem.w32(a.ptr(1), i);
    return R(CELL_OK);
  }
  return R(CELL_AUDIO_ERROR_PORT_FULL);
}

u64 cellAudioGetPortConfig(Args& a) {
  // (portNum, CellAudioPortConfig*)
  Runtime::Libs::Audio& au = L().audio;
  const u32 n = a.u32_(0);
  if (n >= 8 || !a.ptr(1) || !a.mem.is_mapped(a.ptr(1), 32)) return R(CELL_AUDIO_ERROR_PARAM);
  std::lock_guard<std::mutex> lk(au.m);
  if (!au.initialised) return R(CELL_AUDIO_ERROR_NOT_INIT);
  auto& p = au.ports[n];
  a.mem.fill(a.ptr(1), 0, 32);
  if (!p.open) {
    a.mem.w32(a.ptr(1) + 4, 0x1010);  // CLOSE
    return R(CELL_OK);
  }
  a.mem.w32(a.ptr(1), p.read_index);
  a.mem.w32(a.ptr(1) + 4, p.running ? 2 : 1);
  a.mem.w64(a.ptr(1) + 8, p.channels);
  a.mem.w64(a.ptr(1) + 16, p.blocks);
  a.mem.w32(a.ptr(1) + 24, p.channels * p.blocks * kBlockFrames * 4);
  a.mem.w32(a.ptr(1) + 28, p.buffer);
  return R(CELL_OK);
}

u64 cellAudioSetNotifyEventQueue(Args& a) {
  Runtime::Libs::Audio& au = L().audio;
  std::lock_guard<std::mutex> lk(au.m);
  if (!au.initialised) return R(CELL_AUDIO_ERROR_NOT_INIT);
  if (std::find(au.notify_keys.begin(), au.notify_keys.end(), a.u64_(0)) == au.notify_keys.end()) au.notify_keys.push_back(a.u64_(0));
  return R(CELL_OK);
}

u64 cellAudioRemoveNotifyEventQueue(Args& a) {
  Runtime::Libs::Audio& au = L().audio;
  std::lock_guard<std::mutex> lk(au.m);
  if (!au.initialised) return R(CELL_AUDIO_ERROR_NOT_INIT);
  auto it = std::find(au.notify_keys.begin(), au.notify_keys.end(), a.u64_(0));
  if (it == au.notify_keys.end()) return R(CELL_AUDIO_ERROR_PARAM);
  au.notify_keys.erase(it);
  return R(CELL_OK);
}

u64 cellAudioSetPortLevel(Args& a) {
  Runtime::Libs::Audio& au = L().audio;
  const u32 n = a.u32_(0);
  if (n >= 8) return R(CELL_AUDIO_ERROR_PARAM);
  std::lock_guard<std::mutex> lk(au.m);
  if (!au.initialised) return R(CELL_AUDIO_ERROR_NOT_INIT);
  if (!au.ports[n].open) return R(CELL_AUDIO_ERROR_PORT_NOT_OPEN);
  const float level = static_cast<float>(a.f(0));
  if (!(level >= 0.0f)) return R(CELL_AUDIO_ERROR_PARAM);
  au.ports[n].level = level;
  return R(CELL_OK);
}

u64 cellAudioPortStart(Args& a) {
  Runtime::Libs::Audio& au = L().audio;
  const u32 n = a.u32_(0);
  if (n >= 8) return R(CELL_AUDIO_ERROR_PARAM);
  std::lock_guard<std::mutex> lk(au.m);
  if (!au.initialised) return R(CELL_AUDIO_ERROR_NOT_INIT);
  auto& p = au.ports[n];
  if (!p.open) return R(CELL_AUDIO_ERROR_PORT_NOT_OPEN);
  if (p.running) return R(CELL_AUDIO_ERROR_PORT_ALREADY_RUN);
  p.running = true;
  return R(CELL_OK);
}

u64 cellAudioPortStop(Args& a) {
  Runtime::Libs::Audio& au = L().audio;
  const u32 n = a.u32_(0);
  if (n >= 8) return R(CELL_AUDIO_ERROR_PARAM);
  std::lock_guard<std::mutex> lk(au.m);
  if (!au.initialised) return R(CELL_AUDIO_ERROR_NOT_INIT);
  auto& p = au.ports[n];
  if (!p.open) return R(CELL_AUDIO_ERROR_PORT_NOT_OPEN);
  if (!p.running) return R(CELL_AUDIO_ERROR_PORT_NOT_RUN);
  p.running = false;
  return R(CELL_OK);
}

u64 cellAudioPortClose(Args& a) {
  Runtime::Libs::Audio& au = L().audio;
  const u32 n = a.u32_(0);
  if (n >= 8) return R(CELL_AUDIO_ERROR_PARAM);
  std::lock_guard<std::mutex> lk(au.m);
  if (!au.initialised) return R(CELL_AUDIO_ERROR_NOT_INIT);
  auto& p = au.ports[n];
  if (!p.open) return R(CELL_AUDIO_ERROR_PORT_NOT_OPEN);
  L().libc.heap.free(p.buffer);
  L().libc.heap.free(p.read_index);
  p = Runtime::Libs::AudioPort();
  return R(CELL_OK);
}

u64 cellAudioAddData(Args& a) {
  // (portNum, const float* src, u32 samples (multiple of 256), float volume): added to the block after the one being played
  Runtime::Libs::Audio& au = L().audio;
  const u32 n = a.u32_(0), samples = a.u32_(2);
  if (n >= 8 || !a.ptr(1) || samples == 0 || samples % kBlockFrames) return R(CELL_AUDIO_ERROR_PARAM);
  const float vol = static_cast<float>(a.ctx.f[1].f64);  // the volume is the first floating point argument
  std::lock_guard<std::mutex> lk(au.m);
  if (!au.initialised) return R(CELL_AUDIO_ERROR_NOT_INIT);
  auto& p = au.ports[n];
  if (!p.open) return R(CELL_AUDIO_ERROR_PORT_NOT_OPEN);
  const u32 blocks_in = samples / kBlockFrames;
  const u32 per_block = kBlockFrames * p.channels;
  for (u32 b = 0; b < blocks_in; ++b) {
    const u32 blk = static_cast<u32>((p.position + 1 + b) % p.blocks);
    const ea_t dst = p.buffer + blk * per_block * 4;
    for (u32 i = 0; i < per_block; ++i) {
      const u32 sb = a.mem.r32(a.ptr(1) + (b * per_block + i) * 4), db = a.mem.r32(dst + i * 4);
      float s, d;
      std::memcpy(&s, &sb, 4);
      std::memcpy(&d, &db, 4);
      d += s * vol;
      u32 out;
      std::memcpy(&out, &d, 4);
      a.mem.w32(dst + i * 4, out);
    }
    p.touched[blk] = true;
  }
  return R(CELL_OK);
}

}  // namespace

Runtime::Libs::~Libs() {
  audio.stop = true;
  if (audio.mixer.joinable()) audio.mixer.join();
}

void frontend_set_pad(Runtime& r, int port, const PadState& s) {
  if (port < 0 || port >= 7) return;
  std::lock_guard<std::mutex> lk(r.libs->pad.m);
  r.libs->pad.pad[port] = s;
}

PadRumble frontend_get_rumble(Runtime& r, int port) {
  if (port < 0 || port >= 7) return {};
  std::lock_guard<std::mutex> lk(r.libs->pad.m);
  return r.libs->pad.rumble[port];
}

void frontend_set_audio_sink(Runtime& r, AudioSink sink) {
  std::lock_guard<std::mutex> lk(r.libs->audio.m);
  r.libs->audio.sink = std::move(sink);
}

void frontend_set_audio_tap(Runtime& r, AudioSink tap) {
  std::lock_guard<std::mutex> lk(r.libs->audio.m);
  r.libs->audio.tap = std::move(tap);
}

void register_lib_io(Runtime& r) {
  Hle& h = r.hle;
  const char* IO = "sys_io";
  HLE_ADD(h, IO, cellPadInit);
  HLE_ADD(h, IO, cellPadEnd);
  HLE_ADD(h, IO, cellPadClearBuf);
  HLE_ADD(h, IO, cellPadGetData);
  HLE_ADD(h, IO, cellPadGetInfo);
  HLE_ADD(h, IO, cellPadGetInfo2);
  HLE_ADD(h, IO, cellPadSetActDirect);
  HLE_ADD(h, IO, cellPadSetPortSetting);
  h.add(IO, "cellKbInit", hle_thunk<ret_ok>);
  h.add(IO, "cellKbEnd", hle_thunk<ret_ok>);
  h.add(IO, "cellKbClearBuf", hle_thunk<ret_ok>);
  HLE_ADD(h, IO, cellKbGetInfo);
  HLE_ADD(h, IO, cellKbGetData);
  h.add(IO, "cellMouseInit", hle_thunk<ret_ok>);
  h.add(IO, "cellMouseEnd", hle_thunk<ret_ok>);
  h.add(IO, "cellMouseClearBuf", hle_thunk<ret_ok>);
  HLE_ADD(h, IO, cellMouseGetInfo);
  HLE_ADD(h, IO, cellMouseGetData);
  const char* AU = "cellAudio";
  HLE_ADD(h, AU, cellAudioInit);
  HLE_ADD(h, AU, cellAudioQuit);
  HLE_ADD(h, AU, cellAudioPortOpen);
  HLE_ADD(h, AU, cellAudioGetPortConfig);
  HLE_ADD(h, AU, cellAudioPortStart);
  HLE_ADD(h, AU, cellAudioSetNotifyEventQueue);
  HLE_ADD(h, AU, cellAudioRemoveNotifyEventQueue);
  HLE_ADD(h, AU, cellAudioSetPortLevel);
  HLE_ADD(h, AU, cellAudioPortStop);
  HLE_ADD(h, AU, cellAudioPortClose);
  HLE_ADD(h, AU, cellAudioAddData);
}

}  // namespace ps3rt
