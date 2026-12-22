// ppu-dis: print instruction words as assembler text (used by tests/ppu_roundtrip.py against LLVM's assembler).
//   ppu-dis --fuzz <per-op> [seed]     random operand fields for every instruction of the table
//   ppu-dis <module>                   every word of the executable segments of a plain ELF/PRX that decodes
//   ppu-dis <module> --at <hex link address> [count]   a listing with addresses (relocations are not applied)
// Output: one line per word: `0xWORD<TAB>flags<TAB>text`, flags is the table flag byte in hex.
#include <cstdio>
#include <cstring>
#include <random>
#include <set>
#include <string>

#include "ppu.hpp"
#include "ps3rec/elf.hpp"

int main(int argc, char** argv)
{
    if (argc >= 3 && !std::strcmp(argv[1], "--fuzz"))
    {
        unsigned per_op = unsigned(std::atoi(argv[2]));
        std::mt19937 rng(argc > 3 ? unsigned(std::atoi(argv[3])) : 1u);
        for (size_t i = 0; i < size_t(ppu::Op::COUNT); i++)
        {
            for (unsigned n = 0; n < per_op; n++)
            {
                uint32_t w = ppu::encode_random(ppu::Op(i), [](void* r) { return uint32_t((*static_cast<std::mt19937*>(r))()); }, &rng);
                ppu::Insn in;
                if (!ppu::decode(w, 0x1000, in) || in.op != ppu::Op(i))
                {
                    // a word of this op that decodes as an earlier, more specific op is not an error of the table order
                    // only when the earlier op's fixed bits match: report it
                    std::fprintf(stderr, "ppu-dis: word %08x built for %s decodes as %s\n", w, ppu::info(ppu::Op(i)).name,
                                 in.valid() ? in.i().name : "<invalid>");
                    return 1;
                }
                std::printf("0x%08x\t%02x\t%s\n", w, in.i().flags, ppu::format(in).c_str());
            }
        }
        return 0;
    }
    if (argc < 2)
    {
        std::fprintf(stderr, "usage: ppu-dis --fuzz <per-op> [seed] | ppu-dis <module>\n");
        return 2;
    }
    ps3rec::Module m;
    std::string err;
    if (!m.parse(argv[1], err))
    {
        std::fprintf(stderr, "ppu-dis: %s\n", err.c_str());
        return 1;
    }
    if (argc >= 4 && !std::strcmp(argv[2], "--at"))
    {
        uint32_t a = uint32_t(std::strtoul(argv[3], nullptr, 16));
        unsigned n = argc > 4 ? unsigned(std::atoi(argv[4])) : 16;
        for (unsigned i = 0; i < n; i++, a += 4)
        {
            uint32_t w;
            if (!m.read32(a, w))
            {
                std::printf("%08X: <unmapped>\n", a);
                break;
            }
            ppu::Insn in;
            if (ppu::decode(w, a, in))
                std::printf("%08X: %08X  %s\n", a, w, ppu::format(in).c_str());
            else
                std::printf("%08X: %08X  <data/invalid>\n", a, w);
        }
        return 0;
    }
    std::set<uint32_t> seen;
    size_t invalid = 0, total = 0;
    for (const auto& h : m.phdrs)
    {
        if (h.type != ps3rec::PT_LOAD || !(h.flags & 1))
            continue;
        for (uint64_t off = 0; off + 4 <= h.filesz; off += 4)
        {
            const uint8_t* p = &m.file[h.offset + off];
            uint32_t w = uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
            ppu::Insn in;
            total++;
            if (!ppu::decode(w, uint32_t(h.vaddr + off), in))
            {
                invalid++;
                std::fprintf(stderr, "invalid 0x%08x at 0x%llx\n", w, (unsigned long long)(h.vaddr + off));
                continue;
            }
            // branches are position dependent: the displacement is what is printed, so de-duplicate on the word
            if (seen.insert(w).second)
                std::printf("0x%08x\t%02x\t%s\n", w, in.i().flags, ppu::format(in).c_str());
        }
    }
    std::fprintf(stderr, "ppu-dis: %zu words, %zu undecoded\n", total, invalid);
    return 0;
}
