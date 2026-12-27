// Guest memory: one 4 GiB flat reservation, big-endian accessors for host code, range allocators.
#pragma once
#include <memory>
#include <atomic>
#include <cstddef>
#include <map>
#include <functional>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "ps3rt/types.hpp"

namespace ps3rt {

// First-fit allocator over a range of guest addresses. Does not touch the memory itself. Thread safe.
class RangeAllocator {
 public:
  RangeAllocator() = default;
  RangeAllocator(ea_t base, u32 size) { reset(base, size); }
  void reset(ea_t base, u32 size);
  // Returns 0 when no free range of `size` bytes (rounded up to `align`) with that alignment exists.
  ea_t alloc(u32 size, u32 align);
  // Allocates the exact range; false when any part is taken.
  bool alloc_fixed(ea_t addr, u32 size);
  // Frees a block returned by alloc; returns its size or 0 when `addr` is not the start of a block.
  u32 free(ea_t addr);
  u32 block_size(ea_t addr) const;
  u32 free_bytes() const;
  u32 total_bytes() const { return size_; }
  ea_t base() const { return base_; }

 private:
  mutable std::mutex m_;
  ea_t base_ = 0;
  u32 size_ = 0;
  std::map<ea_t, u32> free_;  // start -> size
  std::map<ea_t, u32> used_;
};

class Memory {
 public:
  static constexpr u64 kSize = 0x100000000ull;
  static constexpr u32 kPage = 0x1000;

  Memory();
  ~Memory();
  Memory(const Memory&) = delete;
  Memory& operator=(const Memory&) = delete;

  // Base of the reservation: host address of guest address 0. Generated code adds a guest effective address to it.
  u8* base() const { return base_; }
  bool valid() const { return base_ != nullptr; }

  // Makes [addr, addr+size) readable/writable (zero filled when first committed). Page granular; already mapped pages are kept.
  bool map(ea_t addr, u32 size);
  std::function<void(ea_t, u32)> on_map;  // called after every successful map() (debug watch points arm ranges as they appear)
  // Releases the pages (their content is lost).
  void unmap(ea_t addr, u32 size);
  // True when every byte of [addr, addr+size) is mapped. Lock free: the SPU DMA path asks millions of times a second.
  bool is_mapped(ea_t addr, u64 size) const;

  // Big-endian accessors for host code (the guest side uses the generated PPC_LOAD/PPC_STORE macros).
  u8 r8(ea_t a) const { return base_[a]; }
  u16 r16(ea_t a) const;
  u32 r32(ea_t a) const;
  u64 r64(ea_t a) const;
  void w8(ea_t a, u8 v) { base_[a] = v; }
  void w16(ea_t a, u16 v);
  void w32(ea_t a, u32 v);
  void w64(ea_t a, u64 v);

  void read(ea_t a, void* dst, std::size_t n) const;
  void write(ea_t a, const void* src, std::size_t n);
  void fill(ea_t a, u8 v, std::size_t n);
  // NUL terminated string, at most `max` characters.
  std::string read_cstr(ea_t a, std::size_t max = 4096) const;
  // Writes the string and a NUL.
  void write_cstr(ea_t a, const std::string& s);

 private:
  u8* base_ = nullptr;
  void set_pages(u64 start, u64 end, bool mapped);  // page aligned byte range; with m_ held

  mutable std::mutex m_;
  std::map<ea_t, u64> mapped_;  // start -> end (exclusive), coalesced
  std::unique_ptr<std::atomic<u64>[]> pages_;  // one bit per page, mirrors mapped_
};

}  // namespace ps3rt
