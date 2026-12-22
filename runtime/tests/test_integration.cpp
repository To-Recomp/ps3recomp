// Fake guest program through the whole run-time path: module table, module mapper, import resolution (game export first, then HLE),
// PRX load and start through sysPrxForUser, a guest thread, process exit status, the run report and the abort of an unknown import.
#include <string>

#include "fixture.hpp"

using namespace ps3rt;

static TestRuntime* g_t;
static Memory& M() { return g_t->mem(); }

// ---- the "EXE" (base 0x10000) ----
constexpr ea_t kSlotTime = 0x1F000, kSlotBadd = 0x1F004, kSlotExit = 0x1F008, kSlotTcreate = 0x1F00C, kSlotLoad = 0x1F010,
               kSlotStart = 0x1F014, kSlotLwCreate = 0x1F018, kSlotLwLock = 0x1F01C, kSlotLwUnlock = 0x1F020;
constexpr ea_t kOut = 0x1F200, kPath = 0x1F300, kLw = 0x1F400, kAttr = 0x1F420, kTid = 0x1F440, kJoin = 0x1F448;

// The import thunk of translated code: lwz r12,slot; lwz r0,0(r12); lwz r2,4(r12); mtctr r0; bctr
static void thunk(PPCContext& ctx, uint8_t* base, ea_t slot) {
  const u32 desc = M().r32(slot);
  ctx.r[2].u64 = M().r32(desc + 4);
  ps3rt_call_indirect(ctx, base, M().r32(desc));
}
#define THUNK(name, slot) static void name(PPCContext& c, uint8_t* b) { thunk(c, b, slot); }
THUNK(t_time, kSlotTime)
THUNK(t_badd, kSlotBadd)
THUNK(t_exit, kSlotExit)
THUNK(t_tcreate, kSlotTcreate)
THUNK(t_load, kSlotLoad)
THUNK(t_start, kSlotStart)
THUNK(t_lwcreate, kSlotLwCreate)
THUNK(t_lwlock, kSlotLwLock)
THUNK(t_lwunlock, kSlotLwUnlock)

static void exe_worker(PPCContext& ctx, uint8_t*) { ctx.r[3].u64 = ctx.r[3].u64 * 2; }

static void exe_main(PPCContext& ctx, uint8_t* base) {
  M().w32(kOut + 0x20, static_cast<u32>(ctx.r[3].u64));  // argc
  M().w32(kOut + 0x24, static_cast<u32>(ctx.r[2].u64));  // toc of the executable
  ctx.r[3].u64 = 0;
  t_time(ctx, base);
  M().w64(kOut, ctx.r[3].u64);

  // b_add is a game export of the PRX that is not loaded yet: the import is a trap until the module is loaded
  const u32 before = M().r32(kSlotBadd);

  ctx.r[3].u64 = kPath; ctx.r[4].u64 = 0; ctx.r[5].u64 = 0;
  t_load(ctx, base);
  const u32 id = static_cast<u32>(ctx.r[3].u64);
  M().w32(kOut + 8, id);
  ctx.r[3].u64 = id; ctx.r[4].u64 = 0; ctx.r[5].u64 = 0; ctx.r[6].u64 = kOut + 0xC; ctx.r[7].u64 = 0; ctx.r[8].u64 = 0;
  t_start(ctx, base);
  M().w32(kOut + 0x10, M().r32(kSlotBadd) != before ? 1 : 0);  // the slot was rebound to the PRX export
  ctx.r[3].u64 = 1; ctx.r[4].u64 = 2;
  t_badd(ctx, base);
  M().w32(kOut + 0x14, static_cast<u32>(ctx.r[3].u64));

  // lwmutex round trip
  ctx.r[3].u64 = kLw; ctx.r[4].u64 = kAttr;
  t_lwcreate(ctx, base);
  ctx.r[3].u64 = kLw; ctx.r[4].u64 = 0;
  t_lwlock(ctx, base);
  ctx.r[3].u64 = kLw;
  t_lwunlock(ctx, base);

  // a joinable thread: its return value is the thread's exit status
  ctx.r[3].u64 = kTid; ctx.r[4].u64 = 0x11010 + 0x8000 * 0;  // descriptor of exe_worker (set by the mapper at 0x1E000)
  ctx.r[4].u64 = 0x1E000; ctx.r[5].u64 = 5; ctx.r[6].u64 = 1001; ctx.r[7].u64 = 0x10000; ctx.r[8].u64 = 1; ctx.r[9].u64 = 0;
  t_tcreate(ctx, base);
  M().w32(kOut + 0x18, static_cast<u32>(ctx.r[3].u64));
  ctx.r[11].u64 = 44;  // sys_ppu_thread_join
  ctx.r[3].u64 = M().r64(kTid);
  ctx.r[4].u64 = kJoin;
  ps3rt_syscall(ctx, base);

  ctx.r[3].u64 = 7;
  t_exit(ctx, base);  // sys_process_exit(7)
  M().w32(kOut + 0x1C, 0xDEAD);  // not reached
}

