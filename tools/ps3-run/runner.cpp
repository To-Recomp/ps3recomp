#include <sstream>
#include <fstream>
#include <map>
#include <algorithm>
#include "runner.hpp"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>

#include "ps3rec/elf.hpp"
#include "ps3rt/audio_capture.hpp"
#include "ps3rt/frontend.hpp"
#include "ps3rt/profile.hpp"
#include "ps3rt/route_script.hpp"
#include "ps3rt/runtime.hpp"
#include "png_writer.hpp"
#include "rsx_gpu.hpp"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <timeapi.h>
#endif

#if defined(PS3RT_SDL)
#include "sdl_frontend.hpp"
#include "sdl_gl_host.hpp"
#endif

namespace fs = std::filesystem;
using namespace ps3rt;

namespace {

void usage() {
  std::fprintf(stderr,
               "usage: ps3-run <PS3_GAME dir> [options]\n"
               "  --bdvd <dir>        directory that holds PS3_GAME (guest /dev_bdvd); default: the parent of <PS3_GAME dir>\n"
               "  --app-home <dir>    guest /app_home (default <PS3_GAME>/USRDIR)\n"
               "  --user-dir <dir>    host directory of /dev_hdd0, /dev_hdd1, /dev_flash (default: per-user data dir, or $PS3RT_USER_DIR)\n"
               "  --headless          no window, no audio device, no controller (the guest still gets a connected, idle pad)\n"
               "  --virtual-pad       with a window: the route's buttons and left stick are played on an SDL virtual game controller, read like a\n"
               "                      real one (test of the controller path); the vibration the game asks for is logged\n"
               "  --gpu rsx|null      rsx: OpenGL RSX (default; a window when the SDL front end is built in, offscreen with --headless)\n"
               "                      null: bring-up GPU, consumes the FIFO, completes flips at 60 Hz, draws nothing\n"
               "  --null-gpu          same as --gpu null\n"
               "  --screenshot S FILE after S seconds write the last presented frame to FILE (PNG; repeatable)\n"
               "  --bringup-skip-spurs  cellSpursInitialize/Finalize succeed without SPU (bring-up only; later SPURS calls still abort)\n"
               "  --log-hle           log every library function call\n"
               "  --press BTN SEC HOLD  hold a button from SEC seconds for HOLD seconds (CROSS CIRCLE SQUARE TRIANGLE START SELECT L1 L2 R1 R2 L3 R3 UP DOWN LEFT RIGHT; repeatable)\n"
               "  --pad-clock flips   --press/--stick times count guest flips (60 = one second) instead of wall time (robust on a loaded host)\n"
               "  --script FILE       route script: inputs, waits and screenshots that can follow what the screen shows (ps3rt/route_script.hpp)\n"
               "  --poke ADDR VAL AT  write a guest word at AT (TEST STATES ONLY: the game state is edited)\n"
               "  --time-scale N      TEST ACCELERATOR: guest time runs N times faster (system time, sleeps, timeouts, vblank clock)\n"
               "  --vblank-hz N       TEST ACCELERATOR: guest vblank/flip clock rate (default 60)\n"
               "  --stick LX LY SEC HOLD  push the left stick (0..255, 128 = centre) from SEC for HOLD seconds\n"
               "  --sample SEC        after SEC seconds sample every guest thread's lr for 2 s and print the most frequent (what is a stuck game looping on)\n"
               "  --trace-hle NAME[,NAME]  log the named library functions with arguments and result\n"
               "  --trace-sync        log blocking syscalls (thread, arguments, result, elapsed us) and thread start/exit\n"
               "  --trace-fs          log every file system operation (path, arguments, result)\n"
               "  --watch ADDR[:LEN]  report every guest read/write of the range with the guest call stack (repeatable; page protection)\n"
               "  --trace-syscalls    log every lv2 syscall and its result\n"
               "  --nids <file>       name list for log output (default: config/nids.txt of the source tree when present)\n"
               "  --lang <n>          CELL_SYSUTIL_LANG_* value reported to the game (default: Japanese for a Japanese title id, else 1, English US)\n"
               "  --enter-button <n>  0 circle, 1 cross confirms in the game (default: circle for a Japanese title id, else cross)\n"
               "  --audio-wav FILE    record what the audio mixer delivers (32-bit float stereo 48 kHz WAV) and print peak/RMS/non-silent seconds at the end;\n"
               "                      works with --headless\n"
               "  --audio-stats       print the audio numbers (peak, RMS, seconds above -60 dBFS) at the end and every 30 s\n"
               "  --stats             print the run report (calls per library function, unresolved imports) on exit and on fatal errors\n"
               "  --profile           once per second print the CPU time of every thread class (PPU threads, SPU, RSX, audio) and the RSX\n"
               "                      frame statistics (same as PS3RT_PROFILE=1)\n"
               "  --exit-after <s>    stop the process after s seconds (bring-up runs)\n");
}

std::string default_user_dir() {
  if (const char* e = std::getenv("PS3RT_USER_DIR")) return e;
#if defined(_WIN32)
  if (const char* a = std::getenv("APPDATA")) return (fs::path(a) / "ps3rt").string();
#elif defined(__APPLE__)
  if (const char* h = std::getenv("HOME")) return (fs::path(h) / "Library" / "Application Support" / "ps3rt").string();
#else
  if (const char* x = std::getenv("XDG_DATA_HOME")) return (fs::path(x) / "ps3rt").string();
  if (const char* h = std::getenv("HOME")) return (fs::path(h) / ".local" / "share" / "ps3rt").string();
#endif
  return (fs::current_path() / "ps3rt-data").string();
}

// Maps one translated module from the player's plain file at its fixed base address.
bool map_module(const PS3ModuleDesc& d, const std::string& game_dir, Memory& mem, ModuleImage& out, std::string& err) {
  const std::string path = (fs::path(game_dir) / d.file).string();
  ps3rec::Module mod;
  if (!mod.parse(path, err)) return false;
  if (mod.file.size() != d.file_size || mod.file_hash != d.file_hash) {
    err = "the file " + path + " is not the file the program was translated from (size or hash differs)";
    return false;
  }
  const bool exec = d.kind == PS3_MODULE_EXEC;
  const ps3rec::Image img = mod.build_image(d.base);
  if (!img.errors.empty()) {
    err = path + ": " + img.errors.front();
    return false;
  }
  if (img.base != d.base) {
    err = path + ": loads at a different base than translated";
    return false;
  }
  mem.map(img.base, img.size);
  mem.write(img.base, img.mem.data(), img.mem.size());
  const u32 bias = exec ? 0 : d.base;
  for (const auto& i : mod.imports) {
    ModImport mi;
    mi.library = i.library;
    mi.nid = i.nid;
    mi.stub_slot = bias + i.slot;
    mi.is_variable = i.is_var;
    for (const auto& r : mod.import_refs(i)) mi.refs.push_back({bias + r.addr, r.type, r.addend});
    out.imports.push_back(mi);
  }
  for (const auto& e : mod.exports) {
    if (e.library.empty()) continue;  // module management exports (start, stop, ...) are not library exports
    ModExport me;
    me.library = e.library;
    me.nid = e.nid;
    me.addr = bias + e.addr;
    me.is_variable = e.is_var;
    out.exports.push_back(me);
  }
  if (!exec) {
    if (const u32 opd = mod.entry_opd()) out.start_opd = bias + opd;
    for (const auto& e : mod.exports)
      if (e.library.empty() && e.nid == 0xab779874u) out.stop_opd = bias + e.addr;
      else if (e.library.empty() && e.nid == 0x0d10fd3fu) out.prologue_opd = bias + e.addr;
      else if (e.library.empty() && e.nid == 0x330f7005u) out.epilogue_opd = bias + e.addr;
  }
  out.tls_addr = mod.tls_vaddr ? bias + mod.tls_vaddr : 0;
  out.tls_filesz = mod.tls_filesz;
  out.tls_memsz = mod.tls_memsz;
  return true;
}

bool parse_button(const std::string& b, Config::PadScriptEvent& e) {
  static const struct { const char* n; int d; u8 m; } kBtn[] = {
      {"SELECT", 1, 0x01}, {"L3", 1, 0x02}, {"R3", 1, 0x04}, {"START", 1, 0x08}, {"UP", 1, 0x10}, {"RIGHT", 1, 0x20}, {"DOWN", 1, 0x40}, {"LEFT", 1, 0x80},
      {"L2", 2, 0x01}, {"R2", 2, 0x02}, {"L1", 2, 0x04}, {"R1", 2, 0x08}, {"TRIANGLE", 2, 0x10}, {"CIRCLE", 2, 0x20}, {"CROSS", 2, 0x40}, {"SQUARE", 2, 0x80}};
  for (const auto& k : kBtn)
    if (b == k.n) {
      (k.d == 1 ? e.digital1 : e.digital2) = k.m;
      return true;
    }
  return false;
}

struct Poke {
  double at;
  u32 addr, val, size;
};

// Reads a route script (ps3rt/route_script.hpp).
bool load_script(const std::string& path, route::Script& script) {
  std::ifstream in(path);
  if (!in) {
    std::fprintf(stderr, "ps3-run: cannot read script %s\n", path.c_str());
    return false;
  }
  std::stringstream text;
  text << in.rdbuf();
  std::string err;
  const size_t slash = path.find_last_of("/\\");
  if (!route::parse_script(text.str(), script, err, slash == std::string::npos ? std::string() : path.substr(0, slash))) {
    std::fprintf(stderr, "ps3-run: %s: %s\n", path.c_str(), err.c_str());
    return false;
  }
  return true;
}

}  // namespace

