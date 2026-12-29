// State of the HLE libraries owned by the Runtime (Runtime::Libs).
#pragma once
#include <atomic>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <thread>
#include <string>
#include <vector>

#include "internal.hpp"
#include "ps3rt/runtime.hpp"
#include "ps3rt/frontend.hpp"
#include "ps3rt/nid.hpp"
#include "ps3rt/sfo.hpp"

namespace ps3rt {

// malloc family backed by the guest libc heap region.
class GuestHeap {
 public:
  void init(ea_t base, u32 size) { ra_.reset(base, size); }
  ea_t alloc(u32 size, u32 align = 16) { return ra_.alloc(size, align < 16 ? 16 : align); }
  u32 free(ea_t p) { return ra_.free(p); }
  u32 size_of(ea_t p) const { return ra_.block_size(p); }
  u32 free_bytes() const { return ra_.free_bytes(); }

 private:
  RangeAllocator ra_;
};

struct SysutilCallbackSlot {
  ea_t func = 0;  // function descriptor
  ea_t arg = 0;
};
// Work executed on the guest thread that calls cellSysutilCheckCallback: either a sysutil event delivered to every registered
// slot, or a direct callback (cellMsgDialog, ...).
struct SysutilPending {
  bool slot_event = true;
  u64 status = 0, param = 0;  // slot_event
  ea_t func = 0;              // direct: descriptor
  u64 a0 = 0, a1 = 0, a2 = 0, a3 = 0, a4 = 0;
};


struct Runtime::Libs {
  // sys_libc
  struct Libc {
    GuestHeap heap;
    std::mutex m;
    u64 rand_state = 1;
  } libc;

  // sysPrxForUser
  struct SysPrx {
    std::mutex m;
    ea_t tls_image = 0;
    u32 tls_filesz = 0, tls_memsz = 0;
    bool tls_ready = false;
    std::vector<ea_t> atexit_funcs;
  } sysprx;
  ea_t main_tls = 0;

  // cellSysutil
  struct Sysutil {
    std::mutex m;
    SysutilCallbackSlot slots[4];
    std::deque<SysutilPending> pending;
    u32 vblank = 0;
    bool exit_requested = false;
  } sysutil;

  struct Video {
    u32 resolution_id = 2;  // 720
    u32 aspect = 2;
    u32 pitch = 0;
  } video;
  std::mutex sysmodule_m;
  std::vector<bool> sysmodule_loaded = std::vector<bool>(0x100, false);

  // cellGame / PARAM.SFO
  struct Game {
    Sfo sfo;
    bool have_sfo = false;
    std::string content_dir;  // /dev_bdvd/PS3_GAME or the hdd0 game dir
    std::string usrdir;
    std::mutex m;
    int mode = 0;               // 0 none, 1 disc game, 2 hdd game, 3 game data
    std::string dir;            // directory name below /dev_hdd0/game for modes 2 and 3
    bool can_create = false;    // DataCheck on a game data that does not exist yet
    bool created = false;       // cellGameCreateGameData made the directory
    Sfo perm_sfo;               // PARAM.SFO of the checked content
  } game;

  // cellGcmSys
  struct Gcm {
    std::mutex m;
    bool initialised = false;
    ea_t context = 0, ctrl = 0, cmd_base = 0, io_base = 0;
    u32 cmd_size = 0, io_size = 0, local_size = 0;
    ea_t config_ea = 0;
    ea_t flip_handler = 0, vblank_handler = 0;
    u32 display_w[8] = {}, display_h[8] = {};
    std::vector<std::pair<u32, std::pair<ea_t, u32>>> io_maps;  // offset -> (ea,size)
    u32 next_io_offset = 0;
    ea_t label_area = 0;
    ea_t tiles = 0;
    std::atomic<u32> flip_status{0};
    std::atomic<u64> vblank_count{0};
    GpuTile tile[15];
    GpuRegion rg[8];
  } gcm;

  // cellPad
  struct Pad {
    std::mutex m;
    bool initialised = false;
    PadState pad[7];
    PadRumble rumble[7];  // cellPadSetActDirect
    u32 max_connect = 0;
    u32 setting[7] = {};  // cellPadSetPortSetting flags: 1 = pressure values, 2 = sensor values
  } pad;

  // cellAudio
  struct AudioPort {
    bool open = false, running = false;
    u32 channels = 0, blocks = 0;
    ea_t buffer = 0, read_index = 0;  // guest addresses
    u32 status = 0x1010;
    float level = 1.0f;
    u64 position = 0;                 // blocks played
    std::vector<bool> touched;        // blocks written through cellAudioAddData (cleared once played)
  };
  struct Audio {
    std::mutex m;
    bool initialised = false;
    AudioPort ports[8];
    std::vector<u64> notify_keys;  // cellAudioSetNotifyEventQueue: queues that get one event per mixed block
    AudioSink sink;
    AudioSink tap;  // sees every mixed block too, with or without a sink (--audio-wav)
    std::thread mixer;
    std::atomic<bool> stop{false};
  } audio;

  // cellSaveData
  struct SaveData {
    std::mutex m;
  } savedata;

  // sceNpTrophy: unlock state per context (persisted under /dev_hdd0/home/00000001/trophy/<commid>/ps3rt_unlock.bin)
  struct Trophy {
    std::mutex m;
    bool initialised = false;
    u32 next_id = 1;
    std::map<u32, std::string> contexts;       // context id -> community id string
    std::map<std::string, std::vector<u32>> flags;  // community id -> 128 bit flag array (4 words)
    std::vector<u32> handles;
  } trophy;

  void game_init(Runtime& r);
  ~Libs();
};

// printf-style formatting of a guest format string. PS3 semantics: `long`, `size_t`, `ptrdiff_t` and pointers are 32 bit, `long long`
// 64 bit, `%s` of a null pointer prints "(null)", `%p` prints 0x followed by hex digits. Arguments come either from the PPC64
// parameter slots r3..r10 then the stack (`first_slot` = index of the first variadic slot, 0 = r3) or from a va_list (a pointer to
// consecutive 8-byte slots).
std::string guest_format_regs(Args& a, const std::string& fmt, int first_slot);
std::string guest_format_valist(Memory& mem, const std::string& fmt, ea_t va_list_ea);

// UTF conversions used by cellL10n and sys_libc.
std::string sjis_to_utf8(const std::string& s);

}  // namespace ps3rt

