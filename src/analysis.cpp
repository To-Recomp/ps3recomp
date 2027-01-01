#include "ps3rec/analysis.hpp"

#include <algorithm>
#include <cstring>
#include <functional>

#include "ppu.hpp"

namespace ps3rec
{
namespace
{
using ppu::Insn;
using ppu::Op;

struct Ctx
{
    const Module& m;
    const Image& img;
    Analysis& A;
    uint32_t bias; // link address -> absolute address
    std::vector<uint8_t> is_code_page; // not used: ranges are few

    Ctx(const Module& mod, const Image& im, Analysis& a) : m(mod), img(im), A(a), bias(mod.is_prx() ? im.base : 0) {}

    bool in_image(uint32_t a, uint32_t n) const { return a >= img.base && uint64_t(a) + n <= uint64_t(img.base) + img.mem.size(); }
    bool read32(uint32_t a, uint32_t& v) const
    {
        if (!in_image(a, 4))
            return false;
        const uint8_t* p = &img.mem[a - img.base];
        v = uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
        return true;
    }
    bool in_code(uint32_t a) const
    {
        for (auto& r : A.code_ranges)
            if (a >= r.first && a < r.second)
                return true;
        return false;
    }
    bool decode(uint32_t a, Insn& in) const
    {
        uint32_t w;
        if ((a & 3) || !in_code(a) || !read32(a, w))
            return false;
        return ppu::decode(w, a, in);
    }
};

// GPRs possibly written by an instruction (bit i = r_i), conservative for unknown instructions.
uint32_t gpr_written(const Insn& in)
{
    auto bit = [](unsigned r) { return 1u << r; };
    switch (in.op)
    {
    // no GPR result
    case Op::STB: case Op::STH: case Op::STW: case Op::STD: case Op::STBX: case Op::STHX: case Op::STWX: case Op::STDX:
    case Op::STHBRX: case Op::STWBRX: case Op::STDBRX: case Op::STFS: case Op::STFD: case Op::STFSX: case Op::STFDX: case Op::STFIWX:
    case Op::CMP: case Op::CMPL: case Op::CMPI: case Op::CMPLI: case Op::FCMPU: case Op::FCMPO: case Op::MTSPR: case Op::MTCRF: case Op::MTOCRF:
    case Op::B: case Op::BC: case Op::BCLR: case Op::BCCTR: case Op::SYNC: case Op::EIEIO: case Op::ISYNC: case Op::DCBZ: case Op::DCBT:
    case Op::DCBTST: case Op::DCBF: case Op::DCBST: case Op::ICBI: case Op::CRAND: case Op::CROR: case Op::CRXOR: case Op::CRNAND:
    case Op::CRNOR: case Op::CREQV: case Op::CRANDC: case Op::CRORC: case Op::MCRF: case Op::TW: case Op::TD: case Op::TWI: case Op::TDI:
    case Op::STVX: case Op::STVEBX: case Op::STVEHX: case Op::STVEWX: case Op::STVXL: case Op::STVLX: case Op::STVRX: case Op::STVLXL: case Op::STVRXL:
    case Op::LVX: case Op::LVXL: case Op::LVLX: case Op::LVRX: case Op::LVLXL: case Op::LVRXL: case Op::LVEBX: case Op::LVEHX: case Op::LVEWX:
    case Op::LVSL: case Op::LVSR: case Op::LFS: case Op::LFD: case Op::LFSX: case Op::LFDX: case Op::MTVSCR: case Op::MFVSCR:
    case Op::FADD: case Op::FSUB: case Op::FMUL: case Op::FDIV: case Op::FMR: case Op::FABS: case Op::FNEG: case Op::MFFS: case Op::MTFSF:
        return 0;
    case Op::STWU: case Op::STBU: case Op::STHU: case Op::STDU: case Op::STWUX: case Op::STBUX: case Op::STHUX: case Op::STDUX:
    case Op::STFSU: case Op::STFDU: case Op::STFSUX: case Op::STFDUX: case Op::LFSU: case Op::LFDU: case Op::LFSUX: case Op::LFDUX:
        return bit(in.a);
    case Op::LWZU: case Op::LBZU: case Op::LHZU: case Op::LHAU: case Op::LDU: case Op::LWZUX: case Op::LBZUX: case Op::LHZUX:
    case Op::LHAUX: case Op::LWAUX: case Op::LDUX:
        return bit(in.d) | bit(in.a);
    // result in RA
    case Op::AND: case Op::ANDC: case Op::OR: case Op::ORC: case Op::XOR: case Op::NAND: case Op::NOR: case Op::EQV: case Op::ORI: case Op::ORIS:
    case Op::XORI: case Op::XORIS: case Op::ANDI_: case Op::ANDIS_: case Op::EXTSB: case Op::EXTSH: case Op::EXTSW: case Op::CNTLZW:
    case Op::CNTLZD: case Op::POPCNTB: case Op::SLW: case Op::SRW: case Op::SLD: case Op::SRD: case Op::SRAW: case Op::SRAD: case Op::SRAWI:
    case Op::SRADI: case Op::RLWIMI: case Op::RLWINM: case Op::RLWNM: case Op::RLDICL: case Op::RLDICR: case Op::RLDIC: case Op::RLDIMI:
    case Op::RLDCL: case Op::RLDCR:
        return bit(in.a);
    case Op::LMW:
        return ~0u << in.d;
    case Op::SC:
        return bit(3) | 0x1FF8u | bit(0); // r3..r12 and r0 are clobbered by system calls
    default:
        break;
    }
    // vector and floating point arithmetic write no GPR
    if (in.op >= Op::VMHADDSHS && in.op <= Op::VSUMSWS)
        return 0;
    if (in.op >= Op::FDIVS && in.op <= Op::FCFID && in.op != Op::MCRFS)
        return 0;
    if (in.op == Op::LSWX || in.op == Op::LSWI)
        return bit(in.d) | bit(in.a); // a string load writes a run of registers, conservative
    return bit(in.d); // loads without update, arithmetic with RT, mfspr, ...: RA is only read
}

bool is_call(const Insn& in)
{
    return (in.op == Op::B || in.op == Op::BC || in.op == Op::BCLR || in.op == Op::BCCTR) && in.lk;
}

struct Val
{
    bool known = false;
    uint64_t v = 0;
};

class Tracer
{
public:
    Tracer(const Ctx& c, const std::vector<Insn>& w, uint32_t toc) : c_(c), w_(w), toc_(toc) {}

