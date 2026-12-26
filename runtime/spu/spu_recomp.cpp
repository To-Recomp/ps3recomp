// Registry of the translated SPU blocks (spu_recomp.hpp).
#include "spu_recomp.hpp"

#include <array>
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

const Block* find_block(u32 pc, const u8* ls) {
  for (const Block* b = heads()[pc >> 2]; b; b = b->next) {
    // inline comparison: a memcmp call per block shows up in the profile (blocks are a few words long)
    const u8* code = ls + pc;
    u32 i = 0;
    for (; i + 2 <= b->len; i += 2) {
      std::uint64_t have, want;
      std::memcpy(&have, code + i * 4, 8);
      std::memcpy(&want, b->words + i, 8);
      if (have != want) break;
    }
    if (i + 1 == b->len) {
      u32 have;
      std::memcpy(&have, code + i * 4, 4);
      if (have == b->words[i]) ++i;
    }
    if (i == b->len) return b;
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
