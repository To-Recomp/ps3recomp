// Translated SPU blocks: run() takes a registered block only while the local store holds its words, and ps3-gen cuts the text of an
// embedded SPU ELF into blocks at branches, branch targets and invalid words.
#include <cstring>

#include "ps3rec/spu_gen.hpp"
#include "spu_asm.hpp"
#include "spu_recomp.hpp"

using namespace st;
namespace s = sa;
using ps3rt::spu::be32;

namespace {

// Stands for a translation of `il r4, 5` at 0x100 but sets r4 to 99: the value tells which of the two ran.
u32 g_words[1];
ps3rt::spu::StopReason marker_block(Spu& s, ps3rt::spu::u8* __restrict ls) {
  u32 next;
  PS3RT_SPU_I(il, 0x100u, g_words[0], 4, 0, 0, 0, 99)
  s.pc = next;
  return ps3rt::spu::StopReason::None;
}
ps3rt::spu::Block g_block[] = {{0x100, 1, g_words, marker_block, nullptr}};

u32 run_at_0x100(u32 first_word, u64 max_insns = 0) {
  TestMem mem;
  Spu cpu(&mem);
  load_program(cpu, {first_word, s::stop(0)}, 0x100);
  CHECK(cpu.run(max_insns) == StopReason::Stop);
  CHECK(cpu.pc == 0x108);
  CHECK(cpu.instructions() == 2);
  return cpu.r[4].w(0);
}

void test_block_runs_only_on_matching_words() {
  g_words[0] = be32(s::il(4, 5));  // the word as a host load of the local store sees it
  ps3rt::spu::register_blocks(g_block, 1);
  CHECK(run_at_0x100(s::il(4, 5)) == 99);   // the block
  CHECK(run_at_0x100(s::il(4, 6)) == 6);    // other code at the same address: interpreter
  CHECK(run_at_0x100(s::il(4, 5), 10) == 5);  // an instruction budget needs the interpreter
}

void test_generator_cuts_blocks() {
  // 0: il  4: ai (branch target)  8: brnz -> 4   c: stop   10: invalid word   14: il
  const std::vector<u32> text = {s::il(3, 3), s::ai(3, 3, -1), s::brnz(3, -1), s::stop(0), 0x00A00000u /* unused opcode */, s::il(5, 1)};
  const std::vector<u32> data = {s::il(6, 6)};  // a non-executable segment is not translated
  const std::vector<u8> elf = make_elf(0x200, {Seg{1, 0x200, 24, words_to_bytes(text), 5}, Seg{1, 0x400, 4, words_to_bytes(data), 6}});
  std::vector<u8> file(64, 0);  // the image sits inside an executable's data
  file.insert(file.end(), elf.begin(), elf.end());

  const auto blocks = ps3rec::find_spu_blocks(file.data(), file.size());
  CHECK(blocks.size() == 4);
  if (blocks.size() != 4) return;
  CHECK(blocks[0].addr == 0x200 && blocks[0].words == std::vector<uint32_t>({text[0]}));
  CHECK(blocks[1].addr == 0x204 && blocks[1].words == std::vector<uint32_t>({text[1], text[2]}));
  CHECK(blocks[2].addr == 0x20C && blocks[2].words == std::vector<uint32_t>({text[3]}));
  CHECK(blocks[3].addr == 0x214 && blocks[3].words == std::vector<uint32_t>({text[5]}));
}

}  // namespace

int main() {
  test_block_runs_only_on_matching_words();
  test_generator_cuts_blocks();
  return finish("spu_test_recomp");
}
