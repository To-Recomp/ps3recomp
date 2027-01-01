// The run-time: one object owning guest memory, the kernel, the file system, the HLE registry and the dispatch table.
#pragma once
#include <functional>
#include <memory>
#include <atomic>
#include <chrono>
#include <string>
#include <vector>

#include "ps3rt/abi.hpp"
#include "ps3rt/gpu.hpp"
#include "ps3rt/hle.hpp"
#include "ps3rt/kernel.hpp"
#include "ps3rt/memory.hpp"
#include "ps3rt/module.hpp"
#include "ps3rt/vfs.hpp"

namespace ps3rt {

struct Config {
  std::string game_dir;       // PS3_GAME
  std::string bdvd_dir;       // directory that contains PS3_GAME (guest /dev_bdvd)
  std::string app_home_dir;   // guest /app_home (default: <PS3_GAME>/USRDIR)
  std::string user_dir;       // per-user data: hdd0/, hdd1/, flash/ below it
  bool headless = true;
  bool log_hle = false;
  bool trace_syscalls = false;
  bool skip_spurs_init = false;  // bring-up only: cellSpursInitialize*/Finalize succeed without an SPU (every other cellSpurs call still aborts)
  // Scripted controller input (ps3-run --press / --stick): applied on top of the front end's pad state, at the given seconds since
  // process start, so a front end publishing its own state cannot overwrite it.
  struct PadScriptEvent {
    bool stick = false;
    u8 digital1 = 0, digital2 = 0;  // buttons (CellPad bit layout)
    u8 lx = 128, ly = 128;          // 0..255, centre 128 (stick events)
    double start = 0, hold = 0;     // seconds
  };
  std::vector<PadScriptEvent> pad_script;
  std::vector<std::string> trace_hle;  // library function names (e.g. cellSaveDataListLoad2) logged with arguments and result, in the order called
  bool pad_clock_flips = false;  // --pad-clock flips: script times are flips (60 per 'second') instead of wall seconds, so a loaded host cannot desynchronise the script
  bool trace_sync = false;    // log every blocking/synchronising syscall (thread, arguments, result, elapsed time) and thread start/exit
  bool trace_fs = false;      // log every sys_fs call with path, arguments and result
  std::vector<std::pair<ea_t, u32>> watches;  // guest ranges reported on every read/write (page protection; see watch.hpp)
  bool crash_report = false;  // print Runtime::report() when a fault kills the process (best effort)
  std::string nids_file;      // optional name list for log output
  u32 video_width = 1280;
  u32 video_height = 720;
  s32 language = -1;          // CELL_SYSUTIL_LANG_* reported to the game; -1: the console default of the title's region (Japanese for a J title id, else English US)
  s32 enter_button = -1;      // CELL_SYSUTIL_ENTER_BUTTON_ASSIGN_*: 0 circle, 1 cross; -1: the console default of the region (circle for a J title id, else cross)
  std::string nickname = "ps3rt";
  std::string title_id;       // taken from PARAM.SFO when empty
};

// CELL_SYSUTIL_LICENSE_AREA_* of a title id (region letter: J 0, U 1, E 2, A or H 3, K 4; unknown 0).
s32 license_area_of(const std::string& title_id);

// sys_process_param_t of the executable.
struct ProcessParam {
  u32 sdk_version = 0x00360001;
  s32 primary_prio = 1000;
  u32 primary_stacksize = 0x100000;
  u32 malloc_pagesize = 0x100000;
  bool present = false;
};

struct LoadedModule {
  const PS3ModuleDesc* desc = nullptr;
  ModuleImage image;
  u32 id = 0;           // sys_prx module id (0 until loaded by the guest; the executable is always loaded)
  bool mapped = false;
  bool loaded = false;  // exports visible, imports resolved
  bool started = false;
  std::vector<bool> import_real;  // per import: resolved to a game module export (not HLE)
};

class Runtime {
 public:
  explicit Runtime(const Config& cfg);
  ~Runtime();
  Runtime(const Runtime&) = delete;
  Runtime& operator=(const Runtime&) = delete;

  // The runtime installed by the constructor (one per process).
  static Runtime& get();
  static Runtime* try_get();