int ps3rt_run_main(int argc, char** argv) {
#if defined(_WIN32)
  // Windows sleeps in 15.6 ms steps by default; the 60 Hz vblank and the 5.3 ms audio blocks are paced with sleeps. Ask for 1 ms, and
  // (Windows 11) keep that request in force for a process whose window is hidden or minimized, as a headless run is.
  timeBeginPeriod(1);
  {
    PROCESS_POWER_THROTTLING_STATE st{};
    st.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    st.ControlMask = PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
    st.StateMask = 0;
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &st, sizeof st);
  }
#endif
  Config cfg;
  cfg.headless = false;
  std::string game;
  bool use_null_gpu = false, force_rsx = false, stats = false, profile = std::getenv("PS3RT_PROFILE") != nullptr;
  double exit_after = 0, sample_at = 0;
  std::vector<std::pair<double, std::string>> screenshots;  // seconds since start, file
  std::vector<Poke> pokes;
  std::string script_file;
  double time_scale_arg = 1.0, vblank_hz = 0;
  std::string audio_wav;
  bool audio_stats = false;
  bool virtual_pad = false;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto need = [&](const char* name) -> const char* {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "%s needs a value\n", name);
        std::exit(2);
      }
      return argv[++i];
    };
    if (a == "--bdvd") cfg.bdvd_dir = need("--bdvd");
    else if (a == "--app-home") cfg.app_home_dir = need("--app-home");
    else if (a == "--user-dir") cfg.user_dir = need("--user-dir");
    else if (a == "--headless") cfg.headless = true;
    else if (a == "--null-gpu") use_null_gpu = true;
    else if (a == "--gpu") {
      const std::string g = need("--gpu");
      if (g == "null") use_null_gpu = true;
      else if (g == "rsx") force_rsx = true;
      else { std::fprintf(stderr, "--gpu takes rsx or null\n"); return 2; }
    }
    else if (a == "--screenshot") {
      const double sec = std::atof(need("--screenshot"));
      screenshots.emplace_back(sec, need("--screenshot"));
    }
    else if (a == "--bringup-skip-spurs") cfg.skip_spurs_init = true;
    else if (a == "--log-hle") cfg.log_hle = true;
    else if (a == "--press") {
      Config::PadScriptEvent e;
      const std::string b = need("--press");
      if (!parse_button(b, e)) { std::fprintf(stderr, "--press: unknown button %s\n", b.c_str()); return 2; }
      e.start = std::atof(need("--press"));
      e.hold = std::atof(need("--press"));
      cfg.pad_script.push_back(e);
    }
    else if (a == "--script") script_file = need("--script");
    else if (a == "--poke") {
      Poke pk;
      pk.addr = static_cast<u32>(std::strtoul(need("--poke"), nullptr, 0));
      pk.val = static_cast<u32>(std::strtoul(need("--poke"), nullptr, 0));
      pk.at = std::atof(need("--poke"));
      pk.size = 4;
      pokes.push_back(pk);
    }
    else if (a == "--time-scale") { time_scale_arg = std::atof(need("--time-scale")); }
    else if (a == "--vblank-hz") { vblank_hz = std::atof(need("--vblank-hz")); }
    else if (a == "--pad-clock") {
      const std::string c = need("--pad-clock");
      if (c != "flips" && c != "wall") { std::fprintf(stderr, "--pad-clock takes flips or wall\n"); return 2; }
      cfg.pad_clock_flips = c == "flips";
    }
    else if (a == "--stick") {
      Config::PadScriptEvent e;
      e.stick = true;
      e.lx = static_cast<u8>(std::atoi(need("--stick")));
      e.ly = static_cast<u8>(std::atoi(need("--stick")));
      e.start = std::atof(need("--stick"));
      e.hold = std::atof(need("--stick"));
      cfg.pad_script.push_back(e);
    }
    else if (a == "--sample") sample_at = std::atof(need("--sample"));
    else if (a == "--trace-hle") {
      std::string v = need("--trace-hle");
      size_t pos = 0;
      while (pos <= v.size()) {
        const size_t c = v.find(',', pos);
        cfg.trace_hle.push_back(v.substr(pos, c == std::string::npos ? std::string::npos : c - pos));
        if (c == std::string::npos) break;
        pos = c + 1;
      }
    }
    else if (a == "--trace-sync") cfg.trace_sync = true;
    else if (a == "--trace-fs") cfg.trace_fs = true;
    else if (a == "--watch") {
      const std::string v = need("--watch");
      const size_t c = v.find(':');
      const unsigned long ea = std::strtoul(v.c_str(), nullptr, 0);
      const unsigned long len = c == std::string::npos ? 4 : std::strtoul(v.c_str() + c + 1, nullptr, 0);
      cfg.watches.emplace_back(static_cast<ea_t>(ea), static_cast<u32>(len));
    }
    else if (a == "--trace-syscalls") cfg.trace_syscalls = true;
    else if (a == "--nids") cfg.nids_file = need("--nids");
    else if (a == "--lang") cfg.language = std::atoi(need("--lang"));
    else if (a == "--enter-button") cfg.enter_button = std::atoi(need("--enter-button"));
    else if (a == "--audio-wav") { audio_wav = need("--audio-wav"); audio_stats = true; }
    else if (a == "--audio-stats") audio_stats = true;
    else if (a == "--virtual-pad") virtual_pad = true;
    else if (a == "--stats") stats = cfg.crash_report = true;
    else if (a == "--profile") profile = true;
    else if (a == "--exit-after") exit_after = std::atof(need("--exit-after"));
    else if (a == "-h" || a == "--help") { usage(); return 0; }
    else if (!a.empty() && a[0] == '-') { std::fprintf(stderr, "unknown option %s\n", a.c_str()); usage(); return 2; }
    else game = a;
  }
  // A window is the default when the SDL front end is built in.
