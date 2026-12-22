// Runner of the differential test (see tools/ppu_difftest.py): executes every case on the generated code and compares the final
// state with the one the reference emulator produced. Included at the end of the generated gen.cpp.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

static constexpr uint32_t kWin = 0x10000, kWinSize = 0x400;

static std::vector<uint8_t> g_dmem(1 << 20);
void ps3rt_call_indirect(PPCContext&, uint8_t*, uint32_t) {}
void ps3rt_syscall(PPCContext&, uint8_t*) { std::abort(); }
void ps3rt_hle(PPCContext&, uint8_t*, uint32_t) { std::abort(); }
void ps3rt_trap(PPCContext&, uint8_t*, uint32_t) {}
[[noreturn]] void ps3rt_unimplemented(PPCContext&, uint32_t a, const char* what) { std::printf("UNIMPLEMENTED 0x%X %s\n", a, what); std::abort(); }
void ps3rt_poll_slow(PPCContext& ctx, uint8_t*) { ctx.poll = 1 << 30; }
void ps3rt_fence() {}
uint64_t ps3rt_timebase() { return 0; }
void ps3rt_register_hle(const char*, uint32_t, PPCFunc*) {}

#pragma pack(push, 1)
struct DtState
{
    uint64_t gpr[32];
    uint64_t fpr[32];
    uint8_t vr[32][16]; // guest byte order
    uint32_t cr, xer;
    uint64_t lr, ctr;
    uint32_t fpscr, vscr;
    uint8_t mem[kWinSize];
};
struct DtCase
{
    uint32_t prog, cmp_gpr_mask, low32_reg, flags; // 1 skip CR0, 2 compare FPRs, 4 compare VRs, 8 NaN-tolerant vectors, 16 FPR low word only, 32 skip CR1, 128 approximate vector floats, 256 ignore VSCR.SAT
    uint32_t fpr_mask, vr_mask, pad;
    DtState init, expect;
};
#pragma pack(pop)

struct DtProg
{
    PPCFunc* fn;
    const char* text;
};
extern const DtProg kProgs[];
extern const size_t kProgCount;

static bool same_double(uint64_t a, uint64_t b)
{
    double x, y;
    std::memcpy(&x, &a, 8);
    std::memcpy(&y, &b, 8);
    return a == b || (x != x && y != y);
}

