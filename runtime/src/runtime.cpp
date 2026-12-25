#include "ps3rt/runtime.hpp"
#include "ps3rt/profile.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <signal.h>
#include <ucontext.h>
#include <unistd.h>
#endif

#include "internal.hpp"
#include "libs.hpp"
#include "spu_rt.hpp"
#include "watch.hpp"

namespace ps3rt {

namespace {
Runtime* g_runtime = nullptr;

std::string lower(std::string s) {
  for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}
std::string basename_of(const std::string& p) {
  const size_t i = p.find_last_of("/\\");
  return i == std::string::npos ? p : p.substr(i + 1);
}
}  // namespace

#if defined(_WIN32)
namespace {
LONG WINAPI fault_filter(EXCEPTION_POINTERS* ep) {
  if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_SINGLE_STEP) {
    watch_step_done();
    ep->ContextRecord->EFlags &= ~0x100u;
    return EXCEPTION_CONTINUE_EXECUTION;
  }
  if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
  Runtime* r = Runtime::try_get();
  const u64 addr = ep->ExceptionRecord->ExceptionInformation[1];
  if (const int w = watch_fault(addr, ep->ExceptionRecord->ExceptionInformation[0] == 1, true)) {
    if (w == 2) ep->ContextRecord->EFlags |= 0x100;  // single-step this instruction
    return EXCEPTION_CONTINUE_EXECUTION;
  }
  const u64 base = r ? reinterpret_cast<u64>(r->mem.base()) : 0;
  PPCContext* c = current_guest_context();
  if (r && addr - base < Memory::kSize)
    std::fprintf(stderr, "[ps3rt FATAL] guest memory fault at guest address 0x%08llx (thread 0x%x, lr=0x%llx, r1=0x%llx r3=0x%llx r4=0x%llx)\n",
                 static_cast<unsigned long long>(addr - base), c ? c->thread_id : 0, c ? static_cast<unsigned long long>(c->lr) : 0ull,
                 c ? static_cast<unsigned long long>(c->r[1].u64) : 0ull, c ? static_cast<unsigned long long>(c->r[3].u64) : 0ull,
                 c ? static_cast<unsigned long long>(c->r[4].u64) : 0ull);
  if (r && addr - base < Memory::kSize) std::fprintf(stderr, "%s", guest_backtrace(r->mem, c).c_str());
  return EXCEPTION_CONTINUE_SEARCH;
}
}  // namespace
void install_fault_handler() { AddVectoredExceptionHandler(1, fault_filter); }
#else
namespace {
#if defined(__linux__) && defined(__x86_64__)
void trap_signal(int, siginfo_t*, void* uc) {
  watch_step_done();
  static_cast<ucontext_t*>(uc)->uc_mcontext.gregs[REG_EFL] &= ~0x100ull;
}
#endif
void fault_signal(int sig, siginfo_t* si, void* uc) {
  Runtime* r = Runtime::try_get();
  const u64 addr = reinterpret_cast<u64>(si->si_addr);
#if defined(__linux__) && defined(__x86_64__)
  if (sig == SIGSEGV) {
    ucontext_t* u = static_cast<ucontext_t*>(uc);
    if (const int w = watch_fault(addr, (u->uc_mcontext.gregs[REG_ERR] & 2) != 0, true)) {
      if (w == 2) u->uc_mcontext.gregs[REG_EFL] |= 0x100;  // single-step the faulting instruction
      return;
    }
  }
#else
  (void)uc;
  if (sig == SIGSEGV && watch_fault(addr, false, false) == 1) return;
#endif
  const u64 base = r ? reinterpret_cast<u64>(r->mem.base()) : 0;
  PPCContext* c = current_guest_context();
  char buf[320];
  int n;
  if (r && addr - base < Memory::kSize)
    n = std::snprintf(buf, sizeof buf, "[ps3rt FATAL] guest memory fault at guest address 0x%08llx (thread 0x%x, lr=0x%llx, r1=0x%llx r3=0x%llx r4=0x%llx)\n",
                      static_cast<unsigned long long>(addr - base), c ? c->thread_id : 0, c ? static_cast<unsigned long long>(c->lr) : 0ull,
                      c ? static_cast<unsigned long long>(c->r[1].u64) : 0ull, c ? static_cast<unsigned long long>(c->r[3].u64) : 0ull,
                      c ? static_cast<unsigned long long>(c->r[4].u64) : 0ull);
  else
    n = std::snprintf(buf, sizeof buf, "[ps3rt FATAL] signal %d at host address %p (not guest memory)\n", sig, si->si_addr);
  if (n > 0) { ssize_t w = ::write(2, buf, static_cast<size_t>(n)); (void)w; }
  if (r && addr - base < Memory::kSize) std::fprintf(stderr, "%s", guest_backtrace(r->mem, c).c_str());
  if (r && r->cfg.crash_report) std::fprintf(stderr, "\n--- run report ---\n%s", r->report().c_str());
  signal(sig, SIG_DFL);  // let the default action produce the core dump / exit status
}
}  // namespace
void install_fault_handler() {
  struct sigaction sa;
  std::memset(&sa, 0, sizeof sa);
  sa.sa_sigaction = fault_signal;
  sa.sa_flags = SA_SIGINFO | SA_NODEFER;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGSEGV, &sa, nullptr);
  sigaction(SIGBUS, &sa, nullptr);
