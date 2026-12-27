#include "ps3rt/memory.hpp"

#include <algorithm>
#include <cstring>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <sys/mman.h>
#endif

namespace ps3rt {

// ---- RangeAllocator ----

void RangeAllocator::reset(ea_t base, u32 size) {
  std::lock_guard<std::mutex> lk(m_);
  base_ = base;
  size_ = size;
  free_.clear();
  used_.clear();
  if (size) free_[base] = size;
}

ea_t RangeAllocator::alloc(u32 size, u32 align) {
  if (size == 0) size = 1;
  if (align == 0) align = 1;
  std::lock_guard<std::mutex> lk(m_);
  for (auto it = free_.begin(); it != free_.end(); ++it) {
    const u64 start = it->first;
    const u64 end = start + it->second;
    const u64 a = (start + align - 1) / align * align;
    const u64 rsize = (static_cast<u64>(size) + align - 1) / align * align;
    if (a + rsize > end) continue;
    const ea_t blk = static_cast<ea_t>(a);
    const u32 bsize = static_cast<u32>(rsize);
    const u32 head = static_cast<u32>(a - start);
    const u32 tail = static_cast<u32>(end - (a + rsize));
    free_.erase(it);
    if (head) free_[static_cast<ea_t>(start)] = head;
    if (tail) free_[static_cast<ea_t>(a + rsize)] = tail;
    used_[blk] = bsize;
    return blk;
  }
  return 0;
}

bool RangeAllocator::alloc_fixed(ea_t addr, u32 size) {
  std::lock_guard<std::mutex> lk(m_);
  auto it = free_.upper_bound(addr);
  if (it == free_.begin()) return false;
  --it;
  const u64 start = it->first, end = start + it->second;
  if (addr < start || static_cast<u64>(addr) + size > end) return false;
  free_.erase(it);
  if (addr > start) free_[static_cast<ea_t>(start)] = static_cast<u32>(addr - start);
  if (static_cast<u64>(addr) + size < end) free_[addr + size] = static_cast<u32>(end - addr - size);
  used_[addr] = size;
  return true;
}

u32 RangeAllocator::free(ea_t addr) {
  std::lock_guard<std::mutex> lk(m_);
  auto it = used_.find(addr);
  if (it == used_.end()) return 0;
  const u32 size = it->second;
  used_.erase(it);
  auto nx = free_.lower_bound(addr);
  ea_t start = addr;
  u32 sz = size;
  if (nx != free_.end() && static_cast<u64>(addr) + size == nx->first) {
    sz += nx->second;
    nx = free_.erase(nx);
  }
  if (nx != free_.begin()) {
    auto pv = std::prev(nx);
    if (static_cast<u64>(pv->first) + pv->second == addr) {
      start = pv->first;
      sz += pv->second;
      free_.erase(pv);
    }
  }
  free_[start] = sz;
  return size;
}

u32 RangeAllocator::block_size(ea_t addr) const {
  std::lock_guard<std::mutex> lk(m_);
  auto it = used_.find(addr);
  return it == used_.end() ? 0 : it->second;
}

u32 RangeAllocator::free_bytes() const {
  std::lock_guard<std::mutex> lk(m_);
  u64 t = 0;
  for (auto& f : free_) t += f.second;
  return static_cast<u32>(t);
}

// ---- Memory ----

Memory::Memory() : pages_(std::make_unique<std::atomic<u64>[]>(kSize / kPage / 64)) {
#if defined(_WIN32)
  base_ = static_cast<u8*>(VirtualAlloc(nullptr, kSize, MEM_RESERVE, PAGE_NOACCESS));
#else
  void* p = mmap(nullptr, kSize, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
  base_ = p == MAP_FAILED ? nullptr : static_cast<u8*>(p);
#endif
}

Memory::~Memory() {
  if (!base_) return;
#if defined(_WIN32)
  VirtualFree(base_, 0, MEM_RELEASE);
#else
  munmap(base_, kSize);
#endif
}

bool Memory::map(ea_t addr, u32 size) {
  if (!base_ || size == 0) return base_ != nullptr;
  const u64 start = addr & ~static_cast<u64>(kPage - 1);
  const u64 end = (static_cast<u64>(addr) + size + kPage - 1) & ~static_cast<u64>(kPage - 1);
  if (end > kSize) return false;
  std::unique_lock<std::mutex> lk(m_);
  // Commit only the parts not yet mapped.
  u64 cur = start;
  std::vector<std::pair<u64, u64>> todo;
  auto it = mapped_.upper_bound(static_cast<ea_t>(std::min<u64>(start, 0xFFFFFFFFu)));
  if (it != mapped_.begin()) --it;
  for (; it != mapped_.end() && it->first < end && cur < end; ++it) {
    if (it->second <= cur) continue;
    if (it->first > cur) todo.emplace_back(cur, std::min<u64>(it->first, end));
    cur = std::max(cur, it->second);
  }
  if (cur < end) todo.emplace_back(cur, end);
  for (auto& r : todo) {
#if defined(_WIN32)
    if (!VirtualAlloc(base_ + r.first, r.second - r.first, MEM_COMMIT, PAGE_READWRITE)) return false;
#else
    if (mprotect(base_ + r.first, r.second - r.first, PROT_READ | PROT_WRITE) != 0) return false;
#endif
  }
  // Insert and coalesce.
  u64 ns = start, ne = end;
  auto lo = mapped_.lower_bound(static_cast<ea_t>(std::min<u64>(start, 0xFFFFFFFFu)));
  if (lo != mapped_.begin()) {
    auto pv = std::prev(lo);
    if (pv->second >= ns) { ns = pv->first; ne = std::max<u64>(ne, pv->second); lo = mapped_.erase(pv); }
  }
  while (lo != mapped_.end() && lo->first <= ne) { ne = std::max<u64>(ne, lo->second); lo = mapped_.erase(lo); }
  mapped_[static_cast<ea_t>(ns)] = ne;
  set_pages(start, end, true);
  lk.unlock();
  if (on_map) on_map(addr, size);
  return true;
}

void Memory::unmap(ea_t addr, u32 size) {
  if (!base_ || size == 0) return;
  const u64 start = addr & ~static_cast<u64>(kPage - 1);
  const u64 end = std::min<u64>((static_cast<u64>(addr) + size + kPage - 1) & ~static_cast<u64>(kPage - 1), kSize);
  std::lock_guard<std::mutex> lk(m_);
  set_pages(start, end, false);
  std::vector<std::pair<u64, u64>> keep;
  for (auto it = mapped_.begin(); it != mapped_.end();) {
    const u64 s = it->first, e = it->second;
    if (e <= start || s >= end) { ++it; continue; }
    const u64 cs = std::max(s, start), ce = std::min(e, end);
#if defined(_WIN32)
    VirtualFree(base_ + cs, ce - cs, MEM_DECOMMIT);
#else
    mprotect(base_ + cs, ce - cs, PROT_NONE);
    madvise(base_ + cs, ce - cs, MADV_DONTNEED);
#endif
    if (s < start) keep.emplace_back(s, start);
    if (e > end) keep.emplace_back(end, e);
    it = mapped_.erase(it);
  }
  for (auto& k : keep) mapped_[static_cast<ea_t>(k.first)] = k.second;
}

void Memory::set_pages(u64 start, u64 end, bool mapped) {
  for (u64 p = start / kPage; p < end / kPage; ++p) {
    const u64 bit = 1ull << (p % 64);
    if (mapped) pages_[p / 64].fetch_or(bit, std::memory_order_release);
    else pages_[p / 64].fetch_and(~bit, std::memory_order_release);
  }
}

bool Memory::is_mapped(ea_t addr, u64 size) const {
  if (size == 0) return true;
  if (size > kSize - addr) return false;
  const u64 last = (addr + size - 1) / kPage;
  for (u64 p = addr / kPage; p <= last;) {
    const u64 n = std::min<u64>(64 - p % 64, last - p + 1);  // pages of this word
    const u64 want = (n == 64 ? ~0ull : (1ull << n) - 1) << (p % 64);
    if ((pages_[p / 64].load(std::memory_order_acquire) & want) != want) return false;
    p += n;
  }
  return true;
}

namespace {
inline u16 bs16(u16 v) { return static_cast<u16>((v << 8) | (v >> 8)); }
inline u32 bs32(u32 v) { return (v << 24) | ((v & 0xFF00u) << 8) | ((v >> 8) & 0xFF00u) | (v >> 24); }
inline u64 bs64(u64 v) { return (static_cast<u64>(bs32(static_cast<u32>(v))) << 32) | bs32(static_cast<u32>(v >> 32)); }
}  // namespace

u16 Memory::r16(ea_t a) const { u16 v; std::memcpy(&v, base_ + a, 2); return bs16(v); }
u32 Memory::r32(ea_t a) const { u32 v; std::memcpy(&v, base_ + a, 4); return bs32(v); }
u64 Memory::r64(ea_t a) const { u64 v; std::memcpy(&v, base_ + a, 8); return bs64(v); }
void Memory::w16(ea_t a, u16 v) { v = bs16(v); std::memcpy(base_ + a, &v, 2); }
void Memory::w32(ea_t a, u32 v) { v = bs32(v); std::memcpy(base_ + a, &v, 4); }
void Memory::w64(ea_t a, u64 v) { v = bs64(v); std::memcpy(base_ + a, &v, 8); }

void Memory::read(ea_t a, void* dst, std::size_t n) const { std::memcpy(dst, base_ + a, n); }
void Memory::write(ea_t a, const void* src, std::size_t n) { std::memcpy(base_ + a, src, n); }
void Memory::fill(ea_t a, u8 v, std::size_t n) { std::memset(base_ + a, v, n); }

std::string Memory::read_cstr(ea_t a, std::size_t max) const {
  std::string s;
  for (std::size_t i = 0; i < max && static_cast<u64>(a) + i < kSize; ++i) {
    const char c = static_cast<char>(base_[a + i]);
    if (!c) break;
    s.push_back(c);
  }
  return s;
}

void Memory::write_cstr(ea_t a, const std::string& s) {
  std::memcpy(base_ + a, s.c_str(), s.size() + 1);
}

}  // namespace ps3rt
