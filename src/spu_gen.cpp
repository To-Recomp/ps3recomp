#include "ps3rec/spu_gen.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>

#include "spu_decode.hpp"
#include "spu_isa.hpp"

namespace ps3rec
{
namespace
{
using ps3rt::spu::Op;

constexpr uint32_t kLs = 0x40000;
constexpr size_t kMaxBlock = 64;
constexpr size_t kBlocksPerFile = 400;

uint32_t be32(const uint8_t* p)
{
    return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}
uint32_t be16(const uint8_t* p)
{
    return uint32_t(p[0]) << 8 | p[1];
}

bool is_branch_relative(Op op)
{
    return op == Op::br || op == Op::brsl || op == Op::brz || op == Op::brnz || op == Op::brhz || op == Op::brhnz;
}

bool ends_block(Op op)
{
    switch (op)
    {
    case Op::br: case Op::bra: case Op::brsl: case Op::brasl: case Op::brz: case Op::brnz: case Op::brhz: case Op::brhnz:
    case Op::bi: case Op::bisl: case Op::biz: case Op::binz: case Op::bihz: case Op::bihnz: case Op::iret: case Op::bisled:
    case Op::stop: case Op::stopd: case Op::sync: case Op::dsync: case Op::rdch: case Op::wrch: case Op::mfspr: case Op::mtspr:
    case Op::fscrwr: case Op::dftsv:
        return true;
    default:
        return false;
    }
}

struct Seg
{
    uint32_t addr = 0, size = 0;
    const uint8_t* data = nullptr;
    bool exec = false;
};

// Loadable segments of the SPU ELF at `p` (at most `avail` bytes), empty when it is not one.
std::vector<Seg> spu_segments(const uint8_t* p, size_t avail, uint32_t& entry)
{
    std::vector<Seg> segs;
    if (avail < 0x34 || std::memcmp(p, "\x7f" "ELF", 4) != 0 || p[4] != 1 || p[5] != 2 || be16(p + 18) != 0x17)
        return segs;
    entry = be32(p + 24);
    const uint32_t phoff = be32(p + 28), phentsize = be16(p + 42), phnum = be16(p + 44);
    if (phentsize < 32 || uint64_t(phoff) + uint64_t(phnum) * phentsize > avail)
        return segs;
    for (uint32_t i = 0; i < phnum; ++i)
    {
        const uint8_t* ph = p + phoff + size_t(i) * phentsize;
        const uint32_t type = be32(ph), off = be32(ph + 4), vaddr = be32(ph + 8), filesz = be32(ph + 16), flags = be32(ph + 24);
        if (type != 1 || !filesz || uint64_t(off) + filesz > avail || uint64_t(vaddr) + filesz > kLs)
            continue;
        segs.push_back({vaddr, filesz, p + off, (flags & 1) != 0});
    }
    return segs;
}

void image_blocks(const std::vector<Seg>& segs, uint32_t entry, std::vector<SpuBlockSource>& out,
                  std::set<std::pair<uint32_t, std::vector<uint32_t>>>& seen)
{
    for (const Seg& s : segs)
    {
        if (!s.exec || (s.addr & 3))
            continue;
        const uint32_t n = s.size / 4;
        std::vector<char> leader(n, 0);
        auto mark = [&](uint32_t a) {
            if (!(a & 3) && a >= s.addr && a < s.addr + n * 4)
                leader[(a - s.addr) / 4] = 1;
        };
        mark(s.addr);
        mark(entry);
        // code addresses held in data (jump tables, function pointers) may point anywhere into the text
        for (const Seg& d : segs)
            if (!d.exec)
                for (uint32_t o = 0; o + 4 <= d.size; o += 4)
                    mark(be32(d.data + o));
        for (uint32_t i = 0; i < n; ++i)
        {
            const uint32_t pc = s.addr + i * 4;
            const ps3rt::spu::DecodedInsn d = ps3rt::spu::decode_insn(be32(s.data + i * 4));
            if (is_branch_relative(d.op))
                mark((pc + uint32_t(d.imm * 4)) & (kLs - 4));
            else if (d.op == Op::bra || d.op == Op::brasl)
                mark(uint32_t(d.imm * 4) & (kLs - 4));
            else if (d.op == Op::ila)
                mark(uint32_t(d.imm));
            if (ends_block(d.op) || d.op == Op::invalid)
                mark(pc + 4);
        }
        for (uint32_t i = 0; i < n;)
        {
            SpuBlockSource b;
            b.addr = s.addr + i * 4;
            do
            {
                const uint32_t w = be32(s.data + i * 4);
                const Op op = ps3rt::spu::decode_insn(w).op;
                if (op == Op::invalid)
                    break;
                b.words.push_back(w);
                ++i;
                if (ends_block(op))
                    break;
            } while (i < n && !leader[i] && b.words.size() < kMaxBlock);
            if (b.words.empty())
                ++i; // invalid word
            else if (seen.emplace(b.addr, b.words).second)
                out.push_back(std::move(b));
        }
    }
}

bool is_float_arith(Op op)
{
    return op == Op::fa || op == Op::fs || op == Op::fm || op == Op::fma || op == Op::fms || op == Op::fnms;
}

// Whether the block may run with the host rounding toward zero: it has float arithmetic, and nothing in it that needs the default
// mode (double precision) or leaves the block function into other code (stop handlers, channels).
bool wants_round_zero(const std::vector<uint32_t>& words)
{
    bool floats = false;
    for (uint32_t w : words)
    {
        const Op op = ps3rt::spu::decode_insn(w).op;
        if (std::string(ps3rt::spu::op_info(op).name).rfind("df", 0) == 0 || op == Op::fesd || op == Op::frds || op == Op::fscrwr ||
            op == Op::stop || op == Op::stopd || op == Op::rdch || op == Op::wrch || op == Op::rchcnt || op == Op::bisled)
            return false;
        floats = floats || is_float_arith(op);
    }
    return floats;
}

const char* op_name(Op op)
{
    static const char* const names[] = {"invalid",
#define X(n, m, v) #n,
                                        SPU_OPS(X)
#undef X
    };
    return names[static_cast<unsigned>(op)];
}
} // namespace

std::vector<SpuBlockSource> find_spu_blocks(const uint8_t* file, size_t size)
{
    std::vector<SpuBlockSource> out;
    std::set<std::pair<uint32_t, std::vector<uint32_t>>> seen;
    for (size_t o = 0; o + 0x34 <= size; o += 4)
    {
        uint32_t entry = 0;
        const std::vector<Seg> segs = spu_segments(file + o, size - o, entry);
        if (!segs.empty())
            image_blocks(segs, entry, out, seen);
    }
    return out;
}

std::vector<std::string> write_spu_sources(const std::string& out_dir, const std::vector<SpuBlockSource>& blocks)
{
    std::vector<std::string> names;
    char buf[256];
    for (size_t first = 0, file = 0; first < blocks.size(); first += kBlocksPerFile, ++file)
    {
        const size_t count = std::min(kBlocksPerFile, blocks.size() - first);
        std::string text = "// generated by ps3-gen: translated SPU blocks\n#include \"spu_recomp.hpp\"\n\nnamespace {\nusing ps3rt::spu::Spu;\n\n";
        std::string table = "ps3rt::spu::Block kBlocks[] = {\n";
        for (size_t i = 0; i < count; ++i)
        {
            const SpuBlockSource& b = blocks[first + i];
            std::snprintf(buf, sizeof buf, "const ps3rt::spu::u32 w%zu[] = {", i);
            text += buf;
            for (uint32_t w : b.words)
            {
                const uint32_t raw = w >> 24 | (w >> 8 & 0xFF00) | (w << 8 & 0xFF0000) | w << 24; // host load of the big-endian bytes
                std::snprintf(buf, sizeof buf, "0x%08Xu,", raw);
                text += buf;
            }
            std::snprintf(buf, sizeof buf, "};\nps3rt::spu::StopReason b%zu([[maybe_unused]] Spu& s, [[maybe_unused]] ps3rt::spu::u8* __restrict ls) {\n  ps3rt::spu::u32 next;\n", i);
            text += buf;
            const bool rz = wants_round_zero(b.words);
            if (rz)
                text += "#ifdef PS3RT_SPU_FP_HOST\n  const ps3rt::spu::fp::RoundZero rz;\n#endif\n";
            for (size_t k = 0; k < b.words.size(); ++k)
            {
                const uint32_t w = b.words[k];
                const ps3rt::spu::DecodedInsn d = ps3rt::spu::decode_insn(w);
                std::snprintf(buf, sizeof buf, "  PS3RT_SPU_I%s(%s, 0x%05Xu, 0x%08Xu, %u, %u, %u, %u, %d)\n", rz ? "Z" : "", op_name(d.op),
                              unsigned(b.addr + k * 4), d.raw, d.rt, d.ra, d.rb, d.rc, d.imm);
                text += buf;
            }
            text += "  s.pc = next;\n  return ps3rt::spu::StopReason::None;\n}\n";
            std::snprintf(buf, sizeof buf, "  {0x%05Xu, %zuu, w%zu, b%zu, nullptr},\n", b.addr, b.words.size(), i, i);
            table += buf;
        }
        std::snprintf(buf, sizeof buf, "}  // namespace\n\n#if defined(__AVX2__)\n#define PS3GEN_SPU_AVX2 true\n#else\n#define PS3GEN_SPU_AVX2 false\n#endif\n"
                      "void ps3gen_spu_reg_%zu() { ps3rt::spu::register_blocks(kBlocks, %zuu, PS3GEN_SPU_AVX2); }\n", file, count);
        text += table + "};\n" + buf;
        std::snprintf(buf, sizeof buf, "SPU_%zu", file);
        names.push_back(buf);
        std::ofstream(out_dir + "/" + buf + ".cpp", std::ios::binary) << text;
    }
    return names;
}
} // namespace ps3rec