#if defined(__linux__) && defined(__x86_64__)
  struct sigaction st;
  std::memset(&st, 0, sizeof st);
  st.sa_sigaction = trap_signal;
  st.sa_flags = SA_SIGINFO | SA_NODEFER;
  sigemptyset(&st.sa_mask);
  sigaction(SIGTRAP, &st, nullptr);
#endif
}
#endif

Memory& global_memory() { return Runtime::get().mem; }

Runtime& Runtime::get() {
  if (!g_runtime) fatal("Runtime::get() without a Runtime");
  return *g_runtime;
}
Runtime* Runtime::try_get() { return g_runtime; }

Runtime::Runtime(const Config& c) : cfg(c), kernel(mem), hle(mem, dispatch), gpu(new AbortingGpu) {
  install_fault_handler();
  g_runtime = this;
  set_fatal_context([this] { return guest_backtrace(mem, current_guest_context()); });
  libs.reset(new Libs());
  for (int i = 1; i < 7; ++i) libs->pad.pad[i].connected = false;  // one pad in port 0
}

Runtime::~Runtime() {
  shutdown_spu();
  if (gpu) gpu->shutdown();
  if (g_runtime == this) g_runtime = nullptr;
}

bool Runtime::init(std::string& err) {
  if (!mem.valid()) {
    err = "cannot reserve 4 GiB of address space for the guest";
    return false;
  }
  // The module prologue of the game's PRX reads and counts at absolute addresses 0x34 / 0x38 (a compiler-emitted reference to a
  // weak symbol resolved to 0); the process has a readable, writable, zero first page.
  mem.map(0, 0x1000);
  mem.map(Hle::kDescBase, Hle::kDescSize);
  mem.map(Hle::kVarBase, Hle::kVarSize);
  mem.map(map::kLibcHeap, map::kLibcHeapSize);
  libs->libc.heap.init(map::kLibcHeap, map::kLibcHeapSize);

  namespace fs = std::filesystem;
  std::error_code ec;
  if (!cfg.bdvd_dir.empty()) vfs.mount("/dev_bdvd", cfg.bdvd_dir, true);
  const std::string app_home = !cfg.app_home_dir.empty() ? cfg.app_home_dir : (cfg.game_dir.empty() ? "" : cfg.game_dir + "/USRDIR");
  if (!app_home.empty()) vfs.mount("/app_home", app_home, true);
  if (cfg.user_dir.empty()) {
    err = "Config::user_dir is required (hdd0, hdd1 and flash live below it)";
    return false;
  }
  for (const char* d : {"hdd0", "hdd1", "flash", "hdd0/game", "hdd0/home/00000001", "hdd0/tmp", "hdd1/caches", "usb000"}) fs::create_directories(fs::path(cfg.user_dir) / d, ec);
  vfs.mount("/dev_hdd0", fs::path(cfg.user_dir) / "hdd0", false);
  vfs.mount("/dev_hdd1", fs::path(cfg.user_dir) / "hdd1", false);
  vfs.mount("/dev_flash", fs::path(cfg.user_dir) / "flash", false);
  vfs.mount("/dev_usb000", fs::path(cfg.user_dir) / "usb000", false);
  vfs.mount("/host_root", fs::path(cfg.user_dir) / "hdd1", false);  // some titles probe it; it stays inside the user dir

  // The game looks for X.SPRX (encrypted on the disc); the player supplies the plain X.prx of a translated module.
  vfs.set_fallback([this](const std::string& guest, fs::path& host) {
    const std::string base = basename_of(guest);
    const size_t dot = base.rfind('.');
    if (dot == std::string::npos || lower(base.substr(dot)) != ".sprx") return false;
    LoadedModule* m = find_module_by_name(base.substr(0, dot));
    if (!m) return false;
    host = fs::path(cfg.game_dir) / m->desc->file;
    return true;
  });
  register_libs(*this);
  register_syscalls_process(*this);
  register_syscalls_sync(*this);
  register_syscalls_fs(*this);
  register_syscalls_spu(*this);
  if (!cfg.nids_file.empty()) hle.load_names(cfg.nids_file);
  libs->game_init(*this);
  if (cfg.trace_fs) vfs.trace = [](const std::string& m) { log(LogLevel::Info, "[fs] %s", m.c_str()); };
  for (const auto& w : cfg.watches)
    if (!watch_add(*this, w.first, w.second)) {
      err = format("--watch 0x%08x:0x%x is not mapped guest memory", w.first, w.second);
      return false;
    }
  return true;
}

