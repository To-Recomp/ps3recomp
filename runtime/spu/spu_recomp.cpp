// Registry of the translated SPU blocks (spu_recomp.hpp).
#include "spu_recomp.hpp"

#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>

namespace ps3rt::spu {

namespace {
std::array<Block*, kLsSize / 4>& heads() {  // function local: registration runs from static initialisers
  static std::array<Block*, kLsSize / 4> h{};
  return h;
}
}  // namespace

void register_blocks(Block* blocks, std::size_t n) {
  for (std::size_t i = 0; i < n; ++i) {
    Block*& head = heads()[(blocks[i].addr & (kLsSize - 1)) >> 2];
    blocks[i].next = head;
    head = &blocks[i];
  }
}

namespace {
// inline comparison: a memcmp call per block shows up in the profile (blocks are a few words long)
inline bool matches(const Block* b, const u8* code) {
  u32 i = 0;
  for (; i + 2 <= b->len; i += 2) {
    std::uint64_t have, want;
    std::memcpy(&have, code + i * 4, 8);
    std::memcpy(&want, b->words + i, 8);
    if (have != want) return false;
  }
  if (i == b->len) return true;
  u32 have;
  std::memcpy(&have, code + i * 4, 4);
  return have == b->words[i];
}
}  // namespace

const Block* find_block(u32 pc, const u8* ls) {
  // the images of a game share addresses: the block that matched last there is tried first
  static std::array<std::atomic<const Block*>, kLsSize / 4> last{};
  std::atomic<const Block*>& hint = last[pc >> 2];
  const u8* code = ls + pc;
  const Block* h = hint.load(std::memory_order_relaxed);
  if (h && matches(h, code)) return h;
  for (const Block* b = heads()[pc >> 2]; b; b = b->next) {
    if (b != h && matches(b, code)) {
      hint.store(b, std::memory_order_relaxed);
      return b;
    }
  }
  return nullptr;
}

bool translated_enabled() {
  static const bool on = [] {
    const char* e = std::getenv("PS3RT_SPU_INTERP");
    return !(e && e[0] == '1');
  }();
  return on;
}

}  // namespace ps3rt::spu