  Config cfg;
  ProcessParam param;
  Memory mem;
  Vfs vfs;
  std::atomic<u64> flips{0};  // flip commands issued by the guest
  // Input held by a route script (ps3-run --script, route_script.hpp), ORed on top of the pad state: digital1 | digital2 << 8, and the left
  // stick lx | ly << 8 (-1: not driven).
  std::atomic<u32> script_buttons{0};
  std::atomic<s32> script_stick{-1};
  std::atomic<s32> script_rstick{-1};  // the right stick, same encoding
  std::atomic<bool> script_through_frontend{false};  // ps3-run --virtual-pad: the front end reads the two above
  const std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();  // pad script times are relative to this
  Kernel kernel;
  Dispatch dispatch;
  Hle hle;
  std::unique_ptr<Gpu> gpu;
  struct Libs;  // library state (libs.hpp)
  std::unique_ptr<Libs> libs;

  // Maps the fixed regions, mounts the guest file systems, registers every HLE function. False + message on failure.
  bool init(std::string& err);

  // The translated program: module descriptors (ps3gen_modules) and the loader that maps their files.
  void set_modules(const PS3ModuleDesc* const* mods, size_t count);
  void set_module_mapper(ModuleMapper m) { mapper_ = std::move(m); }
  std::vector<std::unique_ptr<LoadedModule>>& modules() { return modules_; }
  LoadedModule* find_module_by_name(const std::string& name);
  LoadedModule* find_module_by_path(const std::string& guest_path);
  LoadedModule* find_module_by_id(u32 id);

  // Maps a module (idempotent), resolves its imports and makes its exports visible; the guest asked for it (sys_prx_load_module)
  // or it is the executable.
  bool load_module(LoadedModule& m, std::string& err);
  // Runs the module's start function on the calling guest thread.
  s32 start_module(LoadedModule& m, PPCContext& ctx, u64 args, ea_t argp);

  // Starts the executable on a new main guest thread (sys_process_param honoured) and blocks until the process exits.
  // Returns the exit status given to sys_process_exit.
  int run_main(const std::vector<std::string>& argv);

  // Process exit: runs the exit hook, then terminates the process (a test replaces the handler to throw instead).
  [[noreturn]] void exit_process(int status);
  void set_exit_handler(std::function<void(int)> h) { exit_handler_ = std::move(h); }

  // Host -> guest call on an auxiliary thread context (callbacks from the GPU, audio, timer threads).
  u64 call_guest_async(ea_t opd, u64 a0 = 0, u64 a1 = 0, u64 a2 = 0, u64 a3 = 0);

  // Registration of a game module's functions into the dispatch table.
  void register_module_functions(const PS3ModuleDesc& d);

  // sys_tty_write / console_write output, one call per write (default: stderr).
  std::function<void(const std::string&)> tty_sink;

  // Text report: syscalls issued, HLE functions called most (library, name, NID, calls), imports nobody implements.
  // Racy guest call stack (lr + back chain) of a guest thread, for --sample.
  std::string guest_stack(u64 tid);
  std::string report(size_t top = 200);

  std::string game_title_id() const { return title_id_; }
  s32 system_language() const;      // cfg.language, or the region default
  s32 enter_button_assign() const;  // cfg.enter_button, or the region default
  void set_title_id(const std::string& t) { title_id_ = t; }
  u64 syscall_count() const { return syscalls_.load(); }
  std::atomic<u64>& syscall_counter() { return syscalls_; }

 private:
  bool resolve_imports(LoadedModule& m);
  ModuleMapper mapper_;
  std::vector<std::unique_ptr<LoadedModule>> modules_;
  std::function<void(int)> exit_handler_;
  std::string title_id_;
  std::atomic<u64> syscalls_{0};
  u32 next_module_id_ = 0x25;
  std::mutex mod_m_;
};

// Reports guest memory faults (SIGSEGV / access violation inside the 4 GiB reservation) with the guest address and registers.
void install_fault_handler();

inline Runtime& rt() { return Runtime::get(); }

// Calls the guest function whose descriptor is at `opd` on `ctx` (the current guest thread) with up to 8 integer arguments and
// returns r3. r2 and lr are preserved. Usable from an HLE function (e.g. a callback from cellSysutilCheckCallback).
u64 call_guest(PPCContext& ctx, ea_t opd, u64 a0 = 0, u64 a1 = 0, u64 a2 = 0, u64 a3 = 0, u64 a4 = 0, u64 a5 = 0, u64 a6 = 0, u64 a7 = 0);

// Every syscall name known by number ("" when unused).
const char* syscall_name(u32 number);

}  // namespace ps3rt
