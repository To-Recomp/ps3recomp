#include "runner.hpp"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>

#include "ps3rec/elf.hpp"
#include "ps3rt/frontend.hpp"
#include "ps3rt/runtime.hpp"
#include "png_writer.hpp"
#include "rsx_gpu.hpp"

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
               "  --gpu rsx|null      rsx: OpenGL RSX (default; a window when the SDL front end is built in, offscreen with --headless)\n"
               "                      null: bring-up GPU, consumes the FIFO, completes flips at 60 Hz, draws nothing\n"
               "  --null-gpu          same as --gpu null\n"
               "  --screenshot S FILE after S seconds write the last presented frame to FILE (PNG)\n"
               "  --bringup-skip-spurs  cellSpursInitialize/Finalize succeed without SPU (bring-up only; later SPURS calls still abort)\n"
               "  --log-hle           log every library function call\n"
               "  --trace-sync        log blocking syscalls (thread, arguments, result, elapsed us) and thread start/exit\n"
               "  --trace-fs          log every file system operation (path, arguments, result)\n"
               "  --watch ADDR[:LEN]  report every guest read/write of the range with the guest call stack (repeatable; page protection)\n"
               "  --trace-syscalls    log every lv2 syscall and its result\n"
               "  --nids <file>       name list for log output (default: config/nids.txt of the source tree when present)\n"
               "  --lang <n>          CELL_SYSUTIL_LANG_* value reported to the game (default 1, English US)\n"
               "  --stats             print the run report (calls per library function, unresolved imports) on exit and on fatal errors\n"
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

}  // namespace

int ps3rt_run_main(int argc, char** argv) {
  Config cfg;
  cfg.headless = false;
  std::string game;
  bool use_null_gpu = false, force_rsx = false, stats = false;
  double exit_after = 0, screenshot_after = 0;
  std::string screenshot_file;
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
      screenshot_after = std::atof(need("--screenshot"));
      screenshot_file = need("--screenshot");
    }
    else if (a == "--bringup-skip-spurs") cfg.skip_spurs_init = true;
    else if (a == "--log-hle") cfg.log_hle = true;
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
    else if (a == "--stats") stats = cfg.crash_report = true;
    else if (a == "--exit-after") exit_after = std::atof(need("--exit-after"));
    else if (a == "-h" || a == "--help") { usage(); return 0; }
    else if (!a.empty() && a[0] == '-') { std::fprintf(stderr, "unknown option %s\n", a.c_str()); usage(); return 2; }
    else game = a;
  }
  // A window is the default when the SDL front end is built in.
#if defined(PS3RT_SDL)
  const bool want_window = !cfg.headless;
#else
  cfg.headless = true;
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
      rt.gpu = std::move(g);
    } else if (force_rsx) {
      std::fprintf(stderr, "ps3-run: --gpu rsx: no OpenGL 4.3 context (%s)\n", why.c_str());
      return 2;
    } else {
      std::fprintf(stderr, "ps3-run: no OpenGL 4.3 context (%s): the run stops at the first RSX use; --null-gpu bypasses the GPU\n", why.c_str());
    }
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
        if (stats) std::fprintf(stderr, "\n--- run report ---\n%s", rt.report().c_str());
        std::fflush(stderr);
        std::_Exit(0);
      }
    });
  }
  std::thread shot;
  if (rsx_gpu && screenshot_after > 0 && !screenshot_file.empty()) {
    shot = std::thread([&] {
      const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(screenshot_after);
      while (!done && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(20));
      for (int tries = 0; !done && tries < 150; ++tries) {
        rsx::FramePixels f;
        if (rsx_gpu->read_last_frame(f) && f.width) {
          std::string err;
          if (rsx::write_png(screenshot_file, f.width, f.height, f.rgba.data(), err))
            std::fprintf(stderr, "[ps3rt] screenshot %ux%u written to %s (%llu frames presented, %llu draw calls)\n", f.width, f.height, screenshot_file.c_str(),
                         static_cast<unsigned long long>(rsx_gpu->frames_presented()), static_cast<unsigned long long>(rsx_gpu->draw_calls()));
          else
            std::fprintf(stderr, "[ps3rt] screenshot failed: %s\n", err.c_str());
          return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
      }
      std::fprintf(stderr, "[ps3rt] no frame was presented: no screenshot written\n");
    });
  }
#if defined(PS3RT_SDL)
  if (have_fe) {
    while (!done) fe.pump(rt);
  }
#endif
  guest.join();
  if (shot.joinable()) shot.join();
  if (watchdog.joinable()) watchdog.join();
  rt.gpu->shutdown();  // before the window goes away
#if defined(PS3RT_SDL)
  fe.shutdown();
#endif
  if (stats) std::fprintf(stderr, "\n--- run report ---\n%s", rt.report().c_str());
  return code;
}
