// printf formatting of guest format strings (PS3 type sizes, parameter slot access) and cellL10n conversions. Expected strings are
// computed by hand from the C standard / the encodings' definitions.
#include <cstring>

#include "fixture.hpp"
#include "l10n.hpp"
#include "libs.hpp"

using namespace ps3rt;

static u64 dbl(double d) {
  u64 v;
  std::memcpy(&v, &d, 8);
  return v;
}

int main() {
  TestRuntime t("format");
  Memory& m = t.mem();
  auto x = t.make_ctx();
  PPCContext& c = *x.c;
  Args a{c, m};

  // slots after the format: r4.. (first_slot = 1, r3 holds the format pointer)
  {
    c.r[4].u64 = static_cast<u64>(static_cast<s64>(-42));
    c.r[5].u64 = t.str("abc");
    c.r[6].u64 = dbl(3.14159);
    c.r[7].u64 = 0xBEEF;
    c.r[8].u64 = 'Z';
    CHECK(guest_format_regs(a, "%d|%s|%.2f|%x|%c|%%", 1) == "-42|abc|3.14|beef|Z|%");
  }
  // flags, width, precision, `*`
  {
    c.r[4].u64 = 7;
    c.r[5].u64 = static_cast<u64>(static_cast<s64>(-7));
    c.r[6].u64 = 255;
    c.r[7].u64 = 5;   // * width
    c.r[8].u64 = 42;
    CHECK(guest_format_regs(a, "%05d|%-4d|%#x|%*d", 1) == "00007|-7  |0xff|   42");
  }
  // PS3 type sizes: long and size_t are 32 bit (a value with garbage in the upper register half is truncated), long long is 64 bit
  {
    c.r[4].u64 = 0xFFFFFFFF00000005ull;
    c.r[5].u64 = 0x1122334455667788ull;
    c.r[6].u64 = 0xAAAAAAAA00000100ull;
    CHECK(guest_format_regs(a, "%ld|%llx|%zu", 1) == "5|1122334455667788|256");
    c.r[4].u64 = 0xFFFFFFFFull;  // -1 as a 32 bit value
    c.r[5].u64 = 0xFFFFFFFFull;
    CHECK(guest_format_regs(a, "%d|%u", 1) == "-1|4294967295");
    c.r[4].u64 = 0x12345;
    c.r[5].u64 = 0x1FF45;
    CHECK(guest_format_regs(a, "%hd|%hhd", 1) == "9029|69");  // (s16)0x2345 = 9029, (s8)0x45 = 69
  }
  // strings: null pointer, precision, width, left justification
  {
    c.r[4].u64 = 0;
    c.r[5].u64 = t.str("abcdef");
    c.r[6].u64 = t.str("hi");
    CHECK(guest_format_regs(a, "[%s][%.3s][%5s]", 1) == "[(null)][abc][   hi]");
    c.r[4].u64 = t.str("hi");
    CHECK(guest_format_regs(a, "[%-5s]", 1) == "[hi   ]");
  }
  // floating point: g/e/f
  {
    c.r[4].u64 = dbl(1.5e10);
    c.r[5].u64 = dbl(0.000123);
    c.r[6].u64 = dbl(-2.0);
    CHECK(guest_format_regs(a, "%g|%e|%.1f", 1) == "1.5e+10|1.230000e-04|-2.0");
  }
  // arguments beyond r10 come from the parameter save area: slot n at 0x30(r1) + 8n
  {
    const ea_t sp = t.alloc(0x100);
    c.r[1].u64 = sp;
    for (int i = 0; i < 8; ++i) c.r[3 + i].u64 = 100 + i;  // slots 0..7
    m.w64(sp + 0x30 + 8 * 8, 108);                         // slot 8
    m.w64(sp + 0x30 + 8 * 9, 109);                         // slot 9
    CHECK(guest_format_regs(a, "%d %d %d %d %d %d %d %d %d", 1) == "101 102 103 104 105 106 107 108 109");
  }
  // va_list: a pointer to consecutive slots
  {
    const ea_t va = t.alloc(32);
    m.w64(va, 12);
    m.w64(va + 8, dbl(0.5));
    m.w64(va + 16, t.str("ok"));
    CHECK(guest_format_valist(m, "%d %.1f %s", va) == "12 0.5 ok");
  }
  // %n stores the count of characters so far
  {
    const ea_t n = t.alloc(4);
    c.r[4].u64 = n;
    CHECK(guest_format_regs(a, "abc%n!", 1) == "abc!");
    CHECK_EQ(m.r32(n), 3u);
  }

  // ---- l10n ----
  {
    // U+3042 (hiragana A): UTF-8 E3 81 82, UTF-16BE 30 42, UTF-32BE 00 00 30 42, Shift-JIS 82 A0, EUC-JP A4 A2
    const u8 utf8[] = {0xE3, 0x81, 0x82, 'a'};
    u8 out[16];
    size_t su, du;
    CHECK(l10n_convert(L10N_UTF8, L10N_UTF16, utf8, 4, &su, out, 16, &du) == L10N_OK);
    CHECK_EQ(su, 4u);
    CHECK_EQ(du, 4u);
    CHECK(out[0] == 0x30 && out[1] == 0x42 && out[2] == 0x00 && out[3] == 0x61);
    CHECK(l10n_convert(L10N_UTF8, L10N_UTF32, utf8, 3, &su, out, 16, &du) == L10N_OK);
    CHECK(du == 4 && out[2] == 0x30 && out[3] == 0x42);
    CHECK(l10n_convert(L10N_UTF8, L10N_CODEPAGE_932, utf8, 3, &su, out, 16, &du) == L10N_OK);
    CHECK(du == 2 && out[0] == 0x82 && out[1] == 0xA0);
    CHECK(l10n_convert(L10N_UTF8, L10N_EUC_JP, utf8, 3, &su, out, 16, &du) == L10N_OK);
    CHECK(du == 2 && out[0] == 0xA4 && out[1] == 0xA2);
    const u8 sjis[] = {0x82, 0xA0, 'b'};
    u8 back[16];
    CHECK(l10n_convert(L10N_CODEPAGE_932, L10N_UTF8, sjis, 3, &su, back, 16, &du) == L10N_OK);
    CHECK(du == 4 && back[0] == 0xE3 && back[1] == 0x81 && back[2] == 0x82 && back[3] == 'b');
    // supplementary plane through UTF-16 surrogates: U+1F600 = D83D DE00
    const u8 emoji[] = {0xF0, 0x9F, 0x98, 0x80};
    CHECK(l10n_convert(L10N_UTF8, L10N_UTF16, emoji, 4, &su, out, 16, &du) == L10N_OK);
    CHECK(du == 4 && out[0] == 0xD8 && out[1] == 0x3D && out[2] == 0xDE && out[3] == 0x00);
    // UCS2 cannot hold it
    CHECK(l10n_convert(L10N_UTF8, L10N_UCS2, emoji, 4, &su, out, 16, &du) == L10N_SRC_ILLEGAL);
    // malformed UTF-8 (overlong C0 80), and a destination that is too small stops before the character that does not fit
    const u8 bad[] = {0xC0, 0x80};
    CHECK(l10n_convert(L10N_UTF8, L10N_UTF16, bad, 2, &su, out, 16, &du) == L10N_SRC_ILLEGAL);
    CHECK(l10n_convert(L10N_UTF8, L10N_UTF16, utf8, 4, &su, out, 3, &du) == L10N_DST_EXHAUSTED);
    CHECK(su == 3 && du == 2);
    CHECK(l10n_convert(100, L10N_UTF8, utf8, 4, &su, out, 16, &du) == L10N_CONVERTER_UNKNOWN);
    // through the guest interface: converter = (src << 16) | dst, lengths are in/out
    const u32 cd = static_cast<u32>(t.hle(x, "l10n_get_converter", L10N_UTF8, L10N_UTF16));
    CHECK_EQ(cd, (L10N_UTF8 << 16) | L10N_UTF16);
    const ea_t src = t.alloc(8), dst = t.alloc(16), sl = t.alloc(4), dl = t.alloc(4);
    m.write(src, utf8, 3);
    m.w32(sl, 3);
    m.w32(dl, 16);
    CHECK_EQ(static_cast<u32>(t.hle(x, "l10n_convert_str", cd, src, sl, dst, dl)), 0u);
    CHECK_EQ(m.r32(sl), 3u);
    CHECK_EQ(m.r32(dl), 2u);
    CHECK_EQ(m.r16(dst), 0x3042);
  }
  return TEST_RESULT();
}