    // Value of GPR `reg` just before instruction index `idx`.
    Val eval(int idx, int reg, int depth = 0) const
    {
        Val unk;
        if (depth > 8)
            return unk;
        if (reg == 2 && toc_)
            return { true, toc_ };
        for (int j = idx - 1; j >= 0; j--)
        {
            const Insn& x = w_[size_t(j)];
            if (is_call(x) && (reg == 0 || (reg >= 3 && reg <= 12)))
                return unk;
            if (!(gpr_written(x) & (1u << reg)))
                continue;
            switch (x.op)
            {
            case Op::ADDI:
            case Op::ADDIS:
            {
                if (x.d != unsigned(reg))
                    return unk;
                int64_t imm = x.op == Op::ADDI ? int64_t(x.simm) : int64_t(x.simm) * 65536;
                if (x.a == 0)
                    return { true, uint64_t(imm) };
                Val b = eval(j, x.a, depth + 1);
                return b.known ? Val{ true, b.v + uint64_t(imm) } : unk;
            }
            case Op::ORI:
            case Op::ORIS:
            {
                if (x.a != unsigned(reg))
                    return unk;
                Val s = eval(j, x.d, depth + 1);
                return s.known ? Val{ true, s.v | (uint64_t(x.uimm) << (x.op == Op::ORIS ? 16 : 0)) } : unk;
            }
            case Op::LWZ:
            case Op::LD:
            {
                if (x.d != unsigned(reg))
                    return unk;
                Val b = x.a == 0 ? Val{ true, 0 } : eval(j, x.a, depth + 1);
                if (!b.known)
                    return unk;
                uint32_t ea = uint32_t(b.v + uint64_t(int64_t(x.simm))), v;
                if (x.op == Op::LD)
                {
                    uint32_t lo;
                    if (!c_.read32(ea, v) || !c_.read32(ea + 4, lo) || v != 0)
                        return unk;
                    return { true, lo };
                }
                return c_.read32(ea, v) ? Val{ true, v } : unk;
            }
            case Op::OR: // mr
                if (x.a == unsigned(reg) && x.d == x.b)
                    return eval(j, x.d, depth + 1);
                return unk;
            default:
                return unk;
            }
        }
        return unk;
    }

