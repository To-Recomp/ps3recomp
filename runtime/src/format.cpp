// printf formatting of guest format strings with PS3 type sizes.
#include <cstdio>
#include <cstring>

#include "libs.hpp"

namespace ps3rt {

namespace {

template <class Next>
std::string format_impl(Memory& mem, const std::string& fmt, Next&& next) {
  std::string out;
  for (size_t i = 0; i < fmt.size(); ++i) {
    if (fmt[i] != '%') {
      out.push_back(fmt[i]);
      continue;
    }
    ++i;
    if (i >= fmt.size()) {
      out.push_back('%');
      break;
    }
    if (fmt[i] == '%') {
      out.push_back('%');
      continue;
    }
    std::string flags;
    while (i < fmt.size() && std::strchr("-+ #0", fmt[i])) flags.push_back(fmt[i++]);
    std::string width;
    if (i < fmt.size() && fmt[i] == '*') {
      const s32 w = static_cast<s32>(next());
      if (w < 0) {
        flags.push_back('-');
        width = std::to_string(-static_cast<s64>(w));
      } else {
        width = std::to_string(w);
      }
      ++i;
    } else {
      while (i < fmt.size() && fmt[i] >= '0' && fmt[i] <= '9') width.push_back(fmt[i++]);
    }
    std::string prec;
    bool has_prec = false;
    if (i < fmt.size() && fmt[i] == '.') {
      has_prec = true;
      ++i;
      if (i < fmt.size() && fmt[i] == '*') {
        const s32 p = static_cast<s32>(next());
        if (p >= 0) prec = std::to_string(p);
        else has_prec = false;
        ++i;
      } else {
        while (i < fmt.size() && fmt[i] >= '0' && fmt[i] <= '9') prec.push_back(fmt[i++]);
        if (prec.empty()) prec = "0";
      }
    }
    // length: hh h l ll z t j L q
    int len = 0;  // 0 int, -1 short, -2 char, 1 long (32 bit here), 2 long long
    while (i < fmt.size() && std::strchr("hlztjLq", fmt[i])) {
      switch (fmt[i]) {
        case 'h': len = len == -1 ? -2 : -1; break;
        case 'l': len = len == 1 ? 2 : 1; break;
        case 'j': case 'q': len = 2; break;
        case 'z': case 't': len = 1; break;
        default: break;  // L: long double is a double on the PPU
      }
      ++i;
    }
    if (i >= fmt.size()) break;
    const char conv = fmt[i];
    std::string spec = "%" + flags + width + (has_prec ? "." + prec : std::string());
    char buf[512];
    switch (conv) {
      case 'd': case 'i': {
        u64 v = next();
        s64 sv = len == 2 ? static_cast<s64>(v) : len == 1 ? static_cast<s32>(v) : len == -1 ? static_cast<s16>(v) : len == -2 ? static_cast<s8>(v) : static_cast<s32>(v);
        const int n = std::snprintf(buf, sizeof buf, (spec + "lld").c_str(), static_cast<long long>(sv));
        if (n >= static_cast<int>(sizeof buf)) { std::string big(n + 1, '\0'); std::snprintf(&big[0], big.size(), (spec + "lld").c_str(), static_cast<long long>(sv)); out += big.c_str(); }
        else out += buf;
        break;
      }
      case 'u': case 'o': case 'x': case 'X': {
        u64 v = next();
        u64 uv = len == 2 ? v : len == 1 ? static_cast<u32>(v) : len == -1 ? static_cast<u16>(v) : len == -2 ? static_cast<u8>(v) : static_cast<u32>(v);
        const std::string sp = spec + "ll" + conv;
        const int n = std::snprintf(buf, sizeof buf, sp.c_str(), static_cast<unsigned long long>(uv));
        if (n >= static_cast<int>(sizeof buf)) { std::string big(n + 1, '\0'); std::snprintf(&big[0], big.size(), sp.c_str(), static_cast<unsigned long long>(uv)); out += big.c_str(); }
        else out += buf;
        break;
      }
      case 'c': {
        const int c = static_cast<int>(next() & 0xFF);
        std::snprintf(buf, sizeof buf, (spec + "c").c_str(), c);
        out += buf;
        break;
      }
      case 's': {
        const ea_t p = static_cast<ea_t>(next());
        std::string s;
        if (!p) s = "(null)";
        else s = mem.read_cstr(p, has_prec ? static_cast<size_t>(std::atoi(prec.c_str())) : 0x10000);
        // snprintf pads with the width; handle it ourselves to cope with long strings
        const size_t w = width.empty() ? 0 : static_cast<size_t>(std::atoi(width.c_str()));
        if (has_prec && s.size() > static_cast<size_t>(std::atoi(prec.c_str()))) s.resize(static_cast<size_t>(std::atoi(prec.c_str())));
        if (s.size() < w) {
          if (flags.find('-') != std::string::npos) s.append(w - s.size(), ' ');
          else s.insert(0, w - s.size(), ' ');
        }
        out += s;
        break;
      }
      case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A': {
        const u64 bits = next();
        double d;
        std::memcpy(&d, &bits, 8);
        const std::string sp = spec + conv;
        const int n = std::snprintf(buf, sizeof buf, sp.c_str(), d);
        if (n >= static_cast<int>(sizeof buf)) { std::string big(n + 1, '\0'); std::snprintf(&big[0], big.size(), sp.c_str(), d); out += big.c_str(); }
        else out += buf;
        break;
      }
      case 'p': {
        const u32 v = static_cast<u32>(next());
        std::snprintf(buf, sizeof buf, "0x%x", v);
        out += buf;
        break;
      }
      case 'n': {
        const ea_t p = static_cast<ea_t>(next());
        if (p) mem.w32(p, static_cast<u32>(out.size()));
        break;
      }
      default:  // unknown conversion: emitted literally like most libcs
        out += '%';
        out += conv;
        break;
    }
  }
  return out;
}

}  // namespace

std::string guest_format_regs(Args& a, const std::string& fmt, int first_slot) {
  int slot = first_slot;
  auto next = [&]() -> u64 {
    const int n = slot++;
    if (n < 8) return a.ctx.r[3 + n].u64;
    return a.mem.r64(static_cast<ea_t>(a.ctx.r[1].u32 + 0x30 + 8 * n));
  };
  return format_impl(a.mem, fmt, next);
}

std::string guest_format_valist(Memory& mem, const std::string& fmt, ea_t va) {
  ea_t cur = va;
  auto next = [&]() -> u64 {
    const u64 v = mem.r64(cur);
    cur += 8;
    return v;
  };
  return format_impl(mem, fmt, next);
}

}  // namespace ps3rt