int main(int argc, char** argv)
{
    if (argc < 2) return 2;
    FILE* f = std::fopen(argv[1], "rb");
    if (!f) return 2;
    char magic[4];
    uint32_t n;
    if (std::fread(magic, 1, 4, f) != 4 || std::memcmp(magic, "PDT2", 4) || std::fread(&n, 4, 1, f) != 1) return 2;
    size_t bad = 0, run = 0;
    DtCase c;
    for (uint32_t i = 0; i < n; i++)
    {
        if (std::fread(&c, sizeof c, 1, f) != 1) return 2;
        std::fill(g_dmem.begin(), g_dmem.end(), 0);
        PPCContext ctx{};
        ctx.poll = 1 << 30;
        ppc_apply_rounding(0);
        for (int r = 0; r < 32; r++) ctx.r[r].u64 = c.init.gpr[r];
        ppc_mtcrf(ctx, 0xFF, c.init.cr);
        ppc_mtxer(ctx, c.init.xer);
        ctx.lr = c.init.lr;
        ctx.ctr.u64 = c.init.ctr;
        if (c.flags & 6)
        {
            for (int r = 0; r < 32; r++) ctx.f[r].u64 = c.init.fpr[r];
            for (int r = 0; r < 32; r++) for (int k = 0; k < 16; k++) ctx.v[r].u8[15 - k] = c.init.vr[r][k];
            ppc_set_fpscr(ctx, c.init.fpscr);
            ctx.vscr = c.init.vscr;
        }
        std::memcpy(&g_dmem[kWin], c.init.mem, kWinSize);
        kProgs[c.prog].fn(ctx, g_dmem.data());
        run++;
        char what[160];
        auto fail = [&](const char* w, uint64_t exp, uint64_t got) {
            std::printf("MISMATCH case %u prog %u %s: expected %016llx got %016llx\n", i, c.prog, w, (unsigned long long)exp, (unsigned long long)got);
            bad++;
        };
        bool ok = true;
        for (int r = 0; r < 32; r++)
        {
            if (!(c.cmp_gpr_mask & (1u << r))) continue;
            uint64_t e = c.expect.gpr[r], g = ctx.r[r].u64;
            if (c.low32_reg == uint32_t(r)) { e &= 0xFFFFFFFFull; g &= 0xFFFFFFFFull; }
            if (e != g) { std::snprintf(what, sizeof what, "r%d", r); fail(what, e, g); ok = false; }
        }
        uint32_t cr = ppc_mfcr(ctx), ecr = c.expect.cr;
        if (c.flags & 1) { cr &= 0x0FFFFFFF; ecr &= 0x0FFFFFFF; }
        if (c.flags & 32) { cr &= 0xF0FFFFFF; ecr &= 0xF0FFFFFF; }
        if (cr != ecr) { fail("cr", ecr, cr); ok = false; }
        if ((ppc_mfxer(ctx) & 0xE000007F) != (c.expect.xer & 0xE000007F)) { fail("xer", c.expect.xer & 0xE000007F, ppc_mfxer(ctx) & 0xE000007F); ok = false; }
        if (ctx.lr != c.expect.lr) { fail("lr", c.expect.lr, ctx.lr); ok = false; }
        if (ctx.ctr.u64 != c.expect.ctr) { fail("ctr", c.expect.ctr, ctx.ctr.u64); ok = false; }
        if (std::memcmp(&g_dmem[kWin], c.expect.mem, kWinSize) != 0)
        {
            for (uint32_t k = 0; k < kWinSize; k++)
                if (g_dmem[kWin + k] != c.expect.mem[k]) { std::snprintf(what, sizeof what, "mem[+0x%x]", k); fail(what, c.expect.mem[k], g_dmem[kWin + k]); ok = false; break; }
        }
        if (c.flags & 2)
            for (int r = 0; r < 32; r++)
                if ((c.fpr_mask & (1u << r)) && !same_double((c.flags & 16) ? (ctx.f[r].u64 & 0xFFFFFFFFull) : ctx.f[r].u64, (c.flags & 16) ? (c.expect.fpr[r] & 0xFFFFFFFFull) : c.expect.fpr[r]))
                { std::snprintf(what, sizeof what, "f%d", r); fail(what, c.expect.fpr[r], ctx.f[r].u64); ok = false; }
        if (c.flags & 2)
        {
            uint32_t fp = ctx.fpscr.value & 3;
            if (fp != (c.expect.fpscr & 3)) { fail("fpscr.rn", c.expect.fpscr & 3, fp); ok = false; }
        }
        if (c.flags & 4)
        {
            for (int r = 0; r < 32; r++)
            {
                if (!(c.vr_mask & (1u << r))) continue;
                uint8_t got[16];
                for (int k = 0; k < 16; k++) got[k] = ctx.v[r].u8[15 - k];
                if (std::memcmp(got, c.expect.vr[r], 16) != 0)
                {
                    bool tol = false;
                    if (c.flags & (8 | 128)) // float compare: NaN equals NaN, optionally within a relative error
                    {
                        tol = true;
                        for (int w = 0; w < 4; w++)
                        {
                            uint32_t a, b;
                            std::memcpy(&a, got + 4 * w, 4); std::memcpy(&b, c.expect.vr[r] + 4 * w, 4);
                            a = PS3RT_BSWAP32(a); b = PS3RT_BSWAP32(b);
                            float x, y; std::memcpy(&x, &a, 4); std::memcpy(&y, &b, 4);
                            bool close = false;
                            if (c.flags & 128)
                            {
                                float m = std::fmax(std::fabs(x), std::fabs(y));
                                close = std::fabs(x - y) <= 2e-5f * m || (std::isinf(x) && x == y);
                            }
                            if (!(a == b || (x != x && y != y) || close)) tol = false;
                        }
                    }
                    if (!tol) { std::snprintf(what, sizeof what, "v%d", r); uint64_t e, g; std::memcpy(&e, c.expect.vr[r], 8); std::memcpy(&g, got, 8); fail(what, PS3RT_BSWAP64(e), PS3RT_BSWAP64(g)); ok = false; }
                }
            }
            if (!(c.flags & 256) && (ctx.vscr & 1) != (c.expect.vscr & 1)) { fail("vscr.sat", c.expect.vscr & 1, ctx.vscr & 1); ok = false; }
        }
        (void)ok;
    }
    std::printf("RESULT cases=%zu mismatches=%zu\n", run, bad);
    return bad ? 1 : 0;
}
