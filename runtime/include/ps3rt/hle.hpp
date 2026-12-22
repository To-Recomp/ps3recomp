// HLE registry: host implementations of library functions, registered by NID, and the guest-visible descriptors they get.
#pragma once
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "ps3rt/abi.hpp"
#include "ps3rt/memory.hpp"
#include "ps3rt/types.hpp"

namespace ps3rt {

class Runtime;

// Guest code lookup: entry address -> host function. Two-level table (64 KiB pages).
class Dispatch {
 public:
  Dispatch();
  ~Dispatch();
  Dispatch(const Dispatch&) = delete;
  Dispatch& operator=(const Dispatch&) = delete;
  void set(ea_t ea, PPCFunc* fn);
  PPCFunc* get(ea_t ea) const {
    PPCFunc** page = pages_[ea >> 16].load(std::memory_order_acquire);
    return page ? page[(ea & 0xFFFF) >> 2] : nullptr;
  }

 private:
  std::atomic<PPCFunc**>* pages_;  // 65536 entries
};


// Argument access for an HLE function / syscall: r3..r10 are the arguments, the result goes to r3.
struct Args {
  PPCContext& ctx;
  Memory& mem;
  u64 u64_(int i) const { return ctx.r[3 + i].u64; }
  u32 u32_(int i) const { return ctx.r[3 + i].u32; }
  s32 s32_(int i) const { return ctx.r[3 + i].s32; }
  s64 s64_(int i) const { return ctx.r[3 + i].s64; }
  ea_t ptr(int i) const { return ctx.r[3 + i].u32; }
  double f(int i) const { return ctx.f[1 + i].f64; }
};

// Return value helpers: an error code or status is returned sign extended (as lv2 does), a pointer/size zero extended.
inline u64 R(u32 code) { return static_cast<u64>(static_cast<s64>(static_cast<s32>(code))); }

using HleFn = u64 (*)(Args&);

// The guest memory of the running Runtime.
Memory& global_memory();

template <HleFn F>
void hle_thunk(PPCContext& ctx, uint8_t*) {
  Args a{ctx, global_memory()};
  ctx.r[3].u64 = F(a);
}

struct HleEntry {
  std::string library;
  std::string name;  // empty when the NID is not known by name
  u32 nid = 0;
  PPCFunc* fn = nullptr;
  std::string abort_reason;  // set for entries that abort loudly
  u32 entry_ea = 0;          // fake code address the descriptor points at
  u32 desc_ea = 0;           // guest address of {entry, toc=0}
  bool is_variable = false;
  u32 var_ea = 0;
  void* aux = nullptr;  // implementation data (e.g. the syscall a wrapper forwards to)
  std::atomic<u64> calls{0};
};

class Hle {
 public:
  static constexpr ea_t kDescBase = 0x0F000000;   // descriptors {entry, toc}, 8 bytes each
  static constexpr u32 kDescSize = 0x00100000;
  static constexpr ea_t kEntryBase = 0x0F100000;  // fake entry addresses (never read), 4 bytes apart
  static constexpr u32 kEntrySize = 0x00100000;
  static constexpr ea_t kVarBase = 0x0F200000;    // HLE variables
  static constexpr u32 kVarSize = 0x00100000;

  Hle(Memory& mem, Dispatch& dispatch) : mem_(mem), dispatch_(dispatch), vars_(kVarBase, kVarSize), entry_table_(kEntrySize / 4) {}

  // Registers a function under its public name (the NID is computed). Replaces an earlier registration of the same NID.
  void add(const char* library, const char* name, PPCFunc* fn);
  // Registers a function that aborts with `reason` when called (an unimplemented but known library function).
  void add_abort(const char* library, const char* name, const char* reason);
  // By NID only (ps3rt_register_hle).
  void add_nid(const char* library, u32 nid, PPCFunc* fn);
  // A data export (e.g. sys_prx_version) of `size` bytes, zero filled, optionally initialised by the caller through the address.
  ea_t add_variable(const char* library, const char* name, u32 size);

  // Descriptor address for the import (library, nid): a registered function, a variable, or a trap entry that aborts with the
  // unresolved NID when called. Allocates guest descriptors as needed.
  ea_t resolve_function(const std::string& library, u32 nid);
  ea_t resolve_variable(const std::string& library, u32 nid);

  // Lock free: called on every library call.
  HleEntry* by_entry(ea_t entry_ea) const {
    const u32 i = (entry_ea - kEntryBase) >> 2;
    return i < entry_table_.size() ? entry_table_[i].load(std::memory_order_acquire) : nullptr;
  }
  HleEntry* by_nid(u32 nid);
  std::string name_of(u32 nid) const;
  void load_names(const std::string& path);  // one function name per line (config/nids.txt); adds names for log output
  void add_name(const std::string& name);
  size_t registered_count() const;
  std::vector<const HleEntry*> unresolved() const;
  // Every entry that was called at least once, most called first.
  std::vector<const HleEntry*> call_stats() const;  // trap entries created for imports nobody implements

 private:
  HleEntry* make_entry(const std::string& library, u32 nid);
  Memory& mem_;
  Dispatch& dispatch_;
  mutable std::mutex m_;
  std::unordered_map<u32, std::unique_ptr<HleEntry>> by_nid_;
  std::unordered_map<u32, std::string> names_;
  RangeAllocator vars_;
  std::vector<std::atomic<HleEntry*>> entry_table_;
  u32 next_desc_ = 0;
  u32 next_entry_ = 0;
  std::vector<HleEntry*> unresolved_;
};

// The PPCFunc used for every aborting entry; finds its entry through ctx.user[3] (set by ps3rt_call_indirect).
void hle_abort_thunk(PPCContext& ctx, uint8_t* base);

}  // namespace ps3rt

// Registers `function` (u64 function(Args&)) under its own name: HLE_ADD(hle, "sysPrxForUser", sys_lwmutex_create).
#define HLE_ADD(hle, lib, function) (hle).add(lib, #function, &::ps3rt::hle_thunk<function>)
