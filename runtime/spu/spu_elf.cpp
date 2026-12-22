// SPU ELF32 (big-endian, EM_SPU) image parsing into lv2 style segments.
#include <cstdio>

#include "ps3rt/spu.hpp"

namespace ps3rt::spu {

namespace {
u32 rd32(const u8* p) { return (static_cast<u32>(p[0]) << 24) | (static_cast<u32>(p[1]) << 16) | (static_cast<u32>(p[2]) << 8) | p[3]; }
u16 rd16(const u8* p) { return static_cast<u16>((p[0] << 8) | p[1]); }
}  // namespace

std::string parse_spu_elf(const u8* data, size_t size, u32 src_base, Image& out) {
  out = Image();
  if (size < 0x34 || std::memcmp(data, "\x7f" "ELF", 4) != 0) return "not an ELF file";
  if (data[4] != 1 || data[5] != 2) return "not a 32-bit big-endian ELF";
  if (rd16(data + 18) != 0x17) return "not an SPU ELF (e_machine != 0x17)";
  out.entry = rd32(data + 24);
  const u32 phoff = rd32(data + 28);
  const u32 phentsize = rd16(data + 42);
  const u32 phnum = rd16(data + 44);
  if (phentsize < 32 || static_cast<u64>(phoff) + static_cast<u64>(phnum) * phentsize > size) return "program header table outside the file";
  for (u32 i = 0; i < phnum; i++) {
    const u8* ph = data + phoff + static_cast<size_t>(i) * phentsize;
    const u32 type = rd32(ph), off = rd32(ph + 4), vaddr = rd32(ph + 8), filesz = rd32(ph + 16), memsz = rd32(ph + 20);
    if (type == 4) {
      Segment s;
      s.type = SYS_SPU_SEGMENT_TYPE_INFO;
      s.size = 0x20;
      s.addr = off + 0x14 + src_base;
      out.segs.push_back(s);
      continue;
    }
    if (type != 1) {
      char buf[64];
      std::snprintf(buf, sizeof buf, "unsupported program header type %u", type);
      return buf;
    }
    if (static_cast<u64>(vaddr) + memsz > kLsSize) return "segment does not fit the local store";
    if (static_cast<u64>(off) + filesz > size) return "segment data outside the file";
    if (filesz) {
      Segment s;
      s.type = SYS_SPU_SEGMENT_TYPE_COPY;
      s.ls = vaddr;
      s.size = filesz;
      s.addr = off + src_base;
      out.segs.push_back(s);
    }
    if (memsz > filesz) {
      Segment s;
      s.type = SYS_SPU_SEGMENT_TYPE_FILL;
      s.ls = vaddr + filesz;
      s.size = memsz - filesz;
      s.addr = 0;
      out.segs.push_back(s);
    }
  }
  return "";
}

}  // namespace ps3rt::spu