// ---- the "PRX" B (base 0x100000) ----
static void b_start(PPCContext& ctx, uint8_t*) {
  M().w32(0x1F100, 0xB00B);
  ctx.r[3].u64 = 0;
}
static void b_add(PPCContext& ctx, uint8_t*) { ctx.r[3].u64 = ctx.r[3].u32 + ctx.r[4].u32 + ctx.r[2].u32; }  // + the module's TOC

static const PS3FuncMapping kExeFuncs[] = {{0x11000, exe_main}, {0x11010, exe_worker}};
static const PS3FuncMapping kBFuncs[] = {{0x100100, b_add}, {0x100200, b_start}};
static const PS3ModuleDesc kExe = {"EXE", "USRDIR/EBOOT.elf", PS3_MODULE_EXEC, 0x10000, 0x20000, 0x11000, 0x8000, 0, 0, kExeFuncs, 2};
static const PS3ModuleDesc kB = {"B", "USRDIR/MODULE/B.prx", PS3_MODULE_PRX, 0x100000, 0x10000, 0, 0x5000, 0, 0, kBFuncs, 2};
static const PS3ModuleDesc* const kMods[] = {&kExe, &kB};

static int g_mapped = 0;

static bool fake_mapper(const PS3ModuleDesc& d, const std::string&, Memory& mem, ModuleImage& out, std::string&) {
  ++g_mapped;
  auto imp = [&](const char* lib, const char* name, ea_t slot) {
    ModImport i;
    i.library = lib;
    i.nid = nid_of(name);
    i.stub_slot = slot;
    out.imports.push_back(i);
  };
  if (d.kind == PS3_MODULE_EXEC) {
    mem.w32(0x1E000, 0x11010);  // descriptor of exe_worker
    mem.w32(0x1E004, 0x8000);
    mem.write_cstr(kPath, "/dev_bdvd/PS3_GAME/USRDIR/MODULE/B.prx");
    imp("sysPrxForUser", "sys_time_get_system_time", kSlotTime);
    imp("B", "b_add", kSlotBadd);
    // the program takes the address of b_add: fields the loader patches with the descriptor address when it binds the import
    out.imports.back().refs = {{0x1F200, 1, 0}, {0x1F204, 6, 0}, {0x1F206, 4, 0}};
    imp("sysPrxForUser", "sys_process_exit", kSlotExit);
    imp("sysPrxForUser", "sys_ppu_thread_create", kSlotTcreate);
    imp("sysPrxForUser", "sys_prx_load_module", kSlotLoad);
    imp("sysPrxForUser", "sys_prx_start_module", kSlotStart);
    imp("sysPrxForUser", "sys_lwmutex_create", kSlotLwCreate);
    imp("sysPrxForUser", "sys_lwmutex_lock", kSlotLwLock);
    imp("sysPrxForUser", "sys_lwmutex_unlock", kSlotLwUnlock);
    mem.w32(kAttr, 2);
    mem.w32(kAttr + 4, 0x20);
  } else {
    mem.w32(0x108000, 0x100100);  // descriptor of b_add
    mem.w32(0x108004, 0x5000);
    mem.w32(0x108010, 0x100200);  // module_start
    mem.w32(0x108014, 0x5000);
    ModExport e;
    e.library = "B";
    e.nid = nid_of("b_add");
    e.addr = 0x108000;
    out.exports.push_back(e);
    out.start_opd = 0x108010;
  }
  return true;
}