void Runtime::register_module_functions(const PS3ModuleDesc& d) {
  for (size_t i = 0; i < d.func_count; ++i) dispatch.set(d.funcs[i].guest, d.funcs[i].host);
}

void Runtime::set_modules(const PS3ModuleDesc* const* mods, size_t count) {
  std::lock_guard<std::mutex> lk(mod_m_);
  for (size_t i = 0; i < count; ++i) {
    auto m = std::make_unique<LoadedModule>();
    m->desc = mods[i];
    register_module_functions(*mods[i]);
    modules_.push_back(std::move(m));
  }
}

LoadedModule* Runtime::find_module_by_name(const std::string& name) {
  std::lock_guard<std::mutex> lk(mod_m_);
  for (auto& m : modules_)
    if (lower(m->desc->name) == lower(name)) return m.get();
  return nullptr;
}

LoadedModule* Runtime::find_module_by_path(const std::string& guest_path) {
  auto stem = [](const std::string& p) {  // file name without extension, lower case: X.SPRX, x.prx and x all name module X
    std::string b = lower(basename_of(p));
    const size_t d = b.rfind('.');
    return d == std::string::npos ? b : b.substr(0, d);
  };
  const std::string want = stem(guest_path);
  std::lock_guard<std::mutex> lk(mod_m_);
  for (auto& m : modules_)
    if (stem(m->desc->file) == want) return m.get();
  return nullptr;
}

LoadedModule* Runtime::find_module_by_id(u32 id) {
  std::lock_guard<std::mutex> lk(mod_m_);
  for (auto& m : modules_)
    if (m->id == id && m->loaded) return m.get();
  return nullptr;
}

