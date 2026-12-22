#include "ppu.hpp"

#include <cstdio>
#include <vector>

namespace ppu
{
static const OpInfo kOps[] = {
#define X(id, name, value, mask, flags, fmt) { name, uint32_t(value), uint32_t(mask), uint8_t(flags), fmt },
#include "ops.def"
#undef X
};

const OpInfo& info(Op op) { return kOps[size_t(op)]; }

namespace
{
struct Index
{
    std::vector<uint16_t> by_primary[64];
    Index()
    {
        for (size_t i = 0; i < size_t(Op::COUNT); i++)
            by_primary[kOps[i].value >> 26].push_back(uint16_t(i));
    }
};
const Index& index()
{
    static const Index idx;
    return idx;
}

int32_t sext(uint32_t v, unsigned bits) { return int32_t(v << (32 - bits)) >> (32 - bits); }
} // namespace

bool decode(uint32_t raw, uint32_t addr, Insn& out)
{
    out = Insn();
    out.raw = raw;
    out.addr = addr;
    Op found = Op::INVALID;
    for (uint16_t i : index().by_primary[raw >> 26])
    {
        const OpInfo& o = kOps[i];
        if ((raw & o.mask) == o.value)
        {
            found = Op(i);
            break;
        }
    }
    if (found == Op::INVALID)
        return false;
    out.op = found;
    const OpInfo& o = kOps[size_t(found)];
    out.d = (raw >> 21) & 31;
    out.a = (raw >> 16) & 31;
    out.b = (raw >> 11) & 31;
    out.c = (raw >> 6) & 31;
    out.rc = (o.flags & F_RC) && (raw & 1);
    out.oe = (o.flags & F_OE) && ((raw >> 10) & 1);
    out.lk = (o.flags & F_LK) && (raw & 1);
    out.aa = (o.flags & F_AA) && (raw & 2);
    if (o.flags & F_VRC)
        out.rc = (raw >> 10) & 1;
    out.simm = sext(raw & 0xFFFF, 16);
    out.uimm = raw & 0xFFFF;
    if ((raw >> 26) == 58 || (raw >> 26) == 62)
        out.simm = sext(raw & 0xFFFC, 16);
    out.sh5 = (raw >> 11) & 31;
    out.mb5 = (raw >> 6) & 31;
    out.me5 = (raw >> 1) & 31;
    out.sh6 = uint8_t(((raw >> 11) & 31) | (((raw >> 1) & 1) << 5));
    out.mb6 = uint8_t(((raw >> 6) & 31) | (((raw >> 5) & 1) << 5));
    if (found == Op::BC)
        out.bd = uint32_t(sext(raw & 0xFFFC, 16));
    else if (found == Op::B)
        out.bd = uint32_t(sext(raw & 0x03FFFFFC, 26));
    if (found == Op::BC || found == Op::B)
        out.target = out.aa ? out.bd : addr + out.bd;
    return true;
}

bool is_branch(const Insn& i)
{
    switch (i.op)
    {
    case Op::B: case Op::BC: case Op::BCLR: case Op::BCCTR: return true;
    default: return false;
    }
}

std::string format(const Insn& in)
{
    const OpInfo& o = in.i();
    std::string s = o.name;
    // suffixes
    if (o.flags & F_OE)
        if (in.oe)
            s += 'o';
    if ((o.flags & F_LK) && in.lk)
        s += 'l';
    if ((o.flags & F_AA) && in.aa)
        s += 'a';
    if ((o.flags & (F_RC | F_VRC)) && in.rc)
        s += '.';
    const uint32_t raw = in.raw;
    char buf[64];
    std::string ops;
    const char* f = o.fmt;
    auto emit = [&](const std::string& t) {
        if (!ops.empty() && ops.back() != '(')
            ops += ", ";
        ops += t;
    };
    while (*f)
    {
        const char* e = f;
        while (*e && *e != ',')
            e++;
        std::string tok(f, e);
        f = *e ? e + 1 : e;
        auto num = [&](long v) { std::snprintf(buf, sizeof buf, "%ld", v); return std::string(buf); };
        if (tok == "d" || tok == "to" || tok == "bo") emit(num(in.d));
        else if (tok == "a" || tok == "bi") emit(num(in.a));
        else if (tok == "b") emit(num(in.b));
        else if (tok == "c") emit(num(in.c));
        else if (tok == "bf") emit(num((raw >> 23) & 7));
        else if (tok == "bfa") emit(num((raw >> 18) & 7));
        else if (tok == "l")
        {
            if (in.op == Op::SYNC) emit(num((raw >> 21) & 3));
            else if (in.op == Op::MTMSR || in.op == Op::MTMSRD) emit(num((raw >> 16) & 1));
            else emit(num((raw >> 21) & 1));
        }
        else if (tok == "si") emit(num(in.simm));
        else if (tok == "ui") emit(num(in.uimm));
        else if (tok == "disp(a)" || tok == "ds(a)") emit(num(in.simm) + "(" + num(in.a) + ")");
        else if (tok == "sh") emit(num(in.sh5));
        else if (tok == "mb") emit(num(in.mb5));
        else if (tok == "me") emit(num(in.me5));
        else if (tok == "sh6") emit(num(in.sh6));
        else if (tok == "mb6" || tok == "me6") emit(num(in.mb6));
        else if (tok == "bd" || tok == "li")
        {
            long disp = long(int32_t(in.bd));
            if (in.aa)
                emit(num(long(in.target)));
            else
                emit(std::string(".") + (disp < 0 ? "-" : "+") + num(disp < 0 ? -disp : disp));
        }
        else if (tok == "spr" || tok == "tbr") emit(num(((raw >> 16) & 31) | (((raw >> 11) & 31) << 5)));
        else if (tok == "fxm") emit(num((raw >> 12) & 0xFF));
        else if (tok == "flm") emit(num((raw >> 17) & 0xFF));
        else if (tok == "u4") emit(num((raw >> 12) & 15));
        else if (tok == "nb") emit(num((raw >> 11) & 31));
        else if (tok == "lev") emit(num((raw >> 5) & 0x7F));
        else if (tok == "uimm") emit(num(in.a));
        else if (tok == "simm5") emit(num(sext(in.a, 5)));
        else if (tok == "shb") emit(num((raw >> 6) & 15));
        else if (tok == "bh") emit(num((raw >> 11) & 3));
        else if (tok == "strm") emit(num((raw >> 21) & 3));
    }
    if (!ops.empty())
        s += " " + ops;
    return s;
}

uint32_t encode_random(Op op, uint32_t (*rnd)(void*), void* ctx)
{
    const OpInfo& o = info(op);
    uint32_t w = o.value;
    auto set = [&](unsigned shift, unsigned width) {
        uint32_t m = (width == 32 ? ~0u : ((1u << width) - 1));
        w |= (rnd(ctx) & m) << shift;
    };
    const char* f = o.fmt;
    while (*f)
    {
        const char* e = f;
        while (*e && *e != ',')
            e++;
        std::string tok(f, e);
        f = *e ? e + 1 : e;
        if (tok == "d" || tok == "to" || tok == "bo") set(21, 5);
        else if (tok == "a" || tok == "bi" || tok == "uimm" || tok == "simm5") set(16, 5);
        else if (tok == "b" || tok == "nb" || tok == "sh") set(11, 5);
        else if (tok == "c" || tok == "mb") set(6, 5);
        else if (tok == "me") set(1, 5);
        else if (tok == "bf") set(23, 3);
        else if (tok == "bfa") set(18, 3);
        else if (tok == "l") { if (op == Op::SYNC) set(21, 2); else if (op == Op::MTMSR || op == Op::MTMSRD) set(16, 1); else set(21, 1); }
        else if (tok == "si" || tok == "ui" || tok == "disp(a)") set(0, 16);
        else if (tok == "ds(a)") set(2, 14);
        else if (tok == "sh6") { set(11, 5); set(1, 1); }
        else if (tok == "mb6" || tok == "me6") { set(6, 5); set(5, 1); }
        else if (tok == "bd") set(2, 14);
        else if (tok == "li") set(2, 24);
        else if (tok == "spr" || tok == "tbr")
        {
            static const uint32_t sprs[] = { 1, 8, 9, 256, 268, 269 };
            uint32_t v = (op == Op::MFTB) ? (268 + (rnd(ctx) & 1)) : sprs[rnd(ctx) % 4];
            w |= ((v & 31) << 16) | ((v >> 5) << 11);
        }
        else if (tok == "fxm")
        {
            if (op == Op::MFOCRF || op == Op::MTOCRF) w |= (1u << (rnd(ctx) & 7)) << 12;
            else set(12, 8);
        }
        else if (tok == "flm") set(17, 8);
        else if (tok == "u4") set(12, 4);
        else if (tok == "lev") set(5, 7);
        else if (tok == "shb") set(6, 4);
        else if (tok == "bh") set(11, 2);
        else if (tok == "strm") set(21, 2);
    }
    if (o.flags & (F_RC | F_LK)) w |= rnd(ctx) & 1u;
    if (o.flags & F_AA) w |= (rnd(ctx) & 1u) << 1;
    if (o.flags & (F_OE | F_VRC)) w |= (rnd(ctx) & 1u) << 10;
    return w;
}
} // namespace ppu