int main() {
  TestRuntime t("integration");
  g_t = &t;
  Memory& m = t.mem();
  m.map(0x1F000, 0x1000);  // data the fake program uses (inside the EXE image range, outside the two functions)
  Runtime& rt = *t.rt;
  rt.set_modules(kMods, 2);
  rt.set_module_mapper(fake_mapper);
  rt.set_exit_handler([](int) {});  // exit_process unwinds the guest thread instead of ending the process
  rt.param.primary_stacksize = 0x100000;

  const int status = rt.run_main({"/dev_bdvd/PS3_GAME/USRDIR/EBOOT.BIN"});
  CHECK_EQ(status, 7);                      // sys_process_exit(7) is the status of the process
  CHECK_EQ(g_mapped, 2);                    // EXE at start, B at sys_prx_load_module
  CHECK(m.r64(kOut) > 0);                   // sys_time_get_system_time
  CHECK_EQ(m.r32(kOut + 0x20), 1u);         // argc
  CHECK_EQ(m.r32(kOut + 0x24), 0x8000u);    // r2 = TOC of the executable at entry
  CHECK(m.r32(kOut + 8) != 0);              // module id from sys_prx_load_module
  CHECK_EQ(m.r32(kOut + 0xC), 0u);          // module_start result
  CHECK_EQ(m.r32(0x1F100), 0xB00Bu);        // module_start ran
  CHECK_EQ(m.r32(kOut + 0x10), 1u);         // the import of b_add was rebound when B was loaded
  CHECK_EQ(m.r32(kSlotBadd), 0x108000u);    // to the descriptor of the export, not an HLE entry
  CHECK_EQ(m.r32(0x1F200), 0x108000u);      // address-taken references of the import: ADDR32
  CHECK_EQ(m.r16(0x1F204), 0x0011u);        // ADDR16_HA (the low half 0x8000 rounds the high half up)
  CHECK_EQ(m.r16(0x1F206), 0x8000u);        // ADDR16_LO
  CHECK_EQ(m.r32(kOut + 0x14), 0x5003u);    // b_add(1, 2) + TOC 0x5000 of B: r2 came from the descriptor
  CHECK_EQ(m.r32(kOut + 0x18), 0u);         // sys_ppu_thread_create
  CHECK_EQ(m.r64(kJoin), 10ull);            // the thread returned 5 * 2
  CHECK_EQ(m.r32(kOut + 0x1C), 0u);         // code after sys_process_exit did not run
  CHECK(m.r32(kSlotTime) >= Hle::kDescBase && m.r32(kSlotTime) < Hle::kDescBase + Hle::kDescSize);  // HLE descriptors

  const std::string report = rt.report();
  CHECK(report.find("sysPrxForUser::sys_time_get_system_time") != std::string::npos);
  CHECK(report.find("sys_lwmutex_create") != std::string::npos);

  // an import nobody implements: resolved to a trap that names library, NID and the caller when it is called
  {
    std::string msg;
    set_fatal_handler([&](const std::string& s) {
      msg = s;
      throw ThreadExit{0};
    });
    const ea_t desc = rt.hle.resolve_function("libMissing", 0xDEADBEEF);
    auto x = t.make_ctx();
    x.c->lr = 0x12345;
    bool thrown = false;
    try {
      ps3rt_call_indirect(*x.c, m.base(), m.r32(desc));
    } catch (const ThreadExit&) {
      thrown = true;
    }
    set_fatal_handler(nullptr);
    CHECK(thrown);
    CHECK(msg.find("libMissing") != std::string::npos);
    CHECK(msg.find("0xdeadbeef") != std::string::npos);
    CHECK(msg.find("0x12345") != std::string::npos);
    CHECK(rt.report().find("libMissing::? (NID 0xdeadbeef)") != std::string::npos);
  }
  // a call to an address without a function: fatal with the address
  {
    std::string msg;
    set_fatal_handler([&](const std::string& s) {
      msg = s;
      throw ThreadExit{0};
    });
    auto x = t.make_ctx();
    try {
      ps3rt_call_indirect(*x.c, m.base(), 0x00012340);
    } catch (const ThreadExit&) {
    }
    set_fatal_handler(nullptr);
    CHECK(msg.find("no function at 0x00012340") != std::string::npos);
  }
  return TEST_RESULT();
}