bool Runtime::resolve_imports(LoadedModule& m) {
  // Real exports of loaded modules win over HLE. Called again when another module is loaded so that an import that fell back
  // to HLE (or to an aborting trap) is upgraded.
  for (size_t i = 0; i < m.image.imports.size(); ++i) {
    const ModImport& imp = m.image.imports[i];
    const ModExport* found = nullptr;
    for (auto& o : modules_) {
      if (!o->loaded) continue;
      for (const ModExport& ex : o->image.exports)
        if (ex.nid == imp.nid && ex.is_variable == imp.is_variable) {
          found = &ex;
          break;
        }
      if (found) break;
    }
    ea_t target;
    if (found) {
      target = found->addr;
    } else if (imp.is_variable) {
      target = hle.resolve_variable(imp.library, imp.nid);
    } else {
      target = hle.resolve_function(imp.library, imp.nid);
    }
    mem.w32(imp.stub_slot, target);
    // A variable (or an imported function whose address is taken) is reached through fields of the code and data that hold its
    // address: patch them as lv2 does when it binds the import (ps3-gen patched the translated code the same way for imports that a
    // game module exports).
    for (const ModImportRef& r : imp.refs) {
      const u32 value = target + r.addend;
      switch (r.type) {
        case 1: mem.w32(r.addr, value); break;
        case 4: mem.w16(r.addr, static_cast<u16>(value)); break;
        case 5: mem.w16(r.addr, static_cast<u16>(value >> 16)); break;
        case 6: mem.w16(r.addr, static_cast<u16>((value >> 16) + ((value & 0x8000) ? 1 : 0))); break;
        case 57: mem.w16(r.addr, static_cast<u16>((mem.r16(r.addr) & 3) | (value & 0xFFFC))); break;
        default: fatal("module import %s NID 0x%08x: unknown import reference type %u", imp.library.c_str(), imp.nid, r.type);
      }
    }
  }
  return true;
}

bool Runtime::load_module(LoadedModule& m, std::string& err) {
  std::lock_guard<std::mutex> lk(mod_m_);
  if (!m.mapped) {
    if (!mapper_) {
      err = "no module mapper installed";
      return false;
    }
    mem.map(m.desc->base, m.desc->size);
    if (!mapper_(*m.desc, cfg.game_dir, mem, m.image, err)) return false;
    m.mapped = true;
  }
  if (!m.loaded) {
    m.loaded = true;
    if (m.desc->kind != PS3_MODULE_EXEC && m.id == 0) m.id = next_module_id_++;
    if (m.desc->kind == PS3_MODULE_EXEC) m.id = 0x1;
  }
  for (auto& o : modules_)
    if (o->loaded) resolve_imports(*o);
  return true;
}

s32 Runtime::start_module(LoadedModule& m, PPCContext& ctx, u64 args, ea_t argp) {
  if (m.started) return 0;
  m.started = true;
  if (!m.image.start_opd) return 0;
  // lv2 hands the start entry to the module's prologue, which runs the static constructors and then module_start(args, argp).
  log(LogLevel::Info, "start module %s: %s", m.desc->name, m.image.prologue_opd ? "prologue + start" : "start only (no module_prologue export)");
  if (m.image.prologue_opd) return static_cast<s32>(call_guest(ctx, m.image.prologue_opd, m.image.start_opd, args, argp));
  return static_cast<s32>(call_guest(ctx, m.image.start_opd, args, argp));
}

u64 call_guest(PPCContext& ctx, ea_t opd, u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5, u64 a6, u64 a7) {
  Runtime& R = Runtime::get();
  const u64 saved_r1 = ctx.r[1].u64, saved_r2 = ctx.r[2].u64, saved_lr = ctx.lr;
  ctx.r[1].u64 = (saved_r1 - 0x100) & ~0xFull;
  const u32 entry = R.mem.r32(opd);
  ctx.r[2].u64 = R.mem.r32(opd + 4);
  ctx.r[3].u64 = a0; ctx.r[4].u64 = a1; ctx.r[5].u64 = a2; ctx.r[6].u64 = a3;
  ctx.r[7].u64 = a4; ctx.r[8].u64 = a5; ctx.r[9].u64 = a6; ctx.r[10].u64 = a7;
  ctx.lr = 0;
  ps3rt_call_indirect(ctx, R.mem.base(), entry);
  const u64 r3 = ctx.r[3].u64;
  ctx.r[1].u64 = saved_r1;
  ctx.r[2].u64 = saved_r2;
  ctx.lr = saved_lr;
  return r3;
}

