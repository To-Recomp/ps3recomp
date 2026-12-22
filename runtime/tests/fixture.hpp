// Test fixture: a Runtime on a temporary directory and helpers to build fake guest code and call syscalls / HLE functions the way
// translated code does.
#pragma once
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>

#include "check.hpp"
#include "ps3rt/nid.hpp"
#include "ps3rt/runtime.hpp"

namespace ps3rt {

struct TestRuntime {
  std::filesystem::path root;
  std::unique_ptr<Runtime> rt;
  ea_t scratch = 0;       // 1 MiB of guest memory for the tests
  u32 scratch_used = 0;
  ea_t code_next = 0x00020000;  // fake function entries
  std::atomic<u64> next_stack{0};

  explicit TestRuntime(const char* name) {
    root = std::filesystem::temp_directory_path() / (std::string("ps3rt_test_") + name + "_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root / "bdvd" / "PS3_GAME" / "USRDIR");
    Config cfg;
    cfg.bdvd_dir = (root / "bdvd").string();
    cfg.game_dir = (root / "bdvd" / "PS3_GAME").string();
    cfg.user_dir = (root / "user").string();
    rt.reset(new Runtime(cfg));
    std::string err;
    if (!rt->init(err)) {
      std::fprintf(stderr, "Runtime::init failed: %s\n", err.c_str());
      std::exit(2);
    }
    scratch = rt->kernel.user_mem.alloc(0x100000, 0x100000);
    rt->mem.map(scratch, 0x100000);
    rt->mem.map(0x00020000, 0x10000);  // function descriptors
    rt->mem.map(0x00030000, 0x1000);
  }
  ~TestRuntime() {
    rt.reset();
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
  }

  Memory& mem() { return rt->mem; }

  // `size` bytes of scratch guest memory, 16 byte aligned.
  ea_t alloc(u32 size) {
    const ea_t p = scratch + scratch_used;
    scratch_used += (size + 15) & ~15u;
    return p;
  }
  ea_t str(const std::string& s) {
    const ea_t p = alloc(static_cast<u32>(s.size()) + 1);
    mem().write_cstr(p, s);
    return p;
  }

  // Registers a hand-written guest function and returns the address of its descriptor.
  ea_t func(PPCFunc* fn, u32 toc = 0x1234) {
    const ea_t entry = code_next;
    code_next += 4;
    rt->dispatch.set(entry, fn);
    const ea_t desc = alloc(8);
    mem().w32(desc, entry);
    mem().w32(desc + 4, toc);
    return desc;
  }

  // A context that can issue syscalls from the calling host thread (the calling thread is not a guest thread).
  struct Ctx {
    std::unique_ptr<PPCContext> c;
    ea_t stack;
  };
  Ctx make_ctx() {
    Ctx x;
    x.c.reset(new PPCContext());
    std::memset(static_cast<void*>(x.c.get()), 0, sizeof(PPCContext));
    x.stack = rt->kernel.stacks.alloc(0x10000, 0x10000);
    mem().map(x.stack, 0x10000);
    x.c->r[1].u64 = x.stack + 0x10000 - 0x100;
    x.c->poll = 4096;
    return x;
  }

  // sc: syscall by name, returns r3 (signed 32 bit view as the guest sees error codes).
  u64 sc(Ctx& x, const char* name, u64 a0 = 0, u64 a1 = 0, u64 a2 = 0, u64 a3 = 0, u64 a4 = 0, u64 a5 = 0, u64 a6 = 0, u64 a7 = 0) {
    u32 num = 0;
    for (u32 n = 1; n < 1024; ++n)
      if (std::string(syscall_name(n)) == name) num = n;
    if (!num) {
      std::fprintf(stderr, "no syscall named %s\n", name);
      std::exit(2);
    }
    PPCContext& c = *x.c;
    c.r[11].u64 = num;
    c.r[3].u64 = a0; c.r[4].u64 = a1; c.r[5].u64 = a2; c.r[6].u64 = a3;
    c.r[7].u64 = a4; c.r[8].u64 = a5; c.r[9].u64 = a6; c.r[10].u64 = a7;
    ps3rt_syscall(c, mem().base());
    return c.r[3].u64;
  }

  // Calls an HLE function (library, name) like the import thunk path does.
  u64 hle(Ctx& x, const char* name, u64 a0 = 0, u64 a1 = 0, u64 a2 = 0, u64 a3 = 0, u64 a4 = 0, u64 a5 = 0, u64 a6 = 0, u64 a7 = 0) {
    HleEntry* e = rt->hle.by_nid(nid_of(name));
    if (!e) {
      std::fprintf(stderr, "no HLE function %s\n", name);
      std::exit(2);
    }
    PPCContext& c = *x.c;
    c.r[3].u64 = a0; c.r[4].u64 = a1; c.r[5].u64 = a2; c.r[6].u64 = a3;
    c.r[7].u64 = a4; c.r[8].u64 = a5; c.r[9].u64 = a6; c.r[10].u64 = a7;
    ps3rt_call_indirect(c, mem().base(), e->entry_ea);
    return c.r[3].u64;
  }
};

inline u32 E(u32 code) { return code; }  // readability: error code literal

}  // namespace ps3rt