    // Index of the instruction that last wrote `reg` before idx, -1 when unknown.
    int def(int idx, int reg) const
    {
        for (int j = idx - 1; j >= 0; j--)
        {
            const Insn& x = w_[size_t(j)];
            if (is_call(x) && (reg == 0 || (reg >= 3 && reg <= 12)))
                return -1;
            if (gpr_written(x) & (1u << reg))
                return j;
        }
        return -1;
    }

private:
    const Ctx& c_;
    const std::vector<Insn>& w_;
    uint32_t toc_;
};

enum class Bctr { JumpTable, IndirectTail, Unknown };

// Classifies the `bctr` at the end of the window and resolves jump tables.
Bctr classify_bctr(const Ctx& c, const std::vector<Insn>& w, JumpTable& jt, uint32_t toc)
{
    const int last = int(w.size()) - 1;
    Tracer t(c, w, toc);
    int k = -1;
    for (int j = last - 1; j >= 0; j--)
        if (w[size_t(j)].op == Op::MTSPR && (((w[size_t(j)].raw >> 16) & 31) | (((w[size_t(j)].raw >> 11) & 31) << 5)) == 9)
        {
            k = j;
            break;
        }
    if (k < 0)
        return Bctr::Unknown;
    const Insn& mt = w[size_t(k)];
    int dj = t.def(k, mt.d);
    if (dj < 0)
        return Bctr::Unknown;
    const Insn& d0 = w[size_t(dj)];
    if ((d0.op == Op::LWZ || d0.op == Op::LD) && d0.simm >= 0)
        return Bctr::IndirectTail; // function pointer or descriptor load: lwz r0,0(r12) ...

    // sign/zero extensions between the load and its use do not change which table is read
    auto skip_ext = [&](int j) {
        while (j >= 0 && (w[size_t(j)].op == Op::EXTSW || w[size_t(j)].op == Op::EXTSH || w[size_t(j)].op == Op::EXTSB))
            j = t.def(j, int(w[size_t(j)].d));
        return j;
    };
    dj = skip_ext(dj);
    if (dj < 0)
        return Bctr::Unknown;
    const Insn& d2 = w[size_t(dj)];
    bool relative = false;
    const Insn* lw = nullptr;
    int lwi = -1;
    Val addend;
    if (d2.op == Op::LWZX)
    {
        lw = &d2;
        lwi = dj;
    }
    else if (d2.op == Op::ADD)
    {
        for (int pass = 0; pass < 2 && !lw; pass++)
        {
            unsigned x = pass ? d2.b : d2.a, y = pass ? d2.a : d2.b;
            int xj = skip_ext(t.def(dj, int(x)));
            if (xj >= 0 && w[size_t(xj)].op == Op::LWZX)
            {
                Val a = t.eval(dj, int(y));
                if (a.known)
                {
                    lw = &w[size_t(xj)];
                    lwi = xj;
                    addend = a;
                    relative = true;
                }
            }
        }
    }
    if (!lw)
        return Bctr::Unknown;

    Val tb = lw->a == 0 ? Val() : t.eval(lwi, int(lw->a));
    if (!tb.known)
        tb = t.eval(lwi, int(lw->b));
    if (!tb.known)
        return Bctr::Unknown;
    jt.table = uint32_t(tb.v);
    jt.relative = relative;

    // The index register of the load and the registers it was computed from (through shifts, extensions, copies and
    // small adjustments), each with the instruction that produced the value the table access used. A range check counts
    // only when it compares one of those very values, not an unrelated compare earlier in the window.
    std::vector<std::pair<unsigned, int>> chain;
    {
        const unsigned base_reg = lw->a != 0 && t.eval(lwi, int(lw->a)).known ? lw->a : lw->b;
        unsigned r = base_reg == lw->a ? lw->b : lw->a;
        int consumer = lwi;
        bool chain_ended = false;
        for (int depth = 0; depth < 6; depth++)
        {
            const int d = t.def(consumer, int(r));
            chain.emplace_back(r, d);
            if (d < 0)
                break;
            const Insn& x = w[size_t(d)];
            switch (x.op)
            {
            case Op::RLDIC: case Op::RLDICL: case Op::RLDICR: case Op::RLWINM:
            case Op::EXTSW: case Op::EXTSH: case Op::EXTSB: case Op::SRAWI: case Op::SRADI: case Op::ANDI_:
            case Op::OR: case Op::ORI:
                r = x.d;
                break;
            case Op::ADDI:
                r = x.a;
                break;
            default:
                chain_ended = true; // anything else ends the chain
                break;
            }
            if (chain_ended)
                break;
            consumer = d;
        }
    }

    // entry count from the range check in front of the table
    uint32_t count = 0;
    for (int j = lwi - 1; j >= 0 && j >= lwi - 40; j--)
    {
        const Insn& x = w[size_t(j)];
        if (x.op != Op::CMPLI && x.op != Op::CMPI)
            continue;
        bool on_index = false;
        for (auto& [reg, defi] : chain)
            on_index = on_index || (x.a == reg && t.def(j, int(reg)) == defi);
        if (!on_index)
            continue;
        const uint32_t crf = (x.raw >> 23) & 7;
        const uint32_t n = x.op == Op::CMPLI ? x.uimm : uint32_t(x.simm);
        for (int q = j + 1; q < lwi; q++)
        {
            const Insn& b = w[size_t(q)];
            if (b.op != Op::BC || b.lk || (b.a >> 2) != crf)
                continue;
            const unsigned bit = b.a & 3, bo = b.d & ~1u; // ignore the branch hint bit
            if (bo == 12 && bit == 1) count = n + 1;      // bgt default
            else if (bo == 4 && bit == 0) count = n;      // bge default
            else if (bo == 4 && bit == 1) count = n + 1;  // ble table
            if (count)
                break;
        }
        if (count)
            break;
    }
    jt.bounded = count != 0;
    const uint32_t limit = count ? count : 256;
    std::set<uint32_t> distinct;
    uint32_t n = 0;
    for (; n < limit; n++)
    {
        uint32_t e;
        if (!c.read32(jt.table + 4 * n, e))
            break;
        uint32_t target = relative ? e + uint32_t(addend.v) : e;
        Insn in;
        if ((target & 3) || !c.decode(target, in))
        {
            if (count)
                return Bctr::Unknown; // bounded table with an invalid entry: not understood
            break;
        }
        distinct.insert(target);
    }
    if (n == 0 || (count && n != count))
        return Bctr::Unknown;
    jt.count = n;
    jt.targets.assign(distinct.begin(), distinct.end());
    return Bctr::JumpTable;
}

struct Walk
{
    uint32_t end = 0;
    bool truncated = false;
    std::vector<uint32_t> calls;      // bl targets
    std::vector<uint32_t> tail_calls; // b/bc targets leaving the function
    std::vector<std::pair<uint32_t, JumpTable>> tables;
    std::vector<uint32_t> unresolved;
    size_t insns = 0, indirect_tail = 0, indirect_calls = 0, undecodable = 0;
};

void walk_function(const Ctx& c, uint32_t entry, uint32_t toc, const std::set<uint32_t>& entries, Walk& out)
{
    uint32_t addr = entry, maxfwd = entry;
    // a branch stays inside the function when it goes back to the function, or forward without crossing another known entry
    auto internal_target = [&](uint32_t t) {
        if (t >= entry && t <= addr)
            return true;
        if (t <= addr || t - addr >= 0x100000)
            return false;
        auto it = entries.upper_bound(addr);
        return !(it != entries.end() && *it <= t);
    };
    std::vector<Insn> hist;
    hist.reserve(64);
    std::vector<std::pair<uint32_t, uint32_t>> skip; // jump tables stored inside the code: [begin, end)
    while (true)
    {
        for (auto& r : skip)
            if (addr >= r.first && addr < r.second)
                addr = r.second;
        Insn in;
        if (!c.decode(addr, in))
        {
            out.end = addr;
            out.truncated = true;
            out.undecodable += 1;
            return;
        }
        if (addr != entry && entries.count(addr))
        {
            out.end = addr; // falls through into another function
            return;
        }
        out.insns++;
        hist.push_back(in);
        if (hist.size() > 96)
            hist.erase(hist.begin(), hist.begin() + 32);
        bool terminator = false;
        switch (in.op)
        {
        case Op::B:
            if (in.lk)
            {
                if (in.target != addr + 4 && c.in_code(in.target))
                    out.calls.push_back(in.target);
            }
            else
            {
                const uint32_t t = in.target;
                const bool internal = internal_target(t);
                if (internal)
                    maxfwd = std::max(maxfwd, t);
                else if (c.in_code(t))
                    out.tail_calls.push_back(t);
                terminator = true;
            }
            break;
        case Op::BC:
            if (in.lk)
            {
                if (c.in_code(in.target))
                    out.calls.push_back(in.target);
            }
            else if (internal_target(in.target))
                maxfwd = std::max(maxfwd, in.target);
            else if (c.in_code(in.target))
                out.tail_calls.push_back(in.target);
            break;
        case Op::BCLR:
            if (!in.lk && (in.d & 20) == 20)
                terminator = true;
            break;
        case Op::BCCTR:
            if (in.lk)
                out.indirect_calls++;
            else if ((in.d & 20) == 20)
            {
                terminator = true;
                JumpTable jt;
                jt.bctr = addr;
                switch (classify_bctr(c, hist, jt, toc))
                {
                case Bctr::JumpTable:
                    for (uint32_t t : jt.targets)
                        if (t >= entry)
                            maxfwd = std::max(maxfwd, t);
                    out.tables.emplace_back(addr, jt);
                    if (c.in_code(jt.table))
                        skip.emplace_back(jt.table, jt.table + 4 * jt.count);
                    break;
                case Bctr::IndirectTail: out.indirect_tail++; break;
                default: out.unresolved.push_back(addr); break;
                }
            }
            break;
        case Op::TW: case Op::TD: case Op::TWI: case Op::TDI:
            if (in.d == 31)
                terminator = true; // unconditional trap: nothing follows
            break;
        default:
            break;
        }
        if (in.op == Op::BCLR && in.lk)
            out.indirect_calls++;
        addr += 4;
        if (terminator && addr > maxfwd)
        {
            out.end = addr;
            return;
        }
        if (terminator)
            hist.clear(); // what follows is reached by a branch only: the instructions above are not its predecessors
    }
}

bool detect_thunk(const Ctx& c, uint32_t entry, uint32_t& slot)
{
    // li r12,0 / oris r12,r12,hi / lwz r12,lo(r12) / std r2,40(r1) / lwz r0,0(r12) / lwz r2,4(r12) / mtctr r0 / bctr
    Insn i[8];
    for (int k = 0; k < 8; k++)
        if (!c.decode(entry + 4 * k, i[k]))
            return false;
    if (i[0].op != Op::ADDI || i[0].a != 0 || i[1].op != Op::ORIS || i[2].op != Op::LWZ)
        return false;
    if (i[5].op != Op::LWZ || i[5].d != 2 || i[5].simm != 4 || i[4].op != Op::LWZ || i[4].simm != 0)
        return false;
    if (i[7].op != Op::BCCTR || (i[7].d & 20) != 20)
        return false;
    slot = uint32_t((uint32_t(i[1].uimm) << 16) + uint32_t(int32_t(i[2].simm)) + uint32_t(i[0].simm));
    return true;
}
} // namespace

Analysis analyse(const Module& m, const Image& img, const AnalysisOptions& opt)
{
    Analysis A;
    A.base = img.base;
    Ctx c(m, img, A);
    const uint32_t bias = c.bias;

    for (const Phdr& h : m.phdrs)
        if (h.type == PT_LOAD && h.memsz && (h.flags & 1))
            A.code_ranges.emplace_back(uint32_t(h.vaddr) + bias, uint32_t(h.vaddr + h.memsz) + bias);
    std::sort(A.code_ranges.begin(), A.code_ranges.end());
    for (auto& r : A.code_ranges)
        A.stats.code_bytes += r.second - r.first;

    std::map<uint32_t, uint32_t> origin; // entry -> origins
    std::map<uint32_t, uint32_t> entry_toc;
    auto add = [&](uint32_t a, uint32_t o) -> bool {
        Insn in;
        if (!c.decode(a, in))
            return false;
        origin[a] |= o;
        return true;
    };

    // module TOC: the descriptors of the exports (or the ELF entry)
    std::map<uint32_t, size_t> toc_votes;
    auto read_opd = [&](uint32_t opd_abs, uint32_t& entry, uint32_t& toc) { return c.read32(opd_abs, entry) && c.read32(opd_abs + 4, toc); };
    for (const Export& e : m.exports)
    {
        if (e.is_var)
            continue;
        uint32_t en, toc;
        if (read_opd(e.addr + bias, en, toc) && c.in_code(en))
            toc_votes[toc]++;
    }
    if (m.type == ET_EXEC)
    {
        uint32_t en, toc;
        if (read_opd(uint32_t(m.entry) + bias, en, toc) && c.in_code(en))
            toc_votes[toc]++;
    }
    size_t best = 0;
    for (auto& [toc, n] : toc_votes)
        if (n > best)
        {
            best = n;
            A.toc = toc;
        }

    // seeds
    for (const Export& e : m.exports)
    {
        if (e.is_var)
            continue;
        uint32_t en, toc;
        if (read_opd(e.addr + bias, en, toc) && add(en, ORIGIN_EXPORT))
            entry_toc[en] = toc;
    }
    if (m.type == ET_EXEC)
    {
        uint32_t en, toc;
        if (read_opd(uint32_t(m.entry) + bias, en, toc) && add(en, ORIGIN_ENTRY))
            entry_toc[en] = toc;
    }
    for (size_t i = 0; i < m.imports.size(); i++)
    {
        const Import& im = m.imports[i];
        A.import_by_slot[im.slot + bias] = i;
        if (!im.is_var && im.stub)
        {
            A.import_by_stub[im.stub + bias] = i;
            add(im.stub + bias, ORIGIN_IMPORT_STUB);
        }
    }
    // descriptors in data. A program linked with several TOCs (r2 differs between groups of functions) has descriptors with
    // each of them: every value that is frequent enough is a TOC, and a function takes the TOC of its descriptor.
    {
        std::map<uint32_t, size_t> tocs;
        auto scan = [&](auto&& each) {
            for (const Phdr& h : m.phdrs)
            {
                if (h.type != PT_LOAD || !h.memsz || (h.flags & 1))
                    continue;
                uint32_t lo = uint32_t(h.vaddr) + bias, hi = uint32_t(h.vaddr + h.filesz) + bias;
                for (uint32_t a = lo; a + 8 <= hi; a += 4)
                {
                    uint32_t en, toc;
                    if (read_opd(a, en, toc) && !(en & 3) && c.in_code(en) && !c.in_code(toc) && !(toc & 7))
                        each(en, toc);
                }
            }
        };
        scan([&](uint32_t, uint32_t toc) { tocs[toc]++; });
        size_t top = 0;
        for (auto& [toc, n] : tocs)
            top = std::max(top, n);
        std::set<uint32_t> valid;
        for (auto& [toc, n] : tocs)
            if (toc == A.toc || (n >= 256 && n * 20 >= top))
                valid.insert(toc);
        if (A.toc)
            valid.insert(A.toc);
        scan([&](uint32_t en, uint32_t toc) {
            if (valid.count(toc) && add(en, ORIGIN_OPD))
                entry_toc[en] = toc;
        });
    }

    // discovery rounds: walk every known function, collect call and tail-call targets until nothing new appears. A function
    // reached by a direct branch has the TOC of its caller (a call that changes r2 goes through a descriptor or a stub).
    std::map<uint32_t, Walk> walks;
    auto discover = [&](int max_rounds) {
        for (int round = 0; round < max_rounds; round++)
        {
            std::set<uint32_t> entries;
            for (auto& [a, o] : origin)
                entries.insert(a);
            size_t before = origin.size(), toc_before = entry_toc.size();
            walks.clear();
            for (uint32_t e : entries)
            {
                auto tc = entry_toc.find(e);
                const uint32_t toc = tc == entry_toc.end() ? A.toc : tc->second;
                Walk w;
                walk_function(c, e, toc, entries, w);
                auto reach = [&](uint32_t t, uint32_t kind) {
                    add(t, kind);
                    entry_toc.emplace(t, toc);
                };
                for (uint32_t t : w.calls)
                    reach(t, ORIGIN_CALL);
                for (uint32_t t : w.tail_calls)
                    reach(t, ORIGIN_TAILCALL);
                walks.emplace(e, std::move(w));
            }
            if (origin.size() == before && entry_toc.size() == toc_before)
                break;
        }
    };
    discover(12);

    // sweep: unreferenced code that starts like a function
    if (opt.sweep)
    {
        for (int pass = 0; pass < 3; pass++)
        {
            std::vector<std::pair<uint32_t, uint32_t>> covered;
            for (auto& [e, w] : walks)
                covered.emplace_back(e, w.end);
            std::sort(covered.begin(), covered.end());
            size_t added = 0;
            for (auto& r : A.code_ranges)
            {
                uint32_t a = r.first;
                bool after_function = true; // a gap that starts right where a function ended
                while (a < r.second)
                {
                    auto it = std::upper_bound(covered.begin(), covered.end(), std::make_pair(a, ~0u));
                    if (it != covered.begin())
                    {
                        auto p = std::prev(it);
                        if (p->first <= a && a < p->second)
                        {
                            a = p->second;
                            after_function = true;
                            continue;
                        }
                    }
                    Insn i0;
                    if (((a & 15) == 0 || after_function) && c.decode(a, i0))
                    {
                        // prologue patterns: stdu r1,-N(r1) / stwu r1 / mflr r0 / std rX,-N(r1)
                        bool prologue = (i0.op == Op::STDU && i0.d == 1 && i0.a == 1) || (i0.op == Op::STWU && i0.d == 1 && i0.a == 1) ||
                                        (i0.op == Op::MFSPR && i0.d == 0 && ((i0.raw >> 16) & 31) == 8) ||
                                        (i0.op == Op::STD && i0.a == 1 && i0.simm < 0);
                        if (prologue && add(a, ORIGIN_SWEEP))
                            added++;
                    }
                    after_function = false;
                    a += 4;
                }
            }
            if (!added)
                break;
            // walk the new functions (and what they call)
            discover(6);
        }
    }

    // results
    for (auto& [e, o] : origin)
    {
        auto wi = walks.find(e);
        if (wi == walks.end())
            continue;
        const Walk& w = wi->second;
        Function f;
        f.entry = e;
        f.end = w.end;
        f.origins = o;
        f.truncated = w.truncated;
        auto tc = entry_toc.find(e);
        f.toc = tc == entry_toc.end() ? A.toc : tc->second;
        uint32_t slot;
        if (detect_thunk(c, e, slot))
        {
            f.import_thunk = true;
            f.import_slot = slot;
            A.stats.import_thunks++;
        }
        if (f.end <= f.entry)
            continue;
        A.functions.emplace(e, f);
        A.stats.functions++;
        for (uint32_t bit = 1; bit <= ORIGIN_IMPORT_STUB; bit <<= 1)
            if (o & bit)
                A.stats.by_origin[bit]++;
        A.stats.instructions += w.insns;
        A.stats.covered_bytes += f.end - f.entry;
        A.stats.undecodable_in_functions += w.undecodable;
        A.stats.indirect_tail_calls += w.indirect_tail;
        A.stats.indirect_calls += w.indirect_calls;
        for (auto& [addr, jt] : w.tables)
        {
            A.jump_tables.emplace(addr, jt);
            A.stats.jump_tables_resolved++;
        }
        for (uint32_t a : w.unresolved)
        {
            A.unresolved_bctr.push_back(a);
            A.stats.jump_tables_unresolved++;
        }
        if (tc != entry_toc.end())
            A.stats.tocs.insert(tc->second);
    }
    return A;
}
} // namespace ps3rec
