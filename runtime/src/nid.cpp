#include "ps3rt/nid.hpp"

#include <cstring>
#include <string>

namespace ps3rt {

namespace {
inline u32 rol(u32 v, int n) { return (v << n) | (v >> (32 - n)); }
constexpr u8 kNidSuffix[16] = {0x67, 0x59, 0x65, 0x99, 0x04, 0x25, 0x04, 0x90, 0x56, 0x64, 0x27, 0x49, 0x94, 0x89, 0x74, 0x1A};
}  // namespace

std::array<u8, 20> sha1(const void* data, std::size_t size) {
  u32 h[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
  std::string msg(static_cast<const char*>(data), size);
  msg.push_back(static_cast<char>(0x80));
  while (msg.size() % 64 != 56) msg.push_back(0);
  const u64 bits = static_cast<u64>(size) * 8;
  for (int i = 7; i >= 0; --i) msg.push_back(static_cast<char>(bits >> (i * 8)));
  for (std::size_t off = 0; off < msg.size(); off += 64) {
    u32 w[80];
    for (int i = 0; i < 16; ++i) {
      const u8* p = reinterpret_cast<const u8*>(msg.data()) + off + i * 4;
      w[i] = (u32(p[0]) << 24) | (u32(p[1]) << 16) | (u32(p[2]) << 8) | u32(p[3]);
    }
    for (int i = 16; i < 80; ++i) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    u32 a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; ++i) {
      u32 f, k;
      if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999u; }
      else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1u; }
      else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCu; }
      else { f = b ^ c ^ d; k = 0xCA62C1D6u; }
      const u32 t = rol(a, 5) + f + e + k + w[i];
      e = d; d = c; c = rol(b, 30); b = a; a = t;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
  }
  std::array<u8, 20> out{};
  for (int i = 0; i < 5; ++i)
    for (int j = 0; j < 4; ++j) out[i * 4 + j] = static_cast<u8>(h[i] >> (24 - 8 * j));
  return out;
}

u32 nid_of(std::string_view name) {
  std::string buf(name);
  buf.append(reinterpret_cast<const char*>(kNidSuffix), sizeof kNidSuffix);
  const auto d = sha1(buf.data(), buf.size());
  // The first four digest bytes are read little endian (sys_initialize_tls -> digest a2804674 -> NID 0x744680a2).
  return u32(d[0]) | (u32(d[1]) << 8) | (u32(d[2]) << 16) | (u32(d[3]) << 24);
}

}  // namespace ps3rt
