// cellSysutil (callbacks, system parameters), cellSysmodule, cellVideoOut, cellAudioOut, cellMsgDialog, cellScreenShot.
#include <chrono>
#include <cstring>
#include <ctime>

#include "libs.hpp"
#include "watch.hpp"

namespace ps3rt {

// the region letter of the title id (BL<R>S, BC<R>S, NP<R>B...) says which console the title was sold for; a game checks it against its own region
s32 license_area_of(const std::string& title_id) {
  if (title_id.size() < 3) return 0;
  switch (title_id[2]) {
    case 'U': return 1;
    case 'E': return 2;
    case 'A': case 'H': return 3;
    case 'K': return 4;
    default: return 0;
  }
}

// A Japanese console boots in Japanese and confirms with circle; the other regions in English with cross. Only a known J title id selects Japan.
s32 Runtime::system_language() const { return cfg.language >= 0 ? cfg.language : (title_id_.size() >= 3 && title_id_[2] == 'J' ? 0 : 1); }
s32 Runtime::enter_button_assign() const { return cfg.enter_button >= 0 ? cfg.enter_button : (title_id_.size() >= 3 && title_id_[2] == 'J' ? 0 : 1); }

void sysutil_post_event(Runtime& r, u64 status, u64 param) {
  auto& s = r.libs->sysutil;
  std::lock_guard<std::mutex> lk(s.m);
  SysutilPending p;
  p.slot_event = true;
  p.status = status;
  p.param = param;
  s.pending.push_back(p);
}

namespace {

Runtime& RT() { return Runtime::get(); }
Runtime::Libs& L() { return *Runtime::get().libs; }

constexpr u32 CELL_SYSUTIL_ERROR_VALUE = 0x8002b102, CELL_SYSUTIL_ERROR_NUM = 0x8002b104;

// ---- cellSysutil ----

u64 cellSysutilRegisterCallback(Args& a) {
  // (s32 slot, func, userdata)
  const u32 slot = a.u32_(0);
  if (slot >= 4) return R(CELL_SYSUTIL_ERROR_VALUE);
  auto& s = L().sysutil;
  std::lock_guard<std::mutex> lk(s.m);
  s.slots[slot].func = a.ptr(1);
  s.slots[slot].arg = a.ptr(2);
  return R(CELL_OK);
}

u64 cellSysutilUnregisterCallback(Args& a) {
  const u32 slot = a.u32_(0);
  if (slot >= 4) return R(CELL_SYSUTIL_ERROR_VALUE);
  auto& s = L().sysutil;
  std::lock_guard<std::mutex> lk(s.m);
  s.slots[slot] = SysutilCallbackSlot();
  return R(CELL_OK);
}

u64 cellSysutilCheckCallback(Args& a) {
  auto& s = L().sysutil;
  for (;;) {
    SysutilPending p;
    SysutilCallbackSlot slots[4];
    {
      std::lock_guard<std::mutex> lk(s.m);
      if (s.pending.empty()) break;
      p = s.pending.front();
      s.pending.pop_front();
      std::memcpy(slots, s.slots, sizeof slots);
    }
    if (p.slot_event) {
      for (auto& sl : slots)
        if (sl.func) call_guest(a.ctx, sl.func, p.status, p.param, sl.arg);
    } else if (p.func) {
      call_guest(a.ctx, p.func, p.a0, p.a1, p.a2, p.a3, p.a4);
    }
  }
  return R(CELL_OK);
}

// The system music player (XMB background music) is never playing here: the game keeps its own music.
u64 cellSysutilEnableBgmPlayback(Args&) { return R(CELL_OK); }
u64 cellSysutilDisableBgmPlayback(Args&) { return R(CELL_OK); }
u64 cellSysutilGetBgmPlaybackStatus(Args& a) {
  // CellSysutilBgmPlaybackStatus { u8 playbackState (1 = stopped); u8 enabled (0); u8 contentId[16]; u8 fadeRatio; u8 padding[1] }
  if (!a.ptr(0) || !a.mem.is_mapped(a.ptr(0), 20)) return R(CELL_EFAULT);
  a.mem.fill(a.ptr(0), 0, 20);
  a.mem.w8(a.ptr(0), 1);
  return R(CELL_OK);
}

u64 cellSysutilGetSystemParamInt(Args& a) {
  // (int id, int* value)
  if (!a.ptr(1)) return R(CELL_SYSUTIL_ERROR_VALUE);
  Runtime& r = RT();
  s32 v;
  switch (a.u32_(0)) {
    case 0x0111: v = r.system_language(); break;                       // LANG
    case 0x0112: v = r.enter_button_assign(); break;              // ENTER_BUTTON_ASSIGN
    case 0x0114: v = 2; break;                                    // DATE_FORMAT: MMDDYYYY
    case 0x0115: v = 1; break;                                    // TIME_FORMAT: 24 h
    case 0x0116: {                                                // TIMEZONE: minutes east of UTC
      std::time_t t = std::time(nullptr);
      std::tm lt, gt;
#if defined(_WIN32)
      localtime_s(&lt, &t);
      gmtime_s(&gt, &t);
#else
      localtime_r(&t, &lt);
      gmtime_r(&t, &gt);
#endif
      lt.tm_isdst = 0;
      v = static_cast<s32>(std::difftime(std::mktime(&lt), std::mktime(&gt)) / 60);
      break;
    }
    case 0x0117: v = 0; break;                                    // SUMMERTIME
    case 0x0121: v = 0; break;                                    // GAME_PARENTAL_LEVEL: off
    case 0x0122: v = license_area_of(r.game_title_id()); break;   // LICENSE_AREA: from the title id
    case 0x0123: v = 0; break;                                    // PARENTAL_LEVEL0_RESTRICT
    case 0x0141: v = 0; break;                                    // CURRENT_USER_HAS_NP_ACCOUNT: not signed in
    case 0x0151: v = 0; break;                                    // CAMERA_PLFREQ
    case 0x0152: v = 1; break;                                    // PAD_RUMBLE: on
    case 0x0153: v = 0; break;                                    // KEYBOARD_TYPE
    case 0x0154: case 0x0155: v = 0; break;                       // entry methods
    case 0x0156: v = 1; break;                                    // PAD_AUTOOFF
    case 0x0157: v = 0; break;                                    // MAGNETOMETER
    default:
      log(LogLevel::Warn, "cellSysutilGetSystemParamInt: unknown id 0x%x", a.u32_(0));
      return R(CELL_SYSUTIL_ERROR_VALUE);
  }
  a.mem.w32(a.ptr(1), static_cast<u32>(v));
  return R(CELL_OK);
}

u64 cellSysutilGetSystemParamString(Args& a) {
  // (int id, char* buf, u32 bufsize)
  if (!a.ptr(1)) return R(CELL_SYSUTIL_ERROR_VALUE);
  std::string s;
  switch (a.u32_(0)) {
    case 0x0113: s = RT().cfg.nickname; break;       // NICKNAME (size 0x80)
    case 0x0131: s = RT().cfg.nickname; break;       // CURRENT_USERNAME (size 0x40)
    default: return R(CELL_SYSUTIL_ERROR_VALUE);
  }
  const u32 cap = a.u32_(2);
  if (cap == 0) return R(CELL_SYSUTIL_ERROR_VALUE);
  a.mem.fill(a.ptr(1), 0, cap);
  a.mem.write(a.ptr(1), s.data(), std::min<size_t>(s.size(), cap - 1));
  return R(CELL_OK);
}

// ---- cellSysmodule ----

u64 cellSysmoduleInitialize(Args&) { return R(CELL_OK); }
u64 cellSysmoduleFinalize(Args&) { return R(CELL_OK); }
u64 cellSysmoduleSetMemcontainer(Args&) { return R(CELL_OK); }
u64 cellSysmoduleLoadModule(Args& a) {
  // Every system library is part of the run-time; the call only records the module as loaded.
  const u32 id = a.u32_(0);
  std::lock_guard<std::mutex> lk(L().sysmodule_m);
  if (id < L().sysmodule_loaded.size()) L().sysmodule_loaded[id] = true;
  return R(CELL_OK);
}
u64 cellSysmoduleUnloadModule(Args& a) {
  const u32 id = a.u32_(0);
  std::lock_guard<std::mutex> lk(L().sysmodule_m);
  if (id < L().sysmodule_loaded.size()) L().sysmodule_loaded[id] = false;
  return R(CELL_OK);
}
u64 cellSysmoduleIsLoaded(Args& a) {
  const u32 id = a.u32_(0);
  std::lock_guard<std::mutex> lk(L().sysmodule_m);
  if (id < L().sysmodule_loaded.size() && L().sysmodule_loaded[id]) return R(CELL_OK);
  return R(0x80012002);  // CELL_SYSMODULE_ERROR_UNLOADED
}

// ---- cellVideoOut ----

struct Res { u32 id, w, h; };
const Res kRes[] = {{1, 1920, 1080}, {2, 1280, 720}, {4, 720, 480}, {5, 720, 576}, {0xa, 1600, 1080}, {0xb, 1440, 1080},
                    {0xc, 1280, 1080}, {0xd, 960, 1080}};
constexpr u32 CELL_VIDEO_OUT_ERROR_UNSUPPORTED_VIDEO_OUT = 0x8002b225, CELL_VIDEO_OUT_ERROR_ILLEGAL_PARAMETER = 0x8002b222,
              CELL_VIDEO_OUT_ERROR_DEVICE_NOT_FOUND = 0x8002b224;

const Res* find_res(u32 id) {
  for (auto& r : kRes)
    if (r.id == id) return &r;
  return nullptr;
}

u64 cellVideoOutGetResolution(Args& a) {
  const Res* r = find_res(a.u32_(0));
  if (!r || !a.ptr(1)) return R(CELL_VIDEO_OUT_ERROR_ILLEGAL_PARAMETER);
  a.mem.w16(a.ptr(1), static_cast<u16>(r->w));
  a.mem.w16(a.ptr(1) + 2, static_cast<u16>(r->h));
  return R(CELL_OK);
}

u64 cellVideoOutGetState(Args& a) {
  // (videoOut, deviceIndex, CellVideoOutState*)
  if (a.u32_(0) != 0) return R(CELL_VIDEO_OUT_ERROR_UNSUPPORTED_VIDEO_OUT);
  if (a.u32_(1) != 0) return R(CELL_VIDEO_OUT_ERROR_DEVICE_NOT_FOUND);
  const ea_t p = a.ptr(2);
  if (!a.mem.is_mapped(p, 16)) return R(CELL_EFAULT);
  a.mem.fill(p, 0, 16);
  a.mem.w8(p, 0);      // output state: enabled
  a.mem.w8(p + 1, 1);  // color space RGB
  a.mem.w8(p + 8, static_cast<u8>(L().video.resolution_id));
  a.mem.w8(p + 9, 1);  // progressive
  a.mem.w8(p + 10, 0);
  a.mem.w8(p + 11, static_cast<u8>(L().video.aspect));
  a.mem.w16(p + 14, 0x0004);  // 60 Hz
  return R(CELL_OK);
}

u64 cellVideoOutConfigure(Args& a) {
  // (videoOut, CellVideoOutConfiguration*, CellVideoOutOption*, waitForEvent)
  if (a.u32_(0) != 0) return R(CELL_VIDEO_OUT_ERROR_UNSUPPORTED_VIDEO_OUT);
  const ea_t c = a.ptr(1);
  if (!a.mem.is_mapped(c, 16)) return R(CELL_EFAULT);
  const u32 id = a.mem.r8(c);
  const Res* r = find_res(id);
  if (!r) return R(CELL_VIDEO_OUT_ERROR_ILLEGAL_PARAMETER);
  L().video.resolution_id = id;
  L().video.aspect = a.mem.r8(c + 2);
  L().video.pitch = a.mem.r32(c + 12);
  RT().cfg.video_width = r->w;
  RT().cfg.video_height = r->h;
  return R(CELL_OK);
}

u64 cellVideoOutGetConfiguration(Args& a) {
  if (a.u32_(0) != 0) return R(CELL_VIDEO_OUT_ERROR_UNSUPPORTED_VIDEO_OUT);
  const ea_t c = a.ptr(1);
  if (!a.mem.is_mapped(c, 16)) return R(CELL_EFAULT);
  a.mem.fill(c, 0, 16);
  a.mem.w8(c, static_cast<u8>(L().video.resolution_id));
  a.mem.w8(c + 1, 0);  // X8R8G8B8
  a.mem.w8(c + 2, static_cast<u8>(L().video.aspect));
  a.mem.w32(c + 12, L().video.pitch);
  return R(CELL_OK);
}

u64 cellVideoOutGetNumberOfDevice(Args& a) { return a.u32_(0) == 0 ? 1 : 0; }

u64 cellVideoOutGetResolutionAvailability(Args& a) {
  // (videoOut, resolutionId, aspect, option) -> 1 when available
  if (a.u32_(0) != 0) return 0;
  const u32 id = a.u32_(1);
  return id == 1 || id == 2 || id == 4 || id == 5 ? 1 : 0;
}

u64 cellVideoOutGetDeviceInfo(Args& a) {
  // (videoOut, deviceIndex, CellVideoOutDeviceInfo*)
  if (a.u32_(0) != 0) return R(CELL_VIDEO_OUT_ERROR_UNSUPPORTED_VIDEO_OUT);
  if (a.u32_(1) != 0) return R(CELL_VIDEO_OUT_ERROR_DEVICE_NOT_FOUND);
  const ea_t p = a.ptr(2);
  const u32 size = 0x20 + 8 * 32 + 164;  // header, 32 display modes, KSV list
  if (!a.mem.is_mapped(p, size)) return R(CELL_EFAULT);
  a.mem.fill(p, 0, size);
  a.mem.w8(p, 1);      // HDMI
  a.mem.w8(p + 1, 1);  // RGB
  a.mem.w16(p + 2, 0);
  a.mem.w8(p + 5, 1);  // state: available
  a.mem.w8(p + 6, 0);
  u32 n = 0;
  for (u32 id : {1u, 2u, 4u, 5u}) {
    const ea_t m = p + 0x20 + 8 * n++;
    a.mem.w8(m, static_cast<u8>(id));
    a.mem.w8(m + 1, 1);  // progressive
    a.mem.w8(m + 3, 2);  // 16:9
    a.mem.w16(m + 6, 0x0005);
  }
  a.mem.w8(p + 4, static_cast<u8>(n));
  return R(CELL_OK);
}

u64 cellVideoOutSetGamma(Args&) { return R(CELL_OK); }

// ---- cellAudioOut ----

u64 cellAudioOutGetState(Args& a) {
  // (audioOut, deviceIndex, CellAudioOutState*)
  if (a.u32_(0) != 0) return R(0x8002b240);  // CELL_AUDIO_OUT_ERROR_UNSUPPORTED_AUDIO_OUT
  const ea_t p = a.ptr(2);
  if (!a.mem.is_mapped(p, 20)) return R(CELL_EFAULT);
  a.mem.fill(p, 0, 20);
  a.mem.w8(p, 0);       // enabled
  a.mem.w8(p + 1, 0);   // LPCM
  a.mem.w32(p + 8, 0);  // no downmix
  a.mem.w8(p + 12, 0);  // sound mode: LPCM
  a.mem.w8(p + 13, 2);  // 2 channels
  a.mem.w8(p + 14, 4);  // 48 kHz
  a.mem.w32(p + 16, 1); // layout: 2ch
  return R(CELL_OK);
}

u64 cellAudioOutGetConfiguration(Args& a) {
  if (a.u32_(0) != 0) return R(0x8002b240);
  const ea_t p = a.ptr(1);
  if (!a.mem.is_mapped(p, 16)) return R(CELL_EFAULT);
  a.mem.fill(p, 0, 16);
  a.mem.w8(p, 2);  // channels
  a.mem.w8(p + 1, 0);
  return R(CELL_OK);
}

u64 cellAudioOutConfigure(Args& a) {
  // (audioOut, config*, option*, waitForEvent): only 2 channel LPCM is produced by the mixer
  if (a.u32_(0) != 0) return R(0x8002b240);
  const ea_t p = a.ptr(1);
  if (!a.mem.is_mapped(p, 16)) return R(CELL_EFAULT);
  const u32 ch = a.mem.r8(p), enc = a.mem.r8(p + 1);
  if (enc != 0 || (ch != 2 && ch != 0)) {
    log(LogLevel::Warn, "cellAudioOutConfigure: channels=%u encoder=%u requested, the host mixer outputs 2 channel LPCM", ch, enc);
    return R(0x8002b241);  // CELL_AUDIO_OUT_ERROR_ILLEGAL_CONFIGURATION
  }
  return R(CELL_OK);
}

u64 cellAudioOutGetSoundAvailability(Args& a) {
  // (audioOut, type, fs, option) -> number of channels available (2 for 48 kHz LPCM)
  if (a.u32_(0) != 0) return 0;
  return a.u32_(1) == 0 && (a.u32_(2) & 4) ? 2 : 0;
}

u64 cellAudioOutGetNumberOfDevice(Args& a) { return a.u32_(0) == 0 ? 1 : 0; }

// ---- cellMsgDialog (auto-confirmed) ----

struct MsgDlg {
  std::mutex m;
  bool open = false;
  ea_t cb = 0, user = 0;  // callback of a dialog without button: called when the game closes or aborts it, as the console does
};
MsgDlg g_dlg;

void queue_dialog_callback(Args& a, ea_t cb, ea_t user, s32 button) {
  if (!cb) return;
  auto& s = L().sysutil;
  std::lock_guard<std::mutex> lk(s.m);
  SysutilPending p;
  p.slot_event = false;
  p.func = cb;
  p.a0 = static_cast<u64>(static_cast<s64>(button));
  p.a1 = user;
  s.pending.push_back(p);
  (void)a;
}

u64 cellMsgDialogOpen2(Args& a) {
  // (u32 type, const char* msg, callback, userdata, extParam)
  const u32 type = a.u32_(0);
  const std::string msg = a.mem.read_cstr(a.ptr(1), 512);
  const u32 button_type = (type >> 4) & 7;
  const s32 button = button_type == 1 ? 1 /*YES*/ : button_type == 2 ? 1 /*OK*/ : -1 /*NONE*/;
  log(LogLevel::Info, "cellMsgDialogOpen2: \"%s\" -> auto %s\n%s", msg.c_str(), button_type == 1 ? "YES" : button_type == 2 ? "OK" : "(no button)",
      guest_backtrace(a.mem, &a.ctx).c_str());
  {
    std::lock_guard<std::mutex> lk(g_dlg.m);
    if (g_dlg.open) return R(0x8002b305);  // CELL_MSGDIALOG_ERROR_BUSY?? (not defined in the public header; dialog already open)
    g_dlg.open = button_type == 0;  // a dialog without button stays until closed
    // A progress dialog (the game installing its data) tells the game that it is gone only through this callback: the install thread of
    // Symphonia Chronicles waits for it before the title screen can start.
    g_dlg.cb = button_type == 0 && ((type >> 12) & 3) != 0 ? a.ptr(2) : 0;
    g_dlg.user = a.ptr(3);
  }
  if (button_type != 0) queue_dialog_callback(a, a.ptr(2), a.ptr(3), button);
  else if (((type >> 12) & 3) == 0) queue_dialog_callback(a, a.ptr(2), a.ptr(3), -1);
  return R(CELL_OK);
}

u64 cellMsgDialogOpenErrorCode(Args& a) {
  // (u32 errorCode, callback, userdata, extParam)
  log(LogLevel::Info, "cellMsgDialogOpenErrorCode: error 0x%08x shown -> auto OK", a.u32_(0));
  queue_dialog_callback(a, a.ptr(1), a.ptr(2), 1);
  return R(CELL_OK);
}

// Closing or aborting a progress dialog reports CELL_MSGDIALOG_BUTTON_NONE (-1) / CELL_MSGDIALOG_BUTTON_ESCAPE (3) to its callback.
void finish_dialog(Args& a, s32 button) {
  ea_t cb, user;
  {
    std::lock_guard<std::mutex> lk(g_dlg.m);
    g_dlg.open = false;
    cb = g_dlg.cb;
    user = g_dlg.user;
    g_dlg.cb = 0;
  }
  queue_dialog_callback(a, cb, user, button);
}

u64 cellMsgDialogClose(Args& a) {
  finish_dialog(a, -1);
  return R(CELL_OK);
}
u64 cellMsgDialogProgressBarInc(Args&) { return R(CELL_OK); }
u64 cellMsgDialogProgressBarSetMsg(Args&) { return R(CELL_OK); }
u64 cellMsgDialogAbort(Args& a) {
  finish_dialog(a, 3);
  return R(CELL_OK);
}

// ---- cellScreenShot ----
u64 cellScreenShotEnable(Args&) { return R(CELL_OK); }
u64 cellScreenShotDisable(Args&) { return R(CELL_OK); }
u64 cellScreenShotSetParameter(Args&) { return R(CELL_OK); }

}  // namespace

void register_lib_sysutil(Runtime& r) {
  Hle& h = r.hle;
  const char* S = "cellSysutil";
  HLE_ADD(h, S, cellSysutilRegisterCallback);
  HLE_ADD(h, S, cellSysutilUnregisterCallback);
  HLE_ADD(h, S, cellSysutilCheckCallback);
  HLE_ADD(h, S, cellSysutilGetSystemParamInt);
  HLE_ADD(h, S, cellSysutilGetSystemParamString);
  HLE_ADD(h, S, cellSysutilEnableBgmPlayback);
  HLE_ADD(h, S, cellSysutilDisableBgmPlayback);
  HLE_ADD(h, S, cellSysutilGetBgmPlaybackStatus);
  HLE_ADD(h, S, cellVideoOutGetResolution);
  HLE_ADD(h, S, cellVideoOutGetState);
  HLE_ADD(h, S, cellVideoOutConfigure);
  HLE_ADD(h, S, cellVideoOutGetConfiguration);
  HLE_ADD(h, S, cellVideoOutGetNumberOfDevice);
  HLE_ADD(h, S, cellVideoOutGetResolutionAvailability);
  HLE_ADD(h, S, cellVideoOutGetDeviceInfo);
  HLE_ADD(h, "cellSysutilAvconfExt", cellVideoOutSetGamma);
  HLE_ADD(h, S, cellAudioOutGetState);
  HLE_ADD(h, S, cellAudioOutGetConfiguration);
  HLE_ADD(h, S, cellAudioOutConfigure);
  HLE_ADD(h, S, cellAudioOutGetSoundAvailability);
  HLE_ADD(h, S, cellAudioOutGetNumberOfDevice);
  HLE_ADD(h, S, cellMsgDialogOpen2);
  HLE_ADD(h, S, cellMsgDialogOpenErrorCode);
  HLE_ADD(h, S, cellMsgDialogClose);
  HLE_ADD(h, S, cellMsgDialogAbort);
  HLE_ADD(h, S, cellMsgDialogProgressBarInc);
  HLE_ADD(h, S, cellMsgDialogProgressBarSetMsg);
  const char* M = "cellSysmodule";
  HLE_ADD(h, M, cellSysmoduleInitialize);
  HLE_ADD(h, M, cellSysmoduleFinalize);
  HLE_ADD(h, M, cellSysmoduleSetMemcontainer);
  HLE_ADD(h, M, cellSysmoduleLoadModule);
  HLE_ADD(h, M, cellSysmoduleUnloadModule);
  HLE_ADD(h, M, cellSysmoduleIsLoaded);
  const char* SS = "cellScreenShot";
  HLE_ADD(h, SS, cellScreenShotEnable);
  HLE_ADD(h, SS, cellScreenShotDisable);
  HLE_ADD(h, SS, cellScreenShotSetParameter);
}

}  // namespace ps3rt