u64 Runtime::call_guest_async(ea_t opd, u64 a0, u64 a1, u64 a2, u64 a3) {
  // One auxiliary context (and stack) per calling host thread.
  struct Aux {
    std::unique_ptr<PPCContext> ctx;
    ea_t stack = 0;
    ~Aux() {
      if (Runtime* r = Runtime::try_get()) {
        if (stack) r->kernel.stacks.free(stack);
      }
    }
  };
  static thread_local Aux aux;
  if (!aux.ctx) {
    aux.ctx.reset(new PPCContext());
    std::memset(static_cast<void*>(aux.ctx.get()), 0, sizeof(PPCContext));
    aux.stack = kernel.stacks.alloc(0x40000, 0x10000);
    if (!aux.stack) fatal("no stack space for an auxiliary guest context");
    mem.map(aux.stack, 0x40000);
    aux.ctx->r[1].u64 = aux.stack + 0x40000 - 0x80;
    aux.ctx->r[13].u64 = libs->main_tls;
    aux.ctx->poll = 4096;
  }
  return call_guest(*aux.ctx, opd, a0, a1, a2, a3);
}

int Runtime::run_main(const std::vector<std::string>& argv) {
  LoadedModule* exe = nullptr;
  for (auto& m : modules_)
    if (m->desc->kind == PS3_MODULE_EXEC) exe = m.get();
  if (!exe) {
    log(LogLevel::Error, "no executable module in the translated program");
    return 2;
  }
  std::string err;
  if (!load_module(*exe, err)) {
    log(LogLevel::Error, "cannot load %s: %s", exe->desc->name, err.c_str());
    return 2;
  }
  // argv/envp strings are placed at the top of the main stack.
  const u32 stack_size = std::max<u32>(param.primary_stacksize, 0x100000);
  u32 e = 0;
  auto t = kernel.create_thread(0, 0, 0, param.primary_prio, stack_size, 0, "main_thread", &e);
  if (!t) {
    log(LogLevel::Error, "cannot create the main thread (0x%08x)", e);
    return 2;
  }
  const ea_t top = t->stack_addr + t->stack_size;
  ea_t sp = top - 0x1000;  // string and pointer area above the initial frame
  std::vector<ea_t> ptrs;
  ea_t str = top - 0x10;
  for (auto it = argv.rbegin(); it != argv.rend(); ++it) {
    str -= static_cast<ea_t>(it->size() + 1);
    mem.write_cstr(str, *it);
    ptrs.insert(ptrs.begin(), str);
  }
  const ea_t argv_ea = sp;
  for (size_t i = 0; i < ptrs.size(); ++i) mem.w32(argv_ea + static_cast<u32>(i) * 4, ptrs[i]);
  mem.w32(argv_ea + static_cast<u32>(ptrs.size()) * 4, 0);
  const ea_t envp_ea = argv_ea + static_cast<u32>(ptrs.size() + 1) * 4;
  mem.w32(envp_ea, 0);
  sp = (str - 0x100) & ~0xFu;
  // The main thread is the only one that starts at a function entry instead of a descriptor: build a descriptor for it.
  const ea_t desc = kernel.user_mem.alloc(0x10000, 0x10000);
  mem.map(desc, 0x10000);
  mem.w32(desc, exe->desc->entry);
  mem.w32(desc + 4, exe->desc->toc);
  t->entry_opd = desc;
  t->arg0 = argv.size();
  t->arg1 = argv_ea;
  t->initial_sp = sp;
  // Registers at process start (as the loader gives them): r3 argc, r4 argv, r5 envp, r6 envc, r7 main thread id, r8..r10 TLS image
  // address / file size / memory size, r12 malloc page size. The thread body only sets r3 and r4.
  PPCContext& pc = *t->ctx;
  pc.r[5].u64 = envp_ea;
  pc.r[6].u64 = 0;
  pc.r[7].u64 = t->id;
  pc.r[8].u64 = exe->image.tls_addr;
  pc.r[9].u64 = exe->image.tls_filesz;
  pc.r[10].u64 = exe->image.tls_memsz;
  pc.r[12].u64 = param.malloc_pagesize;
  if (kernel.start_thread(t->id) != 0) {
    log(LogLevel::Error, "cannot start the main thread");
    return 2;
  }
  u64 code = 0;
  kernel.join_thread(t->id, &code);
  return static_cast<int>(code);
}

