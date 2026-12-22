#include "emit.hpp"

#include <algorithm>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <set>

#if defined(__GNUC__)
#define PPU_PRINTF_FORMAT __attribute__((format(printf, 2, 3)))
#else
#define PPU_PRINTF_FORMAT
#endif

namespace ppu
{
namespace
{
// MASK(mb, me) of the ISA (bit 0 = most significant, wraps when mb > me)
uint64_t ppc_mask_host(unsigned mb, unsigned me)
{
    return mb <= me ? ((~0ull >> mb) & (~0ull << (63 - me))) : ((~0ull >> mb) | (~0ull << (63 - me)));
}

struct Writer
{
    std::string& out;
    explicit Writer(std::string& o) : out(o) {}
    void ln(const char* fmt, ...) PPU_PRINTF_FORMAT
    {
        char buf[1024];
        va_list ap;
        va_start(ap, fmt);
        int n = std::vsnprintf(buf, sizeof buf, fmt, ap);
        va_end(ap);
        out += '\t';
        if (n >= int(sizeof buf))
        {
            std::string big(size_t(n) + 1, '\0');
            va_start(ap, fmt);
            std::vsnprintf(&big[0], big.size(), fmt, ap);
            va_end(ap);
            big.resize(size_t(n));
            out += big;
        }
        else
            out += buf;
        out += '\n';
    }
};

std::string R(unsigned i) { return "ctx.r[" + std::to_string(i) + "]"; }
std::string F(unsigned i) { return "ctx.f[" + std::to_string(i) + "]"; }
std::string V(unsigned i) { return "ctx.v[" + std::to_string(i) + "]"; }
std::string CR(unsigned i) { return "ctx.cr[" + std::to_string(i) + "]"; }

std::string hex32(uint32_t v) { char b[32]; std::snprintf(b, sizeof b, "0x%Xu", v); return b; }
std::string hex64(uint64_t v) { char b[40]; std::snprintf(b, sizeof b, "0x%llXull", (unsigned long long)v); return b; }

// 32-bit effective address expressions
std::string ea_d(unsigned a, int32_t disp)
{
    if (a == 0)
        return hex32(uint32_t(disp));
    if (disp == 0)
        return R(a) + ".u32";
    return "(" + R(a) + ".u32 + " + hex32(uint32_t(disp)) + ")";
}
std::string ea_x(unsigned a, unsigned b)
{
    if (a == 0)
        return R(b) + ".u32";
    return "(" + R(a) + ".u32 + " + R(b) + ".u32)";
}

struct MemSpec
{
    unsigned size;
    bool store, sign, update, indexed, brev, fp, single;
};

bool mem_spec(Op op, MemSpec& m)
{
    //            size store sign upd idx brev fp single
    switch (op)
    {
    case Op::LBZ:   m = { 1, false, false, false, false, false, false, false }; return true;
    case Op::LBZU:  m = { 1, false, false, true, false, false, false, false }; return true;
    case Op::LBZX:  m = { 1, false, false, false, true, false, false, false }; return true;
    case Op::LBZUX: m = { 1, false, false, true, true, false, false, false }; return true;
    case Op::LHZ:   m = { 2, false, false, false, false, false, false, false }; return true;
    case Op::LHZU:  m = { 2, false, false, true, false, false, false, false }; return true;
    case Op::LHZX:  m = { 2, false, false, false, true, false, false, false }; return true;
    case Op::LHZUX: m = { 2, false, false, true, true, false, false, false }; return true;
    case Op::LHA:   m = { 2, false, true, false, false, false, false, false }; return true;
    case Op::LHAU:  m = { 2, false, true, true, false, false, false, false }; return true;
    case Op::LHAX:  m = { 2, false, true, false, true, false, false, false }; return true;
    case Op::LHAUX: m = { 2, false, true, true, true, false, false, false }; return true;
    case Op::LWZ:   m = { 4, false, false, false, false, false, false, false }; return true;
    case Op::LWZU:  m = { 4, false, false, true, false, false, false, false }; return true;
    case Op::LWZX:  m = { 4, false, false, false, true, false, false, false }; return true;
    case Op::LWZUX: m = { 4, false, false, true, true, false, false, false }; return true;
    case Op::LWA:   m = { 4, false, true, false, false, false, false, false }; return true;
    case Op::LWAX:  m = { 4, false, true, false, true, false, false, false }; return true;
    case Op::LWAUX: m = { 4, false, true, true, true, false, false, false }; return true;
    case Op::LD:    m = { 8, false, false, false, false, false, false, false }; return true;
    case Op::LDU:   m = { 8, false, false, true, false, false, false, false }; return true;
    case Op::LDX:   m = { 8, false, false, false, true, false, false, false }; return true;
    case Op::LDUX:  m = { 8, false, false, true, true, false, false, false }; return true;
    case Op::LHBRX: m = { 2, false, false, false, true, true, false, false }; return true;
    case Op::LWBRX: m = { 4, false, false, false, true, true, false, false }; return true;
    case Op::LDBRX: m = { 8, false, false, false, true, true, false, false }; return true;
    case Op::STB:   m = { 1, true, false, false, false, false, false, false }; return true;
    case Op::STBU:  m = { 1, true, false, true, false, false, false, false }; return true;
    case Op::STBX:  m = { 1, true, false, false, true, false, false, false }; return true;
    case Op::STBUX: m = { 1, true, false, true, true, false, false, false }; return true;
    case Op::STH:   m = { 2, true, false, false, false, false, false, false }; return true;
    case Op::STHU:  m = { 2, true, false, true, false, false, false, false }; return true;
    case Op::STHX:  m = { 2, true, false, false, true, false, false, false }; return true;
    case Op::STHUX: m = { 2, true, false, true, true, false, false, false }; return true;
    case Op::STW:   m = { 4, true, false, false, false, false, false, false }; return true;
    case Op::STWU:  m = { 4, true, false, true, false, false, false, false }; return true;
    case Op::STWX:  m = { 4, true, false, false, true, false, false, false }; return true;
    case Op::STWUX: m = { 4, true, false, true, true, false, false, false }; return true;
    case Op::STD:   m = { 8, true, false, false, false, false, false, false }; return true;
    case Op::STDU:  m = { 8, true, false, true, false, false, false, false }; return true;
    case Op::STDX:  m = { 8, true, false, false, true, false, false, false }; return true;
    case Op::STDUX: m = { 8, true, false, true, true, false, false, false }; return true;
    case Op::STHBRX: m = { 2, true, false, false, true, true, false, false }; return true;
    case Op::STWBRX: m = { 4, true, false, false, true, true, false, false }; return true;
    case Op::STDBRX: m = { 8, true, false, false, true, true, false, false }; return true;
    case Op::LFS:   m = { 4, false, false, false, false, false, true, true }; return true;
    case Op::LFSU:  m = { 4, false, false, true, false, false, true, true }; return true;
    case Op::LFSX:  m = { 4, false, false, false, true, false, true, true }; return true;
    case Op::LFSUX: m = { 4, false, false, true, true, false, true, true }; return true;
    case Op::LFD:   m = { 8, false, false, false, false, false, true, false }; return true;
    case Op::LFDU:  m = { 8, false, false, true, false, false, true, false }; return true;
    case Op::LFDX:  m = { 8, false, false, false, true, false, true, false }; return true;
    case Op::LFDUX: m = { 8, false, false, true, true, false, true, false }; return true;
    case Op::STFS:  m = { 4, true, false, false, false, false, true, true }; return true;
    case Op::STFSU: m = { 4, true, false, true, false, false, true, true }; return true;
    case Op::STFSX: m = { 4, true, false, false, true, false, true, true }; return true;
    case Op::STFSUX: m = { 4, true, false, true, true, false, true, true }; return true;
    case Op::STFD:  m = { 8, true, false, false, false, false, true, false }; return true;
    case Op::STFDU: m = { 8, true, false, true, false, false, true, false }; return true;
    case Op::STFDX: m = { 8, true, false, false, true, false, true, false }; return true;
    case Op::STFDUX: m = { 8, true, false, true, true, false, true, false }; return true;
    default: return false;
    }
}

const char* load_macro(unsigned size)
{
    switch (size) { case 1: return "PPC_LOAD_U8"; case 2: return "PPC_LOAD_U16"; case 4: return "PPC_LOAD_U32"; default: return "PPC_LOAD_U64"; }
}
const char* store_macro(unsigned size)
{
    switch (size) { case 1: return "PPC_STORE_U8"; case 2: return "PPC_STORE_U16"; case 4: return "PPC_STORE_U32"; default: return "PPC_STORE_U64"; }
}

std::string lower(const char* s)
{
    std::string r;
    for (; *s; s++)
        r += char(std::tolower(static_cast<unsigned char>(*s)));
    return r;
}

const std::set<std::string>& saturating()
{
    static const std::set<std::string> s = {
        "vaddubs", "vadduhs", "vadduws", "vaddsbs", "vaddshs", "vaddsws", "vsububs", "vsubuhs", "vsubuws", "vsubsbs", "vsubshs",
        "vsubsws", "vpkuhus", "vpkuwus", "vpkshus", "vpkswus", "vpkshss", "vpkswss", "vmhaddshs", "vmhraddshs", "vmsumuhs",
        "vmsumshs", "vsum4ubs", "vsum4sbs", "vsum4shs", "vsum2sws", "vsumsws", "vctuxs", "vctsxs" };
    return s;
}

bool is_vec_alu(Op op) { return op >= Op::VMHADDSHS && op <= Op::VSUMSWS && op != Op::MFVSCR && op != Op::MTVSCR; }

// CR bit branch conditions of bc/bclr/bcctr. Returns the C++ condition ("" = always) and emits the CTR decrement.
std::string branch_condition(Writer& w, const Insn& in, bool uses_ctr)
{
    unsigned bo = in.d, bi = in.a;
    std::string cond;
    if (!(bo & 4) && uses_ctr)
    {
        w.ln("--ctx.ctr.u64;");
        cond = std::string("ctx.ctr.u64 ") + ((bo & 2) ? "== 0" : "!= 0");
    }
    if (!(bo & 16))
    {
        static const char* bit[4] = { "lt", "gt", "eq", "so" };
        std::string c = std::string(((bo & 8) ? "" : "!")) + "ctx.cr[" + std::to_string(bi >> 2) + "]." + bit[bi & 3];
        cond = cond.empty() ? c : cond + " && " + c;
    }
    return cond;
}

} // namespace

Flow emit(const Insn& in, const Env& env, std::string& out)
{
    Writer w(out);
    const unsigned d = in.d, a = in.a, b = in.b, c = in.c;
    const uint32_t addr = in.addr;
    const OpInfo& oi = in.i();
    char cm[160];
    std::snprintf(cm, sizeof cm, "\t// %08X: %s\n", addr, format(in).c_str());
    out += cm;

    auto unimpl = [&](const char* what) {
        w.ln("ps3rt_unimplemented(ctx, 0x%X, \"%s\");", addr, what);
        return Flow::Unimpl;
    };
    auto rc0 = [&](const std::string& reg) {
        if (in.rc)
            w.ln("%s.compare<int64_t>(%s.s64, 0, ctx.xer);", CR(0).c_str(), reg.c_str());
    };
    auto call = [&](uint32_t target) -> bool {
        std::string n = env.func_name ? env.func_name(target) : std::string();
        if (n.empty())
            return false;
        w.ln("%s(ctx, base);", n.c_str());
        return true;
    };
    auto inside = [&](uint32_t t) { return t >= env.fn_begin && t < env.fn_end; };
    auto goto_target = [&](uint32_t t, const std::string& prefix) {
        if (env.poll && t <= addr)
            w.ln("%s{ PS3RT_POLL(); goto loc_%X; }", prefix.c_str(), t);
        else
            w.ln("%sgoto loc_%X;", prefix.c_str(), t);
    };

    // Vector ALU table-driven path
    if (is_vec_alu(in.op))
    {
        std::string name = lower(oi.name);
        std::string args;
        const std::string fmtstr = oi.fmt;
        if (fmtstr == "d,a,b") args = V(a) + ", " + V(b);
        else if (fmtstr == "d,b") args = V(b);
        else if (fmtstr == "d,b,uimm") args = V(b) + ", " + std::to_string(a);
        else if (fmtstr == "d,a,b,c") args = V(a) + ", " + V(b) + ", " + V(c);
        else if (fmtstr == "d,a,c,b") args = V(a) + ", " + V(c) + ", " + V(b);
        else if (fmtstr == "d,a,b,shb") args = V(a) + ", " + V(b) + ", " + std::to_string((in.raw >> 6) & 15);
        else if (fmtstr == "d,simm5") args = std::to_string(int32_t(in.a << 27) >> 27);
        else
            return unimpl("vector operand format");
        if (saturating().count(name))
            args += ", ctx.vscr";
        w.ln("%s = ppc_%s(%s);", V(d).c_str(), name.c_str(), args.c_str());
        if (in.rc)
            w.ln("%s(%s, %s);", in.op == Op::VCMPBFP ? "ppc_vcmpbfp_cr6" : "ppc_vcmp_cr6", CR(6).c_str(), V(d).c_str());
        return Flow::Next;
    }

    MemSpec m;
    if (mem_spec(in.op, m))
    {
        const bool ds_or_d = !m.indexed;
        // effective address; update forms use the full 64-bit sum for the RA write back
        std::string ea;
        if (m.update)
        {
            if (ds_or_d)
                w.ln("{ uint64_t ea64 = %s.u64 + uint64_t(int64_t(%d)); uint32_t ea = uint32_t(ea64);", R(a).c_str(), in.simm);
            else
                w.ln("{ uint64_t ea64 = %s.u64 + %s.u64; uint32_t ea = uint32_t(ea64);", R(a).c_str(), R(b).c_str());
            ea = "ea";
        }
        else
        {
            ea = ds_or_d ? ea_d(a, in.simm) : ea_x(a, b);
            w.ln("{ uint32_t ea = %s;", ea.c_str());
            ea = "ea";
        }
        if (!m.store)
        {
            std::string val = std::string(load_macro(m.size)) + "(ea)";
            if (m.brev)
                val = std::string("ppc_bswap") + std::to_string(m.size * 8) + "(" + val + ")";
            if (m.fp)
            {
                if (m.single)
                    w.ln("%s.f64 = ppc_lfs(%s);", F(d).c_str(), val.c_str());
                else
                    w.ln("%s.u64 = %s;", F(d).c_str(), val.c_str());
            }
            else if (m.sign)
            {
                const char* t = m.size == 2 ? "int16_t" : "int32_t";
                w.ln("%s.s64 = %s(%s);", R(d).c_str(), t, val.c_str());
            }
            else
                w.ln("%s.u64 = %s;", R(d).c_str(), val.c_str());
        }
        else
        {
            std::string val;
            if (m.fp)
                val = m.single ? "ppc_stfs(" + F(d) + ".f64)" : F(d) + ".u64";
            else
                val = R(d) + (m.size == 1 ? ".u8" : m.size == 2 ? ".u16" : m.size == 4 ? ".u32" : ".u64");
            if (m.brev)
                val = std::string("ppc_bswap") + std::to_string(m.size * 8) + "(" + val + ")";
            w.ln("%s(ea, %s);", store_macro(m.size), val.c_str());
        }
        if (m.update)
            w.ln("%s.u64 = ea64;", R(a).c_str());
        w.ln("}");
        return Flow::Next;
    }

    switch (in.op)
    {
    // ---------------------------------------------------------------- integer arithmetic
    case Op::ADDI:
        if (a == 0) w.ln("%s.s64 = %d;", R(d).c_str(), in.simm);
        else w.ln("%s.s64 = %s.s64 + %d;", R(d).c_str(), R(a).c_str(), in.simm);
        return Flow::Next;
    case Op::ADDIS:
        if (a == 0) w.ln("%s.s64 = %d;", R(d).c_str(), in.simm * 65536);
        else w.ln("%s.s64 = %s.s64 + %d;", R(d).c_str(), R(a).c_str(), in.simm * 65536);
        return Flow::Next;
    case Op::ADDIC:
    case Op::ADDIC_:
        w.ln("{ uint64_t x = %s.u64, y = uint64_t(int64_t(%d)), r = x + y; %s.ca = r < x; %s.u64 = r; }", R(a).c_str(), in.simm, "ctx.xer", R(d).c_str());
        if (in.op == Op::ADDIC_)
            w.ln("%s.compare<int64_t>(%s.s64, 0, ctx.xer);", CR(0).c_str(), R(d).c_str());
        return Flow::Next;
    case Op::SUBFIC:
        w.ln("{ uint64_t x = %s.u64, y = uint64_t(int64_t(%d)); ctx.xer.ca = y >= x; %s.u64 = y - x; }", R(a).c_str(), in.simm, R(d).c_str());
        return Flow::Next;
    case Op::MULLI:
        w.ln("%s.s64 = int64_t(uint64_t(%s.s64) * uint64_t(int64_t(%d)));", R(d).c_str(), R(a).c_str(), in.simm);
        return Flow::Next;
    case Op::ADD:
        w.ln("{ uint64_t x = %s.u64, y = %s.u64, r = x + y; %s.u64 = r;%s }", R(a).c_str(), R(b).c_str(), R(d).c_str(),
             in.oe ? " ppc_set_ov(ctx.xer, ppc_add_ov64(x, y, r));" : "");
        rc0(R(d));
        return Flow::Next;
    case Op::SUBF:
        w.ln("{ uint64_t x = %s.u64, y = %s.u64, r = y - x; %s.u64 = r;%s }", R(a).c_str(), R(b).c_str(), R(d).c_str(),
             in.oe ? " ppc_set_ov(ctx.xer, ppc_sub_ov64(y, x, r));" : "");
        rc0(R(d));
        return Flow::Next;
    case Op::NEG:
        w.ln("{ uint64_t x = %s.u64; %s.u64 = 0 - x;%s }", R(a).c_str(), R(d).c_str(), in.oe ? " ppc_set_ov(ctx.xer, x == 0x8000000000000000ull);" : "");
        rc0(R(d));
        return Flow::Next;
    case Op::ADDC: case Op::ADDE: case Op::ADDZE: case Op::ADDME:
    case Op::SUBFC: case Op::SUBFE: case Op::SUBFZE: case Op::SUBFME:
    {
        std::string x, y, cin;
        switch (in.op)
        {
        case Op::ADDC: x = R(a) + ".u64"; y = R(b) + ".u64"; cin = "0"; break;
        case Op::ADDE: x = R(a) + ".u64"; y = R(b) + ".u64"; cin = "ctx.xer.ca"; break;
        case Op::ADDZE: x = R(a) + ".u64"; y = "0"; cin = "ctx.xer.ca"; break;
        case Op::ADDME: x = R(a) + ".u64"; y = "~0ull"; cin = "ctx.xer.ca"; break;
        case Op::SUBFC: x = "~" + R(a) + ".u64"; y = R(b) + ".u64"; cin = "1"; break;
        case Op::SUBFE: x = "~" + R(a) + ".u64"; y = R(b) + ".u64"; cin = "ctx.xer.ca"; break;
        case Op::SUBFZE: x = "~" + R(a) + ".u64"; y = "0"; cin = "ctx.xer.ca"; break;
        default: x = "~" + R(a) + ".u64"; y = "~0ull"; cin = "ctx.xer.ca"; break; // SUBFME
        }
        w.ln("{ uint64_t x = %s, y = %s; uint8_t ca; uint64_t r = ppc_adc64(x, y, uint8_t(%s), ca); ctx.xer.ca = ca; %s.u64 = r;%s }", x.c_str(),
             y.c_str(), cin.c_str(), R(d).c_str(), in.oe ? " ppc_set_ov(ctx.xer, ppc_add_ov64(x, y, r));" : "");
        rc0(R(d));
        return Flow::Next;
    }
    case Op::MULLW:
        w.ln("{ int64_t p = int64_t(%s.s32) * int64_t(%s.s32); %s.s64 = p;%s }", R(a).c_str(), R(b).c_str(), R(d).c_str(),
             in.oe ? " ppc_set_ov(ctx.xer, p != int64_t(int32_t(p)));" : "");
        rc0(R(d));
        return Flow::Next;
    case Op::MULLD:
        w.ln("{ int64_t x = %s.s64, y = %s.s64; %s.u64 = uint64_t(x) * uint64_t(y);%s }", R(a).c_str(), R(b).c_str(), R(d).c_str(),
             in.oe ? " ppc_set_ov(ctx.xer, ppc_mulld_ov(x, y));" : "");
        rc0(R(d));
        return Flow::Next;
    case Op::MULHW: w.ln("%s.s64 = ppc_mulhw(%s.s32, %s.s32);", R(d).c_str(), R(a).c_str(), R(b).c_str()); rc0(R(d)); return Flow::Next;
    case Op::MULHWU: w.ln("%s.u64 = ppc_mulhwu(%s.u32, %s.u32);", R(d).c_str(), R(a).c_str(), R(b).c_str()); rc0(R(d)); return Flow::Next;
    case Op::MULHD: w.ln("%s.s64 = ppc_mulhd(%s.s64, %s.s64);", R(d).c_str(), R(a).c_str(), R(b).c_str()); rc0(R(d)); return Flow::Next;
    case Op::MULHDU: w.ln("%s.u64 = ppc_mulhdu(%s.u64, %s.u64);", R(d).c_str(), R(a).c_str(), R(b).c_str()); rc0(R(d)); return Flow::Next;
    case Op::DIVW:
        w.ln("{ bool ov; %s.s64 = ppc_divw(%s.s32, %s.s32, ov);%s }", R(d).c_str(), R(a).c_str(), R(b).c_str(), in.oe ? " ppc_set_ov(ctx.xer, ov);" : "");
        rc0(R(d));
        return Flow::Next;
    case Op::DIVWU:
        w.ln("{ bool ov; %s.u64 = ppc_divwu(%s.u32, %s.u32, ov);%s }", R(d).c_str(), R(a).c_str(), R(b).c_str(), in.oe ? " ppc_set_ov(ctx.xer, ov);" : "");
        rc0(R(d));
        return Flow::Next;
    case Op::DIVD:
        w.ln("{ bool ov; %s.s64 = ppc_divd(%s.s64, %s.s64, ov);%s }", R(d).c_str(), R(a).c_str(), R(b).c_str(), in.oe ? " ppc_set_ov(ctx.xer, ov);" : "");
        rc0(R(d));
        return Flow::Next;
    case Op::DIVDU:
        w.ln("{ bool ov; %s.u64 = ppc_divdu(%s.u64, %s.u64, ov);%s }", R(d).c_str(), R(a).c_str(), R(b).c_str(), in.oe ? " ppc_set_ov(ctx.xer, ov);" : "");
        rc0(R(d));
        return Flow::Next;

    // ---------------------------------------------------------------- compare
    case Op::CMP:
        if ((in.raw >> 21) & 1) w.ln("%s.compare<int64_t>(%s.s64, %s.s64, ctx.xer);", CR((in.raw >> 23) & 7).c_str(), R(a).c_str(), R(b).c_str());
        else w.ln("%s.compare<int32_t>(%s.s32, %s.s32, ctx.xer);", CR((in.raw >> 23) & 7).c_str(), R(a).c_str(), R(b).c_str());
        return Flow::Next;
    case Op::CMPL:
        if ((in.raw >> 21) & 1) w.ln("%s.compare<uint64_t>(%s.u64, %s.u64, ctx.xer);", CR((in.raw >> 23) & 7).c_str(), R(a).c_str(), R(b).c_str());
        else w.ln("%s.compare<uint32_t>(%s.u32, %s.u32, ctx.xer);", CR((in.raw >> 23) & 7).c_str(), R(a).c_str(), R(b).c_str());
        return Flow::Next;
    case Op::CMPI:
        if ((in.raw >> 21) & 1) w.ln("%s.compare<int64_t>(%s.s64, %d, ctx.xer);", CR((in.raw >> 23) & 7).c_str(), R(a).c_str(), in.simm);
        else w.ln("%s.compare<int32_t>(%s.s32, %d, ctx.xer);", CR((in.raw >> 23) & 7).c_str(), R(a).c_str(), in.simm);
        return Flow::Next;
    case Op::CMPLI:
        if ((in.raw >> 21) & 1) w.ln("%s.compare<uint64_t>(%s.u64, %u, ctx.xer);", CR((in.raw >> 23) & 7).c_str(), R(a).c_str(), in.uimm);
        else w.ln("%s.compare<uint32_t>(%s.u32, %u, ctx.xer);", CR((in.raw >> 23) & 7).c_str(), R(a).c_str(), in.uimm);
        return Flow::Next;

    // ---------------------------------------------------------------- logical
    case Op::AND: w.ln("%s.u64 = %s.u64 & %s.u64;", R(a).c_str(), R(d).c_str(), R(b).c_str()); rc0(R(a)); return Flow::Next;
    case Op::ANDC: w.ln("%s.u64 = %s.u64 & ~%s.u64;", R(a).c_str(), R(d).c_str(), R(b).c_str()); rc0(R(a)); return Flow::Next;
    case Op::OR: w.ln("%s.u64 = %s.u64 | %s.u64;", R(a).c_str(), R(d).c_str(), R(b).c_str()); rc0(R(a)); return Flow::Next;
    case Op::ORC: w.ln("%s.u64 = %s.u64 | ~%s.u64;", R(a).c_str(), R(d).c_str(), R(b).c_str()); rc0(R(a)); return Flow::Next;
    case Op::XOR: w.ln("%s.u64 = %s.u64 ^ %s.u64;", R(a).c_str(), R(d).c_str(), R(b).c_str()); rc0(R(a)); return Flow::Next;
    case Op::NAND: w.ln("%s.u64 = ~(%s.u64 & %s.u64);", R(a).c_str(), R(d).c_str(), R(b).c_str()); rc0(R(a)); return Flow::Next;
    case Op::NOR: w.ln("%s.u64 = ~(%s.u64 | %s.u64);", R(a).c_str(), R(d).c_str(), R(b).c_str()); rc0(R(a)); return Flow::Next;
    case Op::EQV: w.ln("%s.u64 = ~(%s.u64 ^ %s.u64);", R(a).c_str(), R(d).c_str(), R(b).c_str()); rc0(R(a)); return Flow::Next;
    case Op::ORI: if (in.raw == 0x60000000) { w.ln("// nop"); return Flow::Next; }
                  w.ln("%s.u64 = %s.u64 | %uull;", R(a).c_str(), R(d).c_str(), in.uimm); return Flow::Next;
    case Op::ORIS: w.ln("%s.u64 = %s.u64 | %lluull;", R(a).c_str(), R(d).c_str(), (unsigned long long)in.uimm << 16); return Flow::Next;
    case Op::XORI: w.ln("%s.u64 = %s.u64 ^ %uull;", R(a).c_str(), R(d).c_str(), in.uimm); return Flow::Next;
    case Op::XORIS: w.ln("%s.u64 = %s.u64 ^ %lluull;", R(a).c_str(), R(d).c_str(), (unsigned long long)in.uimm << 16); return Flow::Next;
    case Op::ANDI_: w.ln("%s.u64 = %s.u64 & %uull;", R(a).c_str(), R(d).c_str(), in.uimm); w.ln("%s.compare<int64_t>(%s.s64, 0, ctx.xer);", CR(0).c_str(), R(a).c_str()); return Flow::Next;
    case Op::ANDIS_: w.ln("%s.u64 = %s.u64 & %lluull;", R(a).c_str(), R(d).c_str(), (unsigned long long)in.uimm << 16); w.ln("%s.compare<int64_t>(%s.s64, 0, ctx.xer);", CR(0).c_str(), R(a).c_str()); return Flow::Next;
    case Op::EXTSB: w.ln("%s.s64 = %s.s8;", R(a).c_str(), R(d).c_str()); rc0(R(a)); return Flow::Next;
    case Op::EXTSH: w.ln("%s.s64 = %s.s16;", R(a).c_str(), R(d).c_str()); rc0(R(a)); return Flow::Next;
    case Op::EXTSW: w.ln("%s.s64 = %s.s32;", R(a).c_str(), R(d).c_str()); rc0(R(a)); return Flow::Next;
    case Op::CNTLZW: w.ln("%s.u64 = ppc_cntlzw(%s.u32);", R(a).c_str(), R(d).c_str()); rc0(R(a)); return Flow::Next;
    case Op::CNTLZD: w.ln("%s.u64 = ppc_cntlzd(%s.u64);", R(a).c_str(), R(d).c_str()); rc0(R(a)); return Flow::Next;
    case Op::POPCNTB: w.ln("%s.u64 = ppc_popcntb(%s.u64);", R(a).c_str(), R(d).c_str()); return Flow::Next;

    // ---------------------------------------------------------------- shifts, rotates
    case Op::SLW: w.ln("%s.u64 = ppc_slw(%s.u64, %s.u64);", R(a).c_str(), R(d).c_str(), R(b).c_str()); rc0(R(a)); return Flow::Next;
    case Op::SRW: w.ln("%s.u64 = ppc_srw(%s.u64, %s.u64);", R(a).c_str(), R(d).c_str(), R(b).c_str()); rc0(R(a)); return Flow::Next;
    case Op::SLD: w.ln("%s.u64 = ppc_sld(%s.u64, %s.u64);", R(a).c_str(), R(d).c_str(), R(b).c_str()); rc0(R(a)); return Flow::Next;
    case Op::SRD: w.ln("%s.u64 = ppc_srd(%s.u64, %s.u64);", R(a).c_str(), R(d).c_str(), R(b).c_str()); rc0(R(a)); return Flow::Next;
    case Op::SRAW:
        w.ln("{ uint8_t ca; %s.s64 = ppc_sraw(%s.u64, %s.u64, ca); ctx.xer.ca = ca; }", R(a).c_str(), R(d).c_str(), R(b).c_str());
        rc0(R(a));
        return Flow::Next;
    case Op::SRAD:
        w.ln("{ uint8_t ca; %s.s64 = ppc_srad(%s.u64, %s.u64, ca); ctx.xer.ca = ca; }", R(a).c_str(), R(d).c_str(), R(b).c_str());
        rc0(R(a));
        return Flow::Next;
    case Op::SRAWI:
        w.ln("{ uint8_t ca; %s.s64 = ppc_sraw(%s.u64, %u, ca); ctx.xer.ca = ca; }", R(a).c_str(), R(d).c_str(), in.sh5);
        rc0(R(a));
        return Flow::Next;
    case Op::SRADI:
        w.ln("{ uint8_t ca; %s.s64 = ppc_srad(%s.u64, %u, ca); ctx.xer.ca = ca; }", R(a).c_str(), R(d).c_str(), in.sh6);
        rc0(R(a));
        return Flow::Next;
    case Op::RLWINM:
    {
        uint64_t mask = ppc_mask_host(in.mb5 + 32u, in.me5 + 32u);
        w.ln("%s.u64 = ppc_rotl32x2(%s.u64, %u) & %s;", R(a).c_str(), R(d).c_str(), in.sh5, hex64(mask).c_str());
        rc0(R(a));
        return Flow::Next;
    }
    case Op::RLWNM:
    {
        uint64_t mask = ppc_mask_host(in.mb5 + 32u, in.me5 + 32u);
        w.ln("%s.u64 = ppc_rotl32x2(%s.u64, %s.u32 & 31) & %s;", R(a).c_str(), R(d).c_str(), R(b).c_str(), hex64(mask).c_str());
        rc0(R(a));
        return Flow::Next;
    }
    case Op::RLWIMI:
    {
        uint64_t mask = ppc_mask_host(in.mb5 + 32u, in.me5 + 32u);
        w.ln("%s.u64 = (ppc_rotl32x2(%s.u64, %u) & %s) | (%s.u64 & %s);", R(a).c_str(), R(d).c_str(), in.sh5, hex64(mask).c_str(), R(a).c_str(), hex64(~mask).c_str());
        rc0(R(a));
        return Flow::Next;
    }
    case Op::RLDICL:
        w.ln("%s.u64 = ppc_rotl64(%s.u64, %u) & %s;", R(a).c_str(), R(d).c_str(), in.sh6, hex64(ppc_mask_host(in.mb6, 63)).c_str());
        rc0(R(a));
        return Flow::Next;
    case Op::RLDICR:
        w.ln("%s.u64 = ppc_rotl64(%s.u64, %u) & %s;", R(a).c_str(), R(d).c_str(), in.sh6, hex64(ppc_mask_host(0, in.mb6)).c_str());
        rc0(R(a));
        return Flow::Next;
    case Op::RLDIC:
        w.ln("%s.u64 = ppc_rotl64(%s.u64, %u) & %s;", R(a).c_str(), R(d).c_str(), in.sh6, hex64(ppc_mask_host(in.mb6, 63 - in.sh6)).c_str());
        rc0(R(a));
        return Flow::Next;
    case Op::RLDIMI:
    {
        uint64_t mask = ppc_mask_host(in.mb6, 63 - in.sh6);
        w.ln("%s.u64 = (ppc_rotl64(%s.u64, %u) & %s) | (%s.u64 & %s);", R(a).c_str(), R(d).c_str(), in.sh6, hex64(mask).c_str(), R(a).c_str(), hex64(~mask).c_str());
        rc0(R(a));
        return Flow::Next;
    }
    case Op::RLDCL:
        w.ln("%s.u64 = ppc_rotl64(%s.u64, %s.u32 & 63) & %s;", R(a).c_str(), R(d).c_str(), R(b).c_str(), hex64(ppc_mask_host(in.mb6, 63)).c_str());
        rc0(R(a));
        return Flow::Next;
    case Op::RLDCR:
        w.ln("%s.u64 = ppc_rotl64(%s.u64, %s.u32 & 63) & %s;", R(a).c_str(), R(d).c_str(), R(b).c_str(), hex64(ppc_mask_host(0, in.mb6)).c_str());
        rc0(R(a));
        return Flow::Next;

    // ---------------------------------------------------------------- branches
    case Op::B:
        if (in.lk)
        {
            if (in.target == addr + 4)
            {
                w.ln("ctx.lr = 0x%X; // get-program-counter idiom", addr + 4);
                return Flow::Next;
            }
            w.ln("ctx.lr = 0x%X;", addr + 4);
            if (!call(in.target))
                return unimpl("bl to an address that is not a function");
            return Flow::Next;
        }
        if (inside(in.target))
        {
            goto_target(in.target, "");
            return Flow::End;
        }
        if (!call(in.target))
            return unimpl("b to an address that is not a function");
        w.ln("return;");
        return Flow::End;
    case Op::BC:
    {
        std::string cond = branch_condition(w, in, true);
        const bool always = cond.empty();
        std::string pre = always ? "" : "if (" + cond + ") ";
        if (in.lk && in.target == addr + 4)
        {
            w.ln("ctx.lr = 0x%X; // bcl .+4: get-program-counter idiom", addr + 4);
            return Flow::Next;
        }
        if (in.lk)
        {
            // conditional call: sets LR and calls when taken
            if (!env.func_name || env.func_name(in.target).empty())
                return unimpl("bcl to an address that is not a function");
            w.ln("%s{ ctx.lr = 0x%X; %s(ctx, base); }", pre.c_str(), addr + 4, env.func_name(in.target).c_str());
            return Flow::Next;
        }
        if (inside(in.target))
        {
            goto_target(in.target, pre);
            return always ? Flow::End : Flow::Next;
        }
        if (!env.func_name || env.func_name(in.target).empty())
            return unimpl("bc to an address that is not a function");
        w.ln("%s{ %s(ctx, base); return; }", pre.c_str(), env.func_name(in.target).c_str());
        return always ? Flow::End : Flow::Next;
    }
    case Op::BCLR:
    {
        std::string cond = branch_condition(w, in, true);
        std::string pre = cond.empty() ? "" : "if (" + cond + ") ";
        if (in.lk)
        {
            w.ln("%s{ uint32_t t = uint32_t(ctx.lr); ctx.lr = 0x%X; ps3rt_call_indirect(ctx, base, t); }", pre.c_str(), addr + 4);
            return Flow::Next;
        }
        w.ln("%sreturn;", pre.c_str());
        return cond.empty() ? Flow::End : Flow::Next;
    }
    case Op::BCCTR:
    {
        std::string cond = branch_condition(w, in, false); // bcctr never decrements CTR
        std::string pre = cond.empty() ? "" : "if (" + cond + ") ";
        if (in.lk)
        {
            w.ln("%s{ ctx.lr = 0x%X; ps3rt_call_indirect(ctx, base, ctx.ctr.u32); }", pre.c_str(), addr + 4);
            return Flow::Next;
        }
        if (cond.empty() && env.jump_targets && !env.jump_targets->empty())
        {
            w.ln("switch (ctx.ctr.u32) {");
            for (uint32_t t : *env.jump_targets)
                w.ln("case 0x%X: %sgoto loc_%X;", t, (env.poll && t <= addr) ? "PS3RT_POLL(); " : "", t);
            w.ln("default: ps3rt_unimplemented(ctx, 0x%X, \"jump table index out of range\");", addr);
            w.ln("}");
            return Flow::End;
        }
        w.ln("%s{ ps3rt_call_indirect(ctx, base, ctx.ctr.u32); return; }", pre.c_str());
        return cond.empty() ? Flow::End : Flow::Next;
    }
    case Op::SC:
        if (((in.raw >> 5) & 0x7F) != 0)
            return unimpl("sc with LEV != 0 (hypervisor call)");
        w.ln("ps3rt_syscall(ctx, base);");
        return Flow::Next;
    case Op::TW: case Op::TD: case Op::TWI: case Op::TDI:
    {
        const bool imm = in.op == Op::TWI || in.op == Op::TDI;
        const bool dw = in.op == Op::TD || in.op == Op::TDI;
        std::string lhs = dw ? R(a) + ".s64" : "int64_t(" + R(a) + ".s32)";
        std::string rhs = imm ? std::to_string(in.simm) : (dw ? R(b) + ".s64" : "int64_t(" + R(b) + ".s32)");
        if (d == 0)
            w.ln("// trap never");
        else if (d == 31)
            w.ln("ps3rt_trap(ctx, base, 0x%X);", addr);
        else
            w.ln("if (ppc_trap_cond(%u, %s, %s)) ps3rt_trap(ctx, base, 0x%X);", d, lhs.c_str(), rhs.c_str(), addr);
        return Flow::Next;
    }

    // ---------------------------------------------------------------- CR, SPR
    case Op::MCRF: w.ln("%s = %s;", CR((in.raw >> 23) & 7).c_str(), CR((in.raw >> 18) & 7).c_str()); return Flow::Next;
    case Op::CRAND: case Op::CROR: case Op::CRXOR: case Op::CRNAND: case Op::CRNOR: case Op::CREQV: case Op::CRANDC: case Op::CRORC:
    {
        const char* e = "";
        switch (in.op)
        {
        case Op::CRAND: e = "x && y"; break;
        case Op::CROR: e = "x || y"; break;
        case Op::CRXOR: e = "x != y"; break;
        case Op::CRNAND: e = "!(x && y)"; break;
        case Op::CRNOR: e = "!(x || y)"; break;
        case Op::CREQV: e = "x == y"; break;
        case Op::CRANDC: e = "x && !y"; break;
        default: e = "x || !y"; break;
        }
        w.ln("{ bool x = ppc_crbit(ctx, %u), y = ppc_crbit(ctx, %u); ppc_set_crbit(ctx, %u, %s); }", a, b, d, e);
        return Flow::Next;
    }
    case Op::MFCR: w.ln("%s.u64 = ppc_mfcr(ctx);", R(d).c_str()); return Flow::Next;
    case Op::MFOCRF:
    {
        unsigned fxm = (in.raw >> 12) & 0xFF;
        unsigned f = 0;
        for (unsigned i = 0; i < 8; i++)
            if (fxm & (0x80u >> i)) f = i;
        // the other CR fields of the destination are architecturally undefined; zero keeps results deterministic
        w.ln("%s.u64 = uint64_t(%s.pack()) << %u;", R(d).c_str(), CR(f).c_str(), 28 - 4 * f);
        return Flow::Next;
    }
    case Op::MTCRF: case Op::MTOCRF: w.ln("ppc_mtcrf(ctx, %u, %s.u32);", (in.raw >> 12) & 0xFF, R(d).c_str()); return Flow::Next;
    case Op::MCRXR:
        w.ln("%s.unpack((ctx.xer.so << 3) | (ctx.xer.ov << 2) | (ctx.xer.ca << 1)); ctx.xer.so = ctx.xer.ov = ctx.xer.ca = 0;", CR((in.raw >> 23) & 7).c_str());
        return Flow::Next;
    case Op::MFSPR: case Op::MFTB:
    {
        unsigned spr = ((in.raw >> 16) & 31) | (((in.raw >> 11) & 31) << 5);
        switch (spr)
        {
        case 1: w.ln("%s.u64 = ppc_mfxer(ctx);", R(d).c_str()); return Flow::Next;
        case 8: w.ln("%s.u64 = ctx.lr;", R(d).c_str()); return Flow::Next;
        case 9: w.ln("%s.u64 = ctx.ctr.u64;", R(d).c_str()); return Flow::Next;
        case 256: w.ln("%s.u64 = ctx.vrsave;", R(d).c_str()); return Flow::Next;
        case 268: w.ln("%s.u64 = ps3rt_timebase();", R(d).c_str()); return Flow::Next;
        case 269: w.ln("%s.u64 = ps3rt_timebase() >> 32;", R(d).c_str()); return Flow::Next;
        default: { char t[64]; std::snprintf(t, sizeof t, "mfspr %u", spr); return unimpl(t); }
        }
    }
    case Op::MTSPR:
    {
        unsigned spr = ((in.raw >> 16) & 31) | (((in.raw >> 11) & 31) << 5);
        switch (spr)
        {
        case 1: w.ln("ppc_mtxer(ctx, %s.u32);", R(d).c_str()); return Flow::Next;
        case 8: w.ln("ctx.lr = %s.u64;", R(d).c_str()); return Flow::Next;
        case 9: w.ln("ctx.ctr.u64 = %s.u64;", R(d).c_str()); return Flow::Next;
        case 256: w.ln("ctx.vrsave = %s.u32;", R(d).c_str()); return Flow::Next;
        default: { char t[64]; std::snprintf(t, sizeof t, "mtspr %u", spr); return unimpl(t); }
        }
    }
    case Op::MFMSR: w.ln("%s.u64 = ctx.msr;", R(d).c_str()); return Flow::Next;

    // ---------------------------------------------------------------- memory ordering, cache
    case Op::SYNC: case Op::EIEIO: w.ln("ps3rt_fence();"); return Flow::Next;
    case Op::ISYNC: w.ln("// isync"); return Flow::Next;
    case Op::DCBZ: w.ln("ppc_dcbz(base, %s);", (a == 0 ? R(b) + ".u32" : "(" + R(a) + ".u32 + " + R(b) + ".u32)").c_str()); return Flow::Next;
    case Op::DCBT: case Op::DCBTST: case Op::DCBF: case Op::DCBST: case Op::ICBI: case Op::DST: case Op::DSTST: case Op::DSS:
        w.ln("// cache hint");
        return Flow::Next;
    case Op::LWARX: w.ln("%s.u64 = ppc_lwarx(ctx, base, %s);", R(d).c_str(), ea_x(a, b).c_str()); return Flow::Next;
    case Op::LDARX: w.ln("%s.u64 = ppc_ldarx(ctx, base, %s);", R(d).c_str(), ea_x(a, b).c_str()); return Flow::Next;
    case Op::STWCX_:
        w.ln("%s.lt = 0; %s.gt = 0; %s.eq = ppc_stwcx(ctx, base, %s, %s.u32); %s.so = ctx.xer.so;", CR(0).c_str(), CR(0).c_str(), CR(0).c_str(), ea_x(a, b).c_str(), R(d).c_str(), CR(0).c_str());
        return Flow::Next;
    case Op::STDCX_:
        w.ln("%s.lt = 0; %s.gt = 0; %s.eq = ppc_stdcx(ctx, base, %s, %s.u64); %s.so = ctx.xer.so;", CR(0).c_str(), CR(0).c_str(), CR(0).c_str(), ea_x(a, b).c_str(), R(d).c_str(), CR(0).c_str());
        return Flow::Next;
    case Op::LSWI: w.ln("ppc_lsw(ctx, base, %s, %u, %u);", a == 0 ? "0u" : (R(a) + ".u32").c_str(), ((in.raw >> 11) & 31) ? ((in.raw >> 11) & 31) : 32u, d); return Flow::Next;
    case Op::STSWI: w.ln("ppc_stsw(ctx, base, %s, %u, %u);", a == 0 ? "0u" : (R(a) + ".u32").c_str(), ((in.raw >> 11) & 31) ? ((in.raw >> 11) & 31) : 32u, d); return Flow::Next;
    case Op::LSWX: w.ln("ppc_lsw(ctx, base, %s, ctx.xer.bytecount, %u);", ea_x(a, b).c_str(), d); return Flow::Next;
    case Op::STSWX: w.ln("ppc_stsw(ctx, base, %s, ctx.xer.bytecount, %u);", ea_x(a, b).c_str(), d); return Flow::Next;
    case Op::LMW:
        w.ln("{ uint32_t ea = %s; for (unsigned i = %u; i < 32; i++, ea += 4) ctx.r[i].u64 = PPC_LOAD_U32(ea); }", ea_d(a, in.simm).c_str(), d);
        return Flow::Next;
    case Op::STMW:
        w.ln("{ uint32_t ea = %s; for (unsigned i = %u; i < 32; i++, ea += 4) PPC_STORE_U32(ea, ctx.r[i].u32); }", ea_d(a, in.simm).c_str(), d);
        return Flow::Next;

    // ---------------------------------------------------------------- floating point
    case Op::FADD: w.ln("%s.f64 = %s.f64 + %s.f64;", F(d).c_str(), F(a).c_str(), F(b).c_str()); break;
    case Op::FSUB: w.ln("%s.f64 = %s.f64 - %s.f64;", F(d).c_str(), F(a).c_str(), F(b).c_str()); break;
    case Op::FMUL: w.ln("%s.f64 = %s.f64 * %s.f64;", F(d).c_str(), F(a).c_str(), F(c).c_str()); break;
    case Op::FDIV: w.ln("%s.f64 = %s.f64 / %s.f64;", F(d).c_str(), F(a).c_str(), F(b).c_str()); break;
    case Op::FADDS: w.ln("%s.f64 = ppc_f32(%s.f64 + %s.f64);", F(d).c_str(), F(a).c_str(), F(b).c_str()); break;
    case Op::FSUBS: w.ln("%s.f64 = ppc_f32(%s.f64 - %s.f64);", F(d).c_str(), F(a).c_str(), F(b).c_str()); break;
    case Op::FMULS: w.ln("%s.f64 = ppc_f32(%s.f64 * %s.f64);", F(d).c_str(), F(a).c_str(), F(c).c_str()); break;
    case Op::FDIVS: w.ln("%s.f64 = ppc_f32(%s.f64 / %s.f64);", F(d).c_str(), F(a).c_str(), F(b).c_str()); break;
    case Op::FSQRT: w.ln("%s.f64 = std::sqrt(%s.f64);", F(d).c_str(), F(b).c_str()); break;
    case Op::FSQRTS: w.ln("%s.f64 = ppc_f32(std::sqrt(%s.f64));", F(d).c_str(), F(b).c_str()); break;
    case Op::FRES: w.ln("%s.f64 = ppc_fres(%s.f64);", F(d).c_str(), F(b).c_str()); break;
    case Op::FRSQRTE: w.ln("%s.f64 = ppc_frsqrte(%s.f64);", F(d).c_str(), F(b).c_str()); break;
    case Op::FRSQRTES: w.ln("%s.f64 = ppc_f32(ppc_frsqrte(%s.f64));", F(d).c_str(), F(b).c_str()); break;
    case Op::FMADD: w.ln("%s.f64 = ppc_fmadd(%s.f64, %s.f64, %s.f64);", F(d).c_str(), F(a).c_str(), F(c).c_str(), F(b).c_str()); break;
    case Op::FMSUB: w.ln("%s.f64 = ppc_fmadd(%s.f64, %s.f64, -%s.f64);", F(d).c_str(), F(a).c_str(), F(c).c_str(), F(b).c_str()); break;
    case Op::FNMADD: w.ln("%s.f64 = -ppc_fmadd(%s.f64, %s.f64, %s.f64);", F(d).c_str(), F(a).c_str(), F(c).c_str(), F(b).c_str()); break;
    case Op::FNMSUB: w.ln("%s.f64 = -ppc_fmadd(%s.f64, %s.f64, -%s.f64);", F(d).c_str(), F(a).c_str(), F(c).c_str(), F(b).c_str()); break;
    case Op::FMADDS: w.ln("%s.f64 = ppc_fmadds(%s.f64, %s.f64, %s.f64);", F(d).c_str(), F(a).c_str(), F(c).c_str(), F(b).c_str()); break;
    case Op::FMSUBS: w.ln("%s.f64 = ppc_fmadds(%s.f64, %s.f64, -%s.f64);", F(d).c_str(), F(a).c_str(), F(c).c_str(), F(b).c_str()); break;
    case Op::FNMADDS: w.ln("%s.f64 = -ppc_fmadds(%s.f64, %s.f64, %s.f64);", F(d).c_str(), F(a).c_str(), F(c).c_str(), F(b).c_str()); break;
    case Op::FNMSUBS: w.ln("%s.f64 = -ppc_fmadds(%s.f64, %s.f64, -%s.f64);", F(d).c_str(), F(a).c_str(), F(c).c_str(), F(b).c_str()); break;
    case Op::FSEL: w.ln("%s.f64 = ppc_fsel(%s.f64, %s.f64, %s.f64);", F(d).c_str(), F(a).c_str(), F(b).c_str(), F(c).c_str()); break;
    case Op::FMR: w.ln("%s.u64 = %s.u64;", F(d).c_str(), F(b).c_str()); break;
    case Op::FNEG: w.ln("%s.u64 = %s.u64 ^ 0x8000000000000000ull;", F(d).c_str(), F(b).c_str()); break;
    case Op::FABS: w.ln("%s.u64 = %s.u64 & 0x7FFFFFFFFFFFFFFFull;", F(d).c_str(), F(b).c_str()); break;
    case Op::FNABS: w.ln("%s.u64 = %s.u64 | 0x8000000000000000ull;", F(d).c_str(), F(b).c_str()); break;
    case Op::FRSP: w.ln("%s.f64 = ppc_f32(%s.f64);", F(d).c_str(), F(b).c_str()); break;
    case Op::FCTIW: w.ln("%s.u64 = ppc_fctiw(%s.f64, ctx.fpscr.value & 3);", F(d).c_str(), F(b).c_str()); break;
    case Op::FCTIWZ: w.ln("%s.u64 = ppc_fctiw(%s.f64, 1);", F(d).c_str(), F(b).c_str()); break;
    case Op::FCTID: w.ln("%s.u64 = ppc_fctid(%s.f64, ctx.fpscr.value & 3);", F(d).c_str(), F(b).c_str()); break;
    case Op::FCTIDZ: w.ln("%s.u64 = ppc_fctid(%s.f64, 1);", F(d).c_str(), F(b).c_str()); break;
    case Op::FCFID: w.ln("%s.f64 = double(%s.s64);", F(d).c_str(), F(b).c_str()); break;
    case Op::FCMPU: case Op::FCMPO:
        w.ln("%s.compareF(%s.f64, %s.f64);", CR((in.raw >> 23) & 7).c_str(), F(a).c_str(), F(b).c_str());
        return Flow::Next;
    case Op::MFFS: w.ln("%s.u64 = uint64_t(ctx.fpscr.value);", F(d).c_str()); break;
    case Op::MTFSF:
    {
        uint32_t flm = (in.raw >> 17) & 0xFF, mask = 0;
        for (unsigned i = 0; i < 8; i++)
            if (flm & (0x80u >> i)) mask |= 0xFu << (28 - 4 * i);
        w.ln("ppc_set_fpscr(ctx, (ctx.fpscr.value & ~%s) | (%s.u32 & %s));", hex32(mask).c_str(), F(b).c_str(), hex32(mask).c_str());
        break;
    }
    case Op::MTFSFI:
    {
        unsigned bf = (in.raw >> 23) & 7, u = (in.raw >> 12) & 15;
        w.ln("ppc_set_fpscr(ctx, (ctx.fpscr.value & ~%s) | %s);", hex32(0xFu << (28 - 4 * bf)).c_str(), hex32(u << (28 - 4 * bf)).c_str());
        break;
    }
    case Op::MTFSB0: w.ln("ppc_set_fpscr(ctx, ctx.fpscr.value & ~%s);", hex32(0x80000000u >> d).c_str()); break;
    case Op::MTFSB1: w.ln("ppc_set_fpscr(ctx, ctx.fpscr.value | %s);", hex32(0x80000000u >> d).c_str()); break;
    case Op::MCRFS:
    {
        unsigned bf = (in.raw >> 23) & 7, bfa = (in.raw >> 18) & 7;
        w.ln("%s.unpack((ctx.fpscr.value >> %u) & 0xF);", CR(bf).c_str(), 28 - 4 * bfa);
        return Flow::Next;
    }
    case Op::STFIWX: w.ln("PPC_STORE_U32(%s, %s.u32);", ea_x(a, b).c_str(), F(d).c_str()); return Flow::Next;

    // ---------------------------------------------------------------- vector memory
    case Op::LVX: case Op::LVXL: w.ln("%s = ppc_lvx(base, %s);", V(d).c_str(), ea_x(a, b).c_str()); return Flow::Next;
    case Op::STVX: case Op::STVXL: w.ln("ppc_stvx(base, %s, %s);", ea_x(a, b).c_str(), V(d).c_str()); return Flow::Next;
    case Op::LVLX: case Op::LVLXL: w.ln("%s = ppc_lvlx(base, %s);", V(d).c_str(), ea_x(a, b).c_str()); return Flow::Next;
    case Op::LVRX: case Op::LVRXL: w.ln("%s = ppc_lvrx(base, %s);", V(d).c_str(), ea_x(a, b).c_str()); return Flow::Next;
    case Op::STVLX: case Op::STVLXL: w.ln("ppc_stvlx(base, %s, %s);", ea_x(a, b).c_str(), V(d).c_str()); return Flow::Next;
    case Op::STVRX: case Op::STVRXL: w.ln("ppc_stvrx(base, %s, %s);", ea_x(a, b).c_str(), V(d).c_str()); return Flow::Next;
    case Op::LVSL: w.ln("%s = ppc_lvsl(%s);", V(d).c_str(), ea_x(a, b).c_str()); return Flow::Next;
    case Op::LVSR: w.ln("%s = ppc_lvsr(%s);", V(d).c_str(), ea_x(a, b).c_str()); return Flow::Next;
    case Op::LVEBX: w.ln("{ uint32_t ea = %s; %s.u8[PPC_VB(ea & 15)] = PPC_LOAD_U8(ea); }", ea_x(a, b).c_str(), V(d).c_str()); return Flow::Next;
    case Op::LVEHX: w.ln("{ uint32_t ea = %s & ~1u; %s.u16[PPC_VH((ea & 15) >> 1)] = PPC_LOAD_U16(ea); }", ea_x(a, b).c_str(), V(d).c_str()); return Flow::Next;
    case Op::LVEWX: w.ln("{ uint32_t ea = %s & ~3u; %s.u32[PPC_VW((ea & 15) >> 2)] = PPC_LOAD_U32(ea); }", ea_x(a, b).c_str(), V(d).c_str()); return Flow::Next;
    case Op::STVEBX: w.ln("{ uint32_t ea = %s; PPC_STORE_U8(ea, %s.u8[PPC_VB(ea & 15)]); }", ea_x(a, b).c_str(), V(d).c_str()); return Flow::Next;
    case Op::STVEHX: w.ln("{ uint32_t ea = %s & ~1u; PPC_STORE_U16(ea, %s.u16[PPC_VH((ea & 15) >> 1)]); }", ea_x(a, b).c_str(), V(d).c_str()); return Flow::Next;
    case Op::STVEWX: w.ln("{ uint32_t ea = %s & ~3u; PPC_STORE_U32(ea, %s.u32[PPC_VW((ea & 15) >> 2)]); }", ea_x(a, b).c_str(), V(d).c_str()); return Flow::Next;
    case Op::MFVSCR: w.ln("ppc_mfvscr(%s, ctx.vscr);", V(d).c_str()); return Flow::Next;
    case Op::MTVSCR: w.ln("ctx.vscr = %s.u32[PPC_VW(3)] & 0x00010001u;", V(b).c_str()); return Flow::Next;

    default:
    {
        std::string msg = std::string("instruction ") + oi.name;
        return unimpl(msg.c_str());
    }
    }

    // floating point instructions with a record bit copy FPSCR[0:3] to CR1
    if (in.rc)
        w.ln("%s.unpack(ctx.fpscr.value >> 28);", CR(1).c_str());
    return Flow::Next;
}

void emit_function(const FunctionSpec& spec, std::string& out, FunctionStats* stats)
{
    const uint32_t begin = spec.base, end = spec.base + uint32_t(spec.words.size()) * 4;
    std::vector<Insn> insns(spec.words.size());
    std::set<uint32_t> labels;
    for (size_t i = 0; i < spec.words.size(); i++)
    {
        uint32_t addr = begin + uint32_t(i) * 4;
        if (decode(spec.words[i], addr, insns[i]))
        {
            const Insn& in = insns[i];
            if ((in.op == Op::B || in.op == Op::BC) && !in.lk && in.target >= begin && in.target < end)
                labels.insert(in.target);
        }
        auto jt = spec.jump_tables.find(addr);
        if (jt != spec.jump_tables.end())
            for (uint32_t t : jt->second)
                if (t >= begin && t < end)
                    labels.insert(t);
    }
    out += "PPC_FUNC(" + spec.name + ")\n{\n";
    if (spec.poll)
        out += "\tPS3RT_POLL();\n";
    Env env;
    env.fn_begin = begin;
    env.fn_end = end;
    env.func_name = spec.func_name;
    env.poll = spec.poll;
    bool open_end = true;
    auto is_data = [&](uint32_t a) {
        for (auto& r : spec.data)
            if (a >= r.first && a < r.second)
                return true;
        return false;
    };
    for (size_t i = 0; i < spec.words.size(); i++)
    {
        uint32_t addr = begin + uint32_t(i) * 4;
        if (is_data(addr))
        {
            if (spec.comments)
            {
                char t[64];
                std::snprintf(t, sizeof t, "\t// %08X: .long 0x%08X (jump table data)\n", addr, spec.words[i]);
                out += t;
            }
            open_end = false; // the instruction in front of a table never falls into it
            continue;
        }
        if (labels.count(addr))
        {
            char l[40];
            std::snprintf(l, sizeof l, "loc_%X:;\n", addr);
            out += l;
        }
        std::string body;
        Flow f;
        if (!insns[i].valid())
        {
            char t[96];
            std::snprintf(t, sizeof t, "\tps3rt_unimplemented(ctx, 0x%X, \"illegal instruction word 0x%08X\");\n", addr, spec.words[i]);
            body = t;
            f = Flow::Unimpl;
            if (stats)
                stats->unimplemented_what["<illegal word>"]++;
        }
        else
        {
            auto jt = spec.jump_tables.find(addr);
            env.jump_targets = jt == spec.jump_tables.end() ? nullptr : &jt->second;
            f = emit(insns[i], env, body);
            if (stats)
            {
                if (f == Flow::Unimpl)
                {
                    stats->unimplemented_what[insns[i].i().name]++;
                    size_t p = body.find("ps3rt_unimplemented(");
                    stats->notes.push_back(body.substr(p, body.find('\n', p) - p));
                }
                if (insns[i].op == Op::BCCTR && !insns[i].lk && env.jump_targets)
                    stats->jump_tables_used++;
                else if (insns[i].op == Op::BCCTR && !insns[i].lk && (insns[i].d & 16))
                    stats->indirect_unresolved++;
            }
        }
        if (!spec.comments)
        {
            // drop the comment line the emitter writes first
            size_t nl = body.find('\n');
            if (nl != std::string::npos)
                body.erase(0, nl + 1);
        }
        out += body;
        if (stats)
        {
            stats->insns++;
            stats->unimplemented += f == Flow::Unimpl;
        }
        open_end = f == Flow::Next;
    }
    if (open_end)
    {
        if (!spec.fallthrough.empty())
            out += "\t" + spec.fallthrough + "(ctx, base);\n";
        else
        {
            char t[96];
            std::snprintf(t, sizeof t, "\tps3rt_unimplemented(ctx, 0x%X, \"execution ran off the end of the function\");\n", end);
            out += t;
        }
    }
    out += "}\n";
}
} // namespace ppu
