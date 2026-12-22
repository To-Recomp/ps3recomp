// SPU disassembler (text of one instruction word).
#include <cstdio>

#include "ps3rt/spu.hpp"
#include "spu_isa.hpp"

namespace ps3rt::spu {

namespace {
int sx(unsigned v, int bits) { return static_cast<int>(v << (32 - bits)) >> (32 - bits); }

std::string name_of(Op op) {
  std::string n = op_info(op).name;
  if (!n.empty() && n.back() == '_') n.pop_back();
  return n;
}
}  // namespace

const char* mnemonic(u32 word) {
  const Op op = decode(word);
  return op == Op::invalid ? "" : op_info(op).name;
}

std::string disassemble(u32 w, u32 pc) {
  const Op op = decode(w);
  if (op == Op::invalid) {
    char b[32];
    std::snprintf(b, sizeof b, ".word 0x%08x", w);
    return b;
  }
  const unsigned rt = w & 127, ra = (w >> 7) & 127, rb = (w >> 14) & 127, rc = w & 127, rt4 = (w >> 21) & 127;
  const unsigned i7 = (w >> 14) & 127, i8 = (w >> 14) & 255, i16 = (w >> 7) & 0xFFFF, i18 = (w >> 7) & 0x3FFFF;
  const int si7 = sx(i7, 7), si10 = sx((w >> 14) & 0x3FF, 10), si16 = sx(i16, 16);
  const std::string n = name_of(op);
  char b[96];
  const OpInfo& info = op_info(op);
  auto tgt = [&](int off) { return (pc + static_cast<u32>(off * 4)) & 0x3FFFC; };
  switch (op) {
    case Op::stop: case Op::stopd: std::snprintf(b, sizeof b, "%s 0x%x", n.c_str(), w & 0x3FFF); return b;
    case Op::lnop: case Op::nop: case Op::sync: case Op::dsync: case Op::iret: return n;
    case Op::rdch: case Op::rchcnt: std::snprintf(b, sizeof b, "%s $%u, ch%u", n.c_str(), rt, ra); return b;
    case Op::wrch: std::snprintf(b, sizeof b, "wrch ch%u, $%u", ra, rt); return b;
    case Op::mfspr: std::snprintf(b, sizeof b, "mfspr $%u, spr%u", rt, ra); return b;
    case Op::mtspr: std::snprintf(b, sizeof b, "mtspr spr%u, $%u", ra, rt); return b;
    case Op::br: case Op::brsl: if (op == Op::br) std::snprintf(b, sizeof b, "br 0x%05x", tgt(si16)); else std::snprintf(b, sizeof b, "brsl $%u, 0x%05x", rt, tgt(si16)); return b;
    case Op::bra: std::snprintf(b, sizeof b, "bra 0x%05x", static_cast<u32>(si16 * 4) & 0x3FFFC); return b;
    case Op::brasl: std::snprintf(b, sizeof b, "brasl $%u, 0x%05x", rt, static_cast<u32>(si16 * 4) & 0x3FFFC); return b;
    case Op::brz: case Op::brnz: case Op::brhz: case Op::brhnz: std::snprintf(b, sizeof b, "%s $%u, 0x%05x", n.c_str(), rt, tgt(si16)); return b;
    case Op::bi: std::snprintf(b, sizeof b, "bi $%u", ra); return b;
    case Op::bisl: case Op::biz: case Op::binz: case Op::bihz: case Op::bihnz: case Op::bisled: std::snprintf(b, sizeof b, "%s $%u, $%u", n.c_str(), rt, ra); return b;
    case Op::hbr: case Op::hbra: case Op::hbrr: std::snprintf(b, sizeof b, "%s", n.c_str()); return b;
    case Op::lqd: case Op::stqd: std::snprintf(b, sizeof b, "%s $%u, %d($%u)", n.c_str(), rt, si10 * 16, ra); return b;
    case Op::lqx: case Op::stqx: std::snprintf(b, sizeof b, "%s $%u, $%u, $%u", n.c_str(), rt, ra, rb); return b;
    case Op::lqa: case Op::stqa: std::snprintf(b, sizeof b, "%s $%u, 0x%05x", n.c_str(), rt, static_cast<u32>(si16 * 4) & 0x3FFF0); return b;
    case Op::lqr: case Op::stqr: std::snprintf(b, sizeof b, "%s $%u, 0x%05x", n.c_str(), rt, (pc + static_cast<u32>(si16 * 4)) & 0x3FFF0); return b;
    case Op::il: case Op::ilh: case Op::ilhu: std::snprintf(b, sizeof b, "%s $%u, %d", n.c_str(), rt, op == Op::il ? si16 : static_cast<int>(i16)); return b;
    case Op::iohl: case Op::fsmbi: std::snprintf(b, sizeof b, "%s $%u, 0x%x", n.c_str(), rt, i16); return b;
    case Op::ila: std::snprintf(b, sizeof b, "ila $%u, 0x%x", rt, i18); return b;
    default: break;
  }
  switch (info.magn) {
    case 7: std::snprintf(b, sizeof b, "%s $%u, $%u, $%u, $%u", n.c_str(), rt4, ra, rb, rc); return b;
    case 3: std::snprintf(b, sizeof b, "%s $%u, $%u, %d", n.c_str(), rt, ra, si10); return b;
    case 1: std::snprintf(b, sizeof b, "%s $%u, $%u, %u", n.c_str(), rt, ra, i8); return b;
    default: break;
  }
  switch (op) {
    case Op::shli: case Op::shlhi: case Op::roti: case Op::rothi: case Op::rotmi: case Op::rothmi: case Op::rotmai: case Op::rotmahi:
    case Op::shlqbii: case Op::shlqbyi: case Op::rotqbii: case Op::rotqbyi: case Op::rotqmbii: case Op::rotqmbyi:
    case Op::cbd: case Op::chd: case Op::cwd: case Op::cdd: case Op::dftsv:
      std::snprintf(b, sizeof b, "%s $%u, $%u, %d", n.c_str(), rt, ra, si7); return b;
    case Op::clz: case Op::cntb: case Op::xsbh: case Op::xshw: case Op::xswd: case Op::gb: case Op::gbh: case Op::gbb: case Op::fsm: case Op::fsmh:
    case Op::fsmb: case Op::frest: case Op::frsqest: case Op::orx: case Op::fesd: case Op::frds:
      std::snprintf(b, sizeof b, "%s $%u, $%u", n.c_str(), rt, ra); return b;
    case Op::fscrrd: std::snprintf(b, sizeof b, "fscrrd $%u", rt); return b;
    case Op::fscrwr: std::snprintf(b, sizeof b, "fscrwr $%u, $%u", rt, ra); return b;
    case Op::heq: case Op::hgt: case Op::hlgt: std::snprintf(b, sizeof b, "%s $%u, $%u", n.c_str(), ra, rb); return b;
    default: std::snprintf(b, sizeof b, "%s $%u, $%u, $%u", n.c_str(), rt, ra, rb); return b;
  }
}

}  // namespace ps3rt::spu