std::string Runtime::guest_stack(u64 tid) {
  auto t = kernel.thread(tid);
  return t && t->ctx ? guest_backtrace(mem, t->ctx.get()) : std::string("(no such thread)\n");
}

std::string Runtime::report(size_t top) {
  std::string out = format("syscalls issued: %llu, guest threads alive: %zu\n", static_cast<unsigned long long>(syscalls_.load()),
                           kernel.thread_count());
  const auto stats = hle.call_stats();
  out += format("library functions called: %zu distinct\n", stats.size());
  size_t n = 0;
  for (const HleEntry* e : stats) {
    if (n++ >= top) break;
    out += format("  %8llu  %s::%s  (NID 0x%08x)%s\n", static_cast<unsigned long long>(e->calls.load()), e->library.c_str(),
                  e->name.empty() ? "?" : e->name.c_str(), e->nid, e->abort_reason.empty() ? "" : "  [aborts]");
  }
  const auto un = hle.unresolved();
  out += format("imports with no implementation: %zu\n", un.size());
  for (const HleEntry* e : un)
    out += format("  %s::%s (NID 0x%08x)%s\n", e->library.c_str(), e->name.empty() ? "?" : e->name.c_str(), e->nid,
                  e->calls.load() ? "  CALLED" : "");
  if (const char* d = std::getenv("PS3RT_TRACE_DUMP")) out += trace_ring_dump_all(static_cast<u32>(std::strtoul(d, nullptr, 0)));
  return out;
}

void Runtime::exit_process(int status) {
  if (status != 0) {
    log(LogLevel::Error, "process exit with status %d", status);
    std::fprintf(stderr, "%s", guest_backtrace(mem, current_guest_context()).c_str());
  }
  kernel.request_shutdown();
  shutdown_spu();
  if (exit_handler_) {
    exit_handler_(status);
    throw ThreadExit{static_cast<u64>(status)};
  }
  std::fflush(stdout);
  std::fflush(stderr);
  std::_Exit(status);
}

}  // namespace ps3rt

// ---- global ABI entry points (abi.hpp) ----

using namespace ps3rt;