#if defined(PS3RT_SDL)
  const bool want_window = !cfg.headless;
  if (virtual_pad && !want_window) {
    std::fprintf(stderr, "ps3-run: --virtual-pad needs a window (no --headless)\n");
    return 2;
  }
#else
  cfg.headless = true;
  if (virtual_pad) {
    std::fprintf(stderr, "ps3-run: --virtual-pad needs the SDL front end, which this build does not have\n");
    return 2;
  }
#endif
  if (game.empty()) {
    usage();
    return 2;
  }
  if (ps3gen_module_count == 0) {
    std::fprintf(stderr,
                 "this ps3-run has no translated program linked.\n"
                 "  1. ps3-gen <PS3_GAME dir> <out dir>        translate the player's modules\n"
                 "  2. build <out dir> (CMake) with -DPS3RT_GAME_LIB / the generated project, which links this runner\n");
    return 2;
  }
  const fs::path game_dir = fs::absolute(game);
  cfg.game_dir = game_dir.string();
  if (cfg.bdvd_dir.empty()) cfg.bdvd_dir = game_dir.filename() == "PS3_GAME" ? game_dir.parent_path().string() : game_dir.string();
  if (cfg.user_dir.empty()) cfg.user_dir = default_user_dir();
#if defined(PS3REC_CONFIG_DIR)
  if (cfg.nids_file.empty() && fs::exists(fs::path(PS3REC_CONFIG_DIR) / "nids.txt")) cfg.nids_file = (fs::path(PS3REC_CONFIG_DIR) / "nids.txt").string();
