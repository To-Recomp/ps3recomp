#include "l10n.hpp"

#include <cstring>
#include <string>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <iconv.h>
#endif

namespace ps3rt {

namespace {

bool is_unicode(u32 c) { return c == L10N_UTF8 || c == L10N_UTF16 || c == L10N_UTF32 || c == L10N_UCS2 || c == L10N_UCS4; }

// Host name / code page of the legacy encodings.
#if defined(_WIN32)
int host_codepage(u32 c) {
  switch (c) {
    case L10N_ISO_8859_1: return 28591;
    case L10N_ISO_8859_2: return 28592;
    case L10N_ISO_8859_3: return 28593;
    case L10N_ISO_8859_4: return 28594;
    case L10N_ISO_8859_5: return 28595;
    case L10N_ISO_8859_6: return 28596;
    case L10N_ISO_8859_7: return 28597;
    case L10N_ISO_8859_8: return 28598;
    case L10N_ISO_8859_9: return 28599;
    case L10N_ISO_8859_11: return 874;
    case L10N_ISO_8859_13: return 28603;
    case L10N_ISO_8859_15: return 28605;
    case L10N_CODEPAGE_437: return 437;
    case L10N_CODEPAGE_850: return 850;
    case L10N_CODEPAGE_863: return 863;
    case L10N_CODEPAGE_866: return 866;
    case L10N_CODEPAGE_932: return 932;
    case L10N_CODEPAGE_936: return 936;
    case L10N_CODEPAGE_949: return 949;
    case L10N_CODEPAGE_950: return 950;
    case L10N_CODEPAGE_1251: return 1251;
    case L10N_CODEPAGE_1252: return 1252;
    case L10N_EUC_CN: return 51936;
    case L10N_EUC_JP: return 20932;
    case L10N_EUC_KR: return 51949;
    case L10N_ISO_2022_JP: return 50220;
    case L10N_GB18030: return 54936;
    case L10N_CODEPAGE_852: return 852;
    case L10N_CODEPAGE_1250: return 1250;
    case L10N_CODEPAGE_737: return 737;
    case L10N_CODEPAGE_1253: return 1253;
    case L10N_CODEPAGE_857: return 857;
    case L10N_CODEPAGE_1254: return 1254;
    case L10N_CODEPAGE_775: return 775;
    case L10N_CODEPAGE_1257: return 1257;
    case L10N_CODEPAGE_855: return 855;
    case L10N_CODEPAGE_858: return 858;
    case L10N_CODEPAGE_860: return 860;
    case L10N_CODEPAGE_861: return 861;
    case L10N_CODEPAGE_865: return 865;
    case L10N_CODEPAGE_869: return 869;
    default: return 0;
  }
}
// Decodes one character starting at p. Returns bytes used, 0 when illegal.
size_t host_decode(u32 code, const u8* p, size_t n, u32* cp) {
  const int page = host_codepage(code);
  if (!page) return 0;
  for (size_t len = 1; len <= std::min<size_t>(n, 4); ++len) {
    wchar_t w[4];
    const int r = MultiByteToWideChar(page, MB_ERR_INVALID_CHARS, reinterpret_cast<const char*>(p), static_cast<int>(len), w, 4);
    if (r >= 1) {
      if (r == 2 && w[0] >= 0xD800 && w[0] < 0xDC00) *cp = 0x10000 + ((w[0] - 0xD800) << 10) + (w[1] - 0xDC00);
      else *cp = w[0];
      return len;
    }
  }
  return 0;
}
size_t host_encode(u32 code, u32 cp, u8* out) {
  const int page = host_codepage(code);
  if (!page) return 0;
  wchar_t w[2];
  int wn = 1;
  if (cp >= 0x10000) {
    w[0] = static_cast<wchar_t>(0xD800 + ((cp - 0x10000) >> 10));
    w[1] = static_cast<wchar_t>(0xDC00 + ((cp - 0x10000) & 0x3FF));
    wn = 2;
  } else {
    w[0] = static_cast<wchar_t>(cp);
  }
  BOOL used = FALSE;
  const int r = WideCharToMultiByte(page, 0, w, wn, reinterpret_cast<char*>(out), 8, nullptr, (page == 65001 || page >= 50000) ? nullptr : &used);
  return (r > 0 && !used) ? static_cast<size_t>(r) : 0;
}
#else
const char* host_name(u32 c) {
  static const char* const iso[] = {"ISO-8859-1", "ISO-8859-2", "ISO-8859-3", "ISO-8859-4", "ISO-8859-5", "ISO-8859-6", "ISO-8859-7",
                                    "ISO-8859-8", "ISO-8859-9", "ISO-8859-10", "ISO-8859-11", "ISO-8859-13", "ISO-8859-14",
                                    "ISO-8859-15", "ISO-8859-16"};
  if (c >= L10N_ISO_8859_1 && c <= L10N_ISO_8859_16) return iso[c - L10N_ISO_8859_1];
  switch (c) {
    case L10N_CODEPAGE_437: return "CP437";
    case L10N_CODEPAGE_850: return "CP850";
    case L10N_CODEPAGE_863: return "CP863";
    case L10N_CODEPAGE_866: return "CP866";
    case L10N_CODEPAGE_932: return "CP932";
    case L10N_CODEPAGE_936: return "CP936";
    case L10N_CODEPAGE_949: return "CP949";
    case L10N_CODEPAGE_950: return "CP950";
    case L10N_CODEPAGE_1251: return "CP1251";
    case L10N_CODEPAGE_1252: return "CP1252";
    case L10N_EUC_CN: return "EUC-CN";
    case L10N_EUC_JP: return "EUC-JP";
    case L10N_EUC_KR: return "EUC-KR";
    case L10N_ISO_2022_JP: return "ISO-2022-JP";
    case L10N_HZ: return "HZ";
    case L10N_GB18030: return "GB18030";
    case L10N_CODEPAGE_852: return "CP852";
    case L10N_CODEPAGE_1250: return "CP1250";
    case L10N_CODEPAGE_737: return "CP737";
    case L10N_CODEPAGE_1253: return "CP1253";
    case L10N_CODEPAGE_857: return "CP857";
    case L10N_CODEPAGE_1254: return "CP1254";
    case L10N_CODEPAGE_775: return "CP775";
    case L10N_CODEPAGE_1257: return "CP1257";
    case L10N_CODEPAGE_855: return "CP855";
    case L10N_CODEPAGE_858: return "CP858";
    case L10N_CODEPAGE_860: return "CP860";
    case L10N_CODEPAGE_861: return "CP861";
    case L10N_CODEPAGE_865: return "CP865";
    case L10N_CODEPAGE_869: return "CP869";
    default: return nullptr;
  }
}
size_t host_decode(u32 code, const u8* p, size_t n, u32* cp) {
  const char* name = host_name(code);
  if (!name) return 0;
  iconv_t cd = iconv_open("UCS-4LE", name);
  if (cd == reinterpret_cast<iconv_t>(-1)) return 0;
  size_t used = 0;
  for (size_t len = 1; len <= std::min<size_t>(n, 4) && !used; ++len) {
    char in[4];
    std::memcpy(in, p, len);
    char* ip = in;
    size_t il = len;
    u32 out = 0;
    char* op = reinterpret_cast<char*>(&out);
    size_t ol = 4;
    iconv(cd, nullptr, nullptr, nullptr, nullptr);
    if (iconv(cd, &ip, &il, &op, &ol) != static_cast<size_t>(-1) && ol == 0 && il == 0) {
      *cp = out;
      used = len;
    }
  }
  iconv_close(cd);
  return used;
}
size_t host_encode(u32 code, u32 cp, u8* out) {
  const char* name = host_name(code);
  if (!name) return 0;
  iconv_t cd = iconv_open(name, "UCS-4LE");
  if (cd == reinterpret_cast<iconv_t>(-1)) return 0;
  u32 in = cp;
  char* ip = reinterpret_cast<char*>(&in);
  size_t il = 4;
  char buf[8];
  char* op = buf;
  size_t ol = sizeof buf;
  size_t r = iconv(cd, &ip, &il, &op, &ol);
  if (r != static_cast<size_t>(-1)) r = iconv(cd, nullptr, nullptr, &op, &ol);  // flush shift state
  iconv_close(cd);
  if (r == static_cast<size_t>(-1) || il != 0) return 0;
  const size_t n = sizeof buf - ol;
  std::memcpy(out, buf, n);
  return n;
}
#endif

u32 rd(const u8* p, int n, bool be) {
  u32 v = 0;
  for (int i = 0; i < n; ++i) v |= static_cast<u32>(p[be ? n - 1 - i : i]) << (8 * i);
  return v;
}
void wr(u8* p, u32 v, int n, bool be) {
  for (int i = 0; i < n; ++i) p[be ? n - 1 - i : i] = static_cast<u8>(v >> (8 * i));
}

// One character from src; returns bytes used, 0 on illegal/incomplete input.
size_t decode_one(u32 code, const u8* p, size_t n, u32* cp) {
  if (n == 0) return 0;
  switch (code) {
    case L10N_UTF8: {
      const u8 c = p[0];
      if (c < 0x80) { *cp = c; return 1; }
      int len = c >= 0xF0 && c < 0xF8 ? 4 : c >= 0xE0 ? 3 : c >= 0xC2 ? 2 : 0;
      if (c >= 0xF8) len = 0;
      if (!len || n < static_cast<size_t>(len)) return 0;
      u32 v = c & (0xFF >> (len + 1));
      for (int i = 1; i < len; ++i) {
        if ((p[i] & 0xC0) != 0x80) return 0;
        v = (v << 6) | (p[i] & 0x3F);
      }
      if ((len == 3 && v < 0x800) || (len == 4 && (v < 0x10000 || v > 0x10FFFF)) || (v >= 0xD800 && v < 0xE000)) return 0;
      *cp = v;
      return static_cast<size_t>(len);
    }
    case L10N_UTF16: case L10N_UCS2: {  // big endian
      if (n < 2) return 0;
      const u32 u = rd(p, 2, true);
      if (code == L10N_UTF16 && u >= 0xD800 && u < 0xDC00) {
        if (n < 4) return 0;
        const u32 lo = rd(p + 2, 2, true);
        if (lo < 0xDC00 || lo >= 0xE000) return 0;
        *cp = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
        return 4;
      }
      if (u >= 0xD800 && u < 0xE000) return 0;
      *cp = u;
      return 2;
    }
    case L10N_UTF32: case L10N_UCS4:
      if (n < 4) return 0;
      *cp = rd(p, 4, true);
      return *cp > 0x10FFFF ? 0 : 4;
    case L10N_ISO_8859_1:
      *cp = p[0];
      return 1;
    default:
      if (code < L10N_CODE_COUNT && p[0] < 0x80 && code != L10N_ISO_2022_JP && code != L10N_HZ) {
        *cp = p[0];  // every supported legacy set is ASCII compatible below 0x80
        return 1;
      }
      return host_decode(code, p, n, cp);
  }
}

// Encodes cp; returns bytes written to out (capacity 8), 0 when not representable.
size_t encode_one(u32 code, u32 cp, u8* out) {
  switch (code) {
    case L10N_UTF8:
      if (cp < 0x80) { out[0] = static_cast<u8>(cp); return 1; }
      if (cp < 0x800) { out[0] = static_cast<u8>(0xC0 | (cp >> 6)); out[1] = static_cast<u8>(0x80 | (cp & 0x3F)); return 2; }
      if (cp < 0x10000) {
        out[0] = static_cast<u8>(0xE0 | (cp >> 12)); out[1] = static_cast<u8>(0x80 | ((cp >> 6) & 0x3F)); out[2] = static_cast<u8>(0x80 | (cp & 0x3F));
        return 3;
      }
      out[0] = static_cast<u8>(0xF0 | (cp >> 18)); out[1] = static_cast<u8>(0x80 | ((cp >> 12) & 0x3F));
      out[2] = static_cast<u8>(0x80 | ((cp >> 6) & 0x3F)); out[3] = static_cast<u8>(0x80 | (cp & 0x3F));
      return 4;
    case L10N_UTF16:
      if (cp >= 0x10000) {
        wr(out, 0xD800 + ((cp - 0x10000) >> 10), 2, true);
        wr(out + 2, 0xDC00 + ((cp - 0x10000) & 0x3FF), 2, true);
        return 4;
      }
      wr(out, cp, 2, true);
      return 2;
    case L10N_UCS2:
      if (cp >= 0x10000) return 0;
      wr(out, cp, 2, true);
      return 2;
    case L10N_UTF32: case L10N_UCS4:
      wr(out, cp, 4, true);
      return 4;
    case L10N_ISO_8859_1:
      if (cp > 0xFF) return 0;
      out[0] = static_cast<u8>(cp);
      return 1;
    default:
      if (cp < 0x80 && code != L10N_ISO_2022_JP && code != L10N_HZ) { out[0] = static_cast<u8>(cp); return 1; }
      return host_encode(code, cp, out);
  }
}

}  // namespace

L10nResult l10n_convert(u32 src_code, u32 dst_code, const u8* src, size_t src_len, size_t* src_used, u8* dst, size_t dst_len,
                        size_t* dst_used) {
  *src_used = 0;
  *dst_used = 0;
  if (src_code >= L10N_CODE_COUNT || dst_code >= L10N_CODE_COUNT) return L10N_CONVERTER_UNKNOWN;
  (void)is_unicode;
  while (*src_used < src_len) {
    u32 cp = 0;
    const size_t used = decode_one(src_code, src + *src_used, src_len - *src_used, &cp);
    if (!used) return L10N_SRC_ILLEGAL;
    u8 tmp[8];
    const size_t n = encode_one(dst_code, cp, tmp);
    if (!n) return L10N_SRC_ILLEGAL;
    if (*dst_used + n > dst_len) return L10N_DST_EXHAUSTED;
    std::memcpy(dst + *dst_used, tmp, n);
    *dst_used += n;
    *src_used += used;
  }
  return L10N_OK;
}

}  // namespace ps3rt