void ps3rt_call_indirect(PPCContext& ctx, uint8_t* base, uint32_t ea) {
  Runtime& R = Runtime::get();
  PPCFunc* fn = R.dispatch.get(ea);
  if (PS3RT_UNLIKELY(!fn))
    fatal("no function at 0x%08x (called from lr=0x%llx, r2=0x%llx, thread 0x%x; r3..r8 = 0x%llx 0x%llx 0x%llx 0x%llx 0x%llx 0x%llx)", ea,
          static_cast<unsigned long long>(ctx.lr), static_cast<unsigned long long>(ctx.r[2].u64), ctx.thread_id,
          static_cast<unsigned long long>(ctx.r[3].u64), static_cast<unsigned long long>(ctx.r[4].u64),
          static_cast<unsigned long long>(ctx.r[5].u64), static_cast<unsigned long long>(ctx.r[6].u64),
          static_cast<unsigned long long>(ctx.r[7].u64), static_cast<unsigned long long>(ctx.r[8].u64));
  if (ea >= Hle::kEntryBase && ea < Hle::kEntryBase + Hle::kEntrySize) {
    HleEntry* e = R.hle.by_entry(ea);
    ctx.user[3] = reinterpret_cast<u64>(e);
    if (e) e->calls.fetch_add(1, std::memory_order_relaxed);
    if (R.cfg.log_hle && e)
      log(LogLevel::Info, "[hle] %s::%s(0x%llx, 0x%llx, 0x%llx, 0x%llx) lr=0x%llx", e->library.c_str(),
          e->name.empty() ? "?" : e->name.c_str(), static_cast<unsigned long long>(ctx.r[3].u64),
          static_cast<unsigned long long>(ctx.r[4].u64), static_cast<unsigned long long>(ctx.r[5].u64),
          static_cast<unsigned long long>(ctx.r[6].u64), static_cast<unsigned long long>(ctx.lr));
    if (e && !R.cfg.trace_hle.empty() && std::find(R.cfg.trace_hle.begin(), R.cfg.trace_hle.end(), e->name) != R.cfg.trace_hle.end()) {
      log(LogLevel::Info, "[hle] t%u %s(0x%llx, 0x%llx, 0x%llx, 0x%llx, 0x%llx, 0x%llx) lr=0x%llx", ctx.thread_id, e->name.c_str(),
          static_cast<unsigned long long>(ctx.r[3].u64), static_cast<unsigned long long>(ctx.r[4].u64), static_cast<unsigned long long>(ctx.r[5].u64),
          static_cast<unsigned long long>(ctx.r[6].u64), static_cast<unsigned long long>(ctx.r[7].u64), static_cast<unsigned long long>(ctx.r[8].u64),
          static_cast<unsigned long long>(ctx.lr));
      const u64 lr = ctx.lr;
      fn(ctx, base);
      log(LogLevel::Info, "[hle] t%u %s -> 0x%llx (lr=0x%llx)", ctx.thread_id, e->name.c_str(), static_cast<unsigned long long>(ctx.r[3].u64),
          static_cast<unsigned long long>(lr));
      return;
    }
  }
  if (PS3RT_UNLIKELY(profile_enabled()) && ea >= Hle::kEntryBase && ea < Hle::kEntryBase + Hle::kEntrySize) {
    HleEntry* e = R.hle.by_entry(ea);
    const unsigned lr = static_cast<unsigned>(ctx.lr);
    const u64 arg0 = ctx.r[3].u64;
    const auto t0 = std::chrono::steady_clock::now();
    fn(ctx, base);
    profile_call(e && !e->name.empty() ? e->name.c_str() : "hle?", lr, std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count(), arg0, ctx.r[3].u64);
    return;
  }
  fn(ctx, base);
}

void ps3rt_hle(PPCContext& ctx, uint8_t*, uint32_t id) {
  fatal("ps3rt_hle(id=%u) is not defined by this run-time (lr=0x%llx)", id, static_cast<unsigned long long>(ctx.lr));
}

void ps3rt_trap(PPCContext& ctx, uint8_t*, uint32_t address) {
  fatal("trap instruction at 0x%08x (thread 0x%x): the guest hit a tw/td that holds (a failed assertion or deliberate crash)", address,
        ctx.thread_id);
}

void ps3rt_unimplemented(PPCContext& ctx, uint32_t address, const char* what) {
  fatal("translated code reached an untranslated construct at 0x%08x: %s (thread 0x%x)", address, what, ctx.thread_id);
  std::abort();
}

void ps3rt_poll_slow(PPCContext& ctx, uint8_t*) {
  ctx.poll = 4096;
  Runtime* R = Runtime::try_get();
  if (R && R->kernel.shutting_down() && Kernel::current_thread()) throw ThreadExit{0};
}

void ps3rt_fence() { std::atomic_thread_fence(std::memory_order_seq_cst); }

uint64_t ps3rt_timebase() { return timebase_ticks(); }

void ps3rt_register_hle(const char* library, uint32_t nid, PPCFunc* fn) { Runtime::get().hle.add_nid(library, nid, fn); }