#endif

  route::Script route_script;
  if (!script_file.empty() && !load_script(script_file, route_script)) return 2;
  if (time_scale_arg != 1.0) set_time_scale(time_scale_arg);
  if (profile) {
#if defined(_WIN32)
    _putenv("PS3RT_PROFILE=1");
    _putenv("PS3RT_SPU_SAMPLE=1");
#else
    setenv("PS3RT_PROFILE", "1", 1);
    setenv("PS3RT_SPU_SAMPLE", "1", 1);
#endif
    start_profile_report(1.0);
  }
  AudioCapture audio_cap;  // before the runtime: the mixer thread may call it until the runtime is gone
  Runtime rt(cfg);
  std::string err;
  if (!rt.init(err)) {
    std::fprintf(stderr, "ps3-run: %s\n", err.c_str());
    return 2;
  }

#if defined(PS3RT_SDL)
  // The window comes first: the RSX renders into it.
  SdlFrontend fe;
  bool have_fe = false;
  if (want_window) {
    have_fe = fe.init(rt);
    if (!have_fe) std::fprintf(stderr, "ps3-run: SDL front end unavailable, running without a window\n");
    if (virtual_pad && !(have_fe && fe.use_virtual_pad(rt))) return 1;
  }
#endif
  RsxGpu* rsx_gpu = nullptr;
  if (use_null_gpu) {
    rt.gpu.reset(new NullGpu);
  } else {
    std::unique_ptr<rsx::GlHost> host;
    std::string why;
#if defined(PS3RT_SDL)
    if (have_fe && fe.gl_window()) host = make_sdl_window_gl_host(fe.window());
#endif
    if (!host) host = rsx::create_offscreen_host(why);
#if defined(PS3RT_SDL)
    if (!host) {
      std::string why2;
      host = make_sdl_offscreen_gl_host(why2);
      if (!host) why += "; " + why2;
    }
#endif
    if (host) {
      auto g = std::make_unique<RsxGpu>(std::move(host));
      rsx_gpu = g.get();
      if (vblank_hz > 0) rsx_gpu->set_vblank_hz(vblank_hz);
      rt.gpu = std::move(g);
    } else if (force_rsx) {
      std::fprintf(stderr, "ps3-run: --gpu rsx: no OpenGL 4.3 context (%s)\n", why.c_str());
      return 2;
    } else {
      std::fprintf(stderr, "ps3-run: no OpenGL 4.3 context (%s): the run stops at the first RSX use; --null-gpu bypasses the GPU\n", why.c_str());
    }
  }
  if (audio_stats) {
    if (!audio_cap.open(audio_wav, err)) {
      std::fprintf(stderr, "ps3-run: --audio-wav: %s\n", err.c_str());
      return 2;
    }
    frontend_set_audio_tap(rt, [&audio_cap](const float* s, u32 frames) { audio_cap.add(s, frames); });
  }
  rt.set_modules(ps3gen_modules, ps3gen_module_count);
  rt.set_module_mapper(map_module);

  // sys_process_param of the executable
  for (auto& m : rt.modules()) {
    if (m->desc->kind != PS3_MODULE_EXEC) continue;
    ps3rec::Module mod;
    if (!mod.parse((game_dir / m->desc->file).string(), err)) {
      std::fprintf(stderr, "ps3-run: %s\n", err.c_str());
      return 2;
    }
    if (mod.process_param.present) {
      rt.param.present = true;
      rt.param.sdk_version = mod.process_param.sdk_version;
      rt.param.primary_prio = mod.process_param.primary_prio;
      rt.param.primary_stacksize = mod.process_param.primary_stacksize;
      rt.param.malloc_pagesize = mod.process_param.malloc_pagesize;
    }
  }

  set_fatal_handler([&](const std::string&) {
    if (stats) std::fprintf(stderr, "\n--- run report ---\n%s", rt.report().c_str());
  });

  // what the guest's mixer produced, and with a window what reached the audio device
  auto report_audio = [&] {
    std::fprintf(stderr, "[ps3rt] %s\n", audio_cap.summary().c_str());
#if defined(PS3RT_SDL)
    if (have_fe && !fe.audio_summary().empty()) std::fprintf(stderr, "%s\n", fe.audio_summary().c_str());
#endif
  };
  std::atomic<bool> done{false};
  int code = 0;
  std::thread guest([&] {
    code = rt.run_main({"/dev_bdvd/PS3_GAME/USRDIR/EBOOT.BIN"});
    done = true;
  });
  std::thread watchdog;
  if (exit_after > 0) {
    watchdog = std::thread([&] {
      const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(exit_after);
      while (!done && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(20));
      if (!done) {
        std::fprintf(stderr, "[ps3rt] --exit-after %.1f s reached\n", exit_after);
        if (audio_stats) {
          audio_cap.close();
          report_audio();
        }
        if (stats) std::fprintf(stderr, "\n--- run report ---\n%s", rt.report().c_str());
        std::fflush(stderr);
        std::_Exit(0);
      }
    });
  }
  std::thread audio_report;
  if (audio_stats) {
    audio_report = std::thread([&] {
      for (int s = 0; !done; ++s) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (s % 300 == 299 && !done) report_audio();
      }
    });
  }
  std::thread sampler;
  if (sample_at > 0) {
    sampler = std::thread([&] {
      const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(sample_at);
      while (!done && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(20));
      std::map<std::pair<u32, u32>, int> hist;
      for (int i = 0; i < 400 && !done; ++i) {
        std::vector<std::pair<u32, u32>> v;
        rt.kernel.sample_lrs(v);
        for (auto& p : v) ++hist[p];
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      std::vector<std::pair<int, std::pair<u32, u32>>> sorted;
      for (auto& kv : hist) sorted.push_back({kv.second, kv.first});
      std::sort(sorted.rbegin(), sorted.rend());
      std::fprintf(stderr, "[ps3rt] lr samples (count, thread, lr):\n");
      for (size_t i = 0; i < sorted.size() && i < 25; ++i)
        std::fprintf(stderr, "  %4d  t0x%x  lr=0x%08x\n", sorted[i].first, sorted[i].second.first, sorted[i].second.second);
      std::vector<std::pair<u32, u32>> v;
      rt.kernel.sample_lrs(v);
      for (auto& p : v) std::fprintf(stderr, "thread 0x%x: %s", p.first, rt.guest_stack(p.first).c_str());
    });
  }
  std::thread poker;
  if (!pokes.empty()) {
    std::sort(pokes.begin(), pokes.end(), [](const Poke& a, const Poke& b) { return a.at < b.at; });
    poker = std::thread([&] {
      const auto t0 = std::chrono::steady_clock::now();
      for (const Poke& pk : pokes) {
        while (!done && (cfg.pad_clock_flips ? rt.flips.load() < static_cast<u64>(pk.at * 60)
                                             : std::chrono::steady_clock::now() - t0 < std::chrono::duration<double>(pk.at)))
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if (done) return;
        if (!rt.mem.is_mapped(pk.addr, pk.size)) {
          std::fprintf(stderr, "[ps3rt] poke 0x%08x: not mapped\n", pk.addr);
          continue;
        }
        if (pk.size == 1) rt.mem.w8(pk.addr, static_cast<u8>(pk.val));
        else if (pk.size == 2) rt.mem.w16(pk.addr, static_cast<u16>(pk.val));
        else rt.mem.w32(pk.addr, pk.val);
        std::fprintf(stderr, "[ps3rt] TEST STATE: poked 0x%08x = 0x%x (%u bytes)\n", pk.addr, pk.val, pk.size);
      }
    });
  }
  std::thread route_thread;
  if (!route_script.steps.empty()) {
    route_thread = std::thread([&] {
      auto now = [&] {
        return cfg.pad_clock_flips ? static_cast<double>(rt.flips.load(std::memory_order_relaxed)) / 60.0
                                   : std::chrono::duration<double>(std::chrono::steady_clock::now() - rt.started).count();
      };
      std::string auto_prefix;
      double auto_every = 0, auto_next = 0;
      auto save_shot = [&](const std::string& file, int line) {
        rsx::FramePixels f;
        std::string err;
        if (rsx_gpu && rsx_gpu->read_last_frame(f) && f.width && rsx::write_png(file, f.width, f.height, f.rgba.data(), err))
          std::fprintf(stderr, "[route] %.1f s screenshot %ux%u written to %s (%llu frames presented)\n", now(), f.width, f.height, file.c_str(),
                       static_cast<unsigned long long>(rsx_gpu->frames_presented()));
        else
          std::fprintf(stderr, "[route] line %d: no screenshot %s (%s)\n", line, file.c_str(), err.c_str());
      };
      auto nap = [&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        if (auto_every > 0 && now() >= auto_next) {
          char name[512];
          std::snprintf(name, sizeof name, "%s_%07.1f.png", auto_prefix.c_str(), now());
          auto_next = now() + auto_every;
          save_shot(name, 0);
        }
      };
      auto until = [&](double t) {
        while (!done && now() < t) nap();
      };
      auto frame_sig = [&](route::Signature& sig) {
        rsx::FramePixels f;
        if (!rsx_gpu || !rsx_gpu->read_last_frame(f) || !f.width) return false;
        sig = route::frame_signature(f.width, f.height, f.rgba.data());
        return true;
      };
      auto hold = [&](u8 d1, u8 d2, double sec) {
        rt.script_buttons.store(d1 | (d2 << 8));
        until(now() + sec);
        rt.script_buttons.store(0);
      };
      auto timed_out = [&](const route::Step& st) {
        std::fprintf(stderr, "[route] TIMEOUT line %d: the screen was not reached within %.0f s (now %.1f s, %llu frames presented)\n", st.line, st.timeout, now(),
                     static_cast<unsigned long long>(rsx_gpu ? rsx_gpu->frames_presented() : 0));
        std::fflush(stderr);
        std::_Exit(3);
      };
      std::vector<int> passes(route_script.steps.size(), 0);
      for (size_t si = 0; si < route_script.steps.size(); ++si) {
        const route::Step& st = route_script.steps[si];
        if (done) return;
        switch (st.kind) {
          case route::Step::Retry: passes[si] = 0; break;
          case route::Step::EndRetry: {
            // the block ran: the screen must show (two polls in a row, as for waitfor) within `timeout`, else the block runs again
            const double deadline = now() + st.timeout;
            int streak = 0;
            while (!done && streak < 2 && now() < deadline) {
              route::Signature sig;
              streak = frame_sig(sig) && st.cond.holds(route_script.sigs, sig) ? streak + 1 : 0;
              if (streak < 2) until(now() + 0.1);
            }
            if (streak >= 2 || done) break;
            if (++passes[st.match] >= st.attempts) {
              std::fprintf(stderr, "[route] TIMEOUT line %d: the screen was not reached after %d passes of the block (now %.1f s)\n", route_script.steps[st.match].line, st.attempts,
                           now());
              std::fflush(stderr);
              std::_Exit(3);
            }
            std::fprintf(stderr, "[route] %.1f s retry: pass %d of %d did not reach the screen (line %d)\n", now(), passes[st.match], st.attempts,
                         route_script.steps[st.match].line);
            si = st.match;  // the loop increment moves on to the first step of the block
            break;
          }
          case route::Step::At: until(st.seconds); break;
          case route::Step::Wait: until(now() + st.seconds); break;
          case route::Step::Press: hold(st.digital1, st.digital2, st.seconds); break;
          case route::Step::Stick:
            rt.script_stick.store(st.lx | (st.ly << 8));
            until(now() + st.seconds);
            rt.script_stick.store(-1);
            break;
          case route::Step::RStick:
            rt.script_rstick.store(st.lx | (st.ly << 8));
            until(now() + st.seconds);
            rt.script_rstick.store(-1);
            break;
          case route::Step::Walk:
          case route::Step::Patrol:
          case route::Step::Tap:
          case route::Step::WaitFor: {
            // The condition must hold on two polls in a row (0.1 s apart): a frame in the middle of a fade passes through many in-between
            // pictures and a single hit must not end the wait.
            const double deadline = now() + st.timeout;
            double next_tap = now();
            int streak = 0;
            size_t leg = 0;
            double next_leg = now() + st.every;
            if (st.kind == route::Step::Walk) rt.script_stick.store(st.lx | (st.ly << 8));
            if (st.kind == route::Step::Patrol) rt.script_stick.store(st.path[0].first | (st.path[0].second << 8));
            while (!done) {
              route::Signature sig;
              streak = !st.fixed && frame_sig(sig) && st.cond.holds(route_script.sigs, sig) ? streak + 1 : 0;
              if (streak >= 2) break;
              if (now() >= deadline) {
                if (st.fixed) break;
                timed_out(st);
              }  // exits the process: the stick needs no release
              if (st.kind == route::Step::Tap && now() >= next_tap) {
                next_tap = now() + st.every;
                hold(st.digital1, st.digital2, st.seconds);
                continue;
              }
              if (st.kind == route::Step::Patrol && now() >= next_leg) {
                leg = (leg + 1) % st.path.size();
                next_leg = now() + st.every;
                rt.script_stick.store(st.path[leg].first | (st.path[leg].second << 8));
              }
              until(now() + 0.1);
            }
            if (st.kind == route::Step::Walk || st.kind == route::Step::Patrol) rt.script_stick.store(-1);
            break;
          }
          case route::Step::Poke:
            if (!rt.mem.is_mapped(st.addr, st.size)) {
              std::fprintf(stderr, "[route] poke 0x%08x: not mapped\n", st.addr);
            } else {
              if (st.size == 1) rt.mem.w8(st.addr, static_cast<u8>(st.val));
              else if (st.size == 2) rt.mem.w16(st.addr, static_cast<u16>(st.val));
              else rt.mem.w32(st.addr, st.val);
              std::fprintf(stderr, "[ps3rt] TEST STATE: poked 0x%08x = 0x%x (%u bytes)\n", st.addr, st.val, st.size);
            }
            break;
          case route::Step::Shot: save_shot(st.text, st.line); break;
          case route::Step::AutoShot:
            auto_prefix = st.text;
            auto_every = st.every;
            auto_next = now();
            break;
          case route::Step::Mark: {
            route::Signature sig;
            if (frame_sig(sig))
              std::fprintf(stderr, "[route] %.1f s sig %s %s wall %.2f s frames %llu\n", now(), st.text.c_str(), route::signature_hex(sig).c_str(),
                           std::chrono::duration<double>(std::chrono::steady_clock::now() - rt.started).count(),
                           static_cast<unsigned long long>(rsx_gpu ? rsx_gpu->frames_presented() : 0));
            profile_timeline_mark(st.text.c_str());
            break;
          }
          case route::Step::Quit:
            std::fprintf(stderr, "[route] quit at %.1f s\n", now());
            if (audio_stats) {
              audio_cap.close();
              report_audio();
            }
            std::fflush(stderr);
            std::_Exit(0);
        }
      }
      std::fprintf(stderr, "[route] script finished at %.1f s\n", now());
      std::fflush(stderr);
    });
  }
  std::thread shot;
  if (rsx_gpu && !screenshots.empty()) {
    std::sort(screenshots.begin(), screenshots.end());
    shot = std::thread([&] {
      const auto t0 = std::chrono::steady_clock::now();
      for (const auto& sc : screenshots) {
        const auto until = t0 + std::chrono::duration<double>(sc.first);
        if (cfg.pad_clock_flips) {
          while (!done && rt.flips.load() < static_cast<u64>(sc.first * 60)) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        } else {
          while (!done && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        bool ok = false;
        for (int tries = 0; !done && !ok && tries < 150; ++tries) {
          rsx::FramePixels f;
          if (rsx_gpu->read_last_frame(f) && f.width) {
            std::string err;
            if (rsx::write_png(sc.second, f.width, f.height, f.rgba.data(), err))
              std::fprintf(stderr, "[ps3rt] screenshot %ux%u written to %s (%llu frames presented, %llu draw calls)\n", f.width, f.height, sc.second.c_str(),
                           static_cast<unsigned long long>(rsx_gpu->frames_presented()), static_cast<unsigned long long>(rsx_gpu->draw_calls()));
            else
              std::fprintf(stderr, "[ps3rt] screenshot failed: %s\n", err.c_str());
            ok = true;
          } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
          }
        }
        if (!ok && !done) std::fprintf(stderr, "[ps3rt] no frame was presented: no screenshot %s written\n", sc.second.c_str());
      }
    });
  }
#if defined(PS3RT_SDL)
  if (have_fe) {
    while (!done) fe.pump(rt);
  }
#endif
  guest.join();
  if (shot.joinable()) shot.join();
  if (route_thread.joinable()) route_thread.join();
  if (poker.joinable()) poker.join();
  if (sampler.joinable()) sampler.join();
  if (watchdog.joinable()) watchdog.join();
  if (audio_report.joinable()) audio_report.join();
  if (audio_stats) {
    audio_cap.close();
    report_audio();
  }
  rt.gpu->shutdown();  // before the window goes away
#if defined(PS3RT_SDL)
  fe.shutdown();
#endif
  if (stats) std::fprintf(stderr, "\n--- run report ---\n%s", rt.report().c_str());
  return code;
}
