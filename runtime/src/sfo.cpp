#include "ps3rt/sfo.hpp"

#include <algorithm>
#include <cstring>

namespace ps3rt {

namespace {
u32 le32(const u8* p) { return u32(p[0]) | (u32(p[1]) << 8) | (u32(p[2]) << 16) | (u32(p[3]) << 24); }
u16 le16(const u8* p) { return static_cast<u16>(p[0] | (p[1] << 8)); }
void put32(std::vector<u8>& v, u32 x) {
  for (int i = 0; i < 4; ++i) v.push_back(static_cast<u8>(x >> (8 * i)));
}
void put16(std::vector<u8>& v, u16 x) {
  v.push_back(static_cast<u8>(x));
  v.push_back(static_cast<u8>(x >> 8));
}
}  // namespace

bool Sfo::parse(const std::vector<u8>& d) {
  entries_.clear();
  if (d.size() < 20 || d[0] != 0 || d[1] != 'P' || d[2] != 'S' || d[3] != 'F') return false;
  const u32 key_off = le32(&d[8]), data_off = le32(&d[12]), count = le32(&d[16]);
  if (20ull + 16ull * count > d.size() || key_off > d.size() || data_off > d.size()) return false;
  for (u32 i = 0; i < count; ++i) {
    const u8* e = &d[20 + 16 * i];
    const u16 koff = le16(e), fmt = le16(e + 2);
    const u32 len = le32(e + 4), maxlen = le32(e + 8), doff = le32(e + 12);
    if (static_cast<u64>(key_off) + koff >= d.size() || static_cast<u64>(data_off) + doff + len > d.size()) return false;
    std::string key(reinterpret_cast<const char*>(&d[key_off + koff]));
    Entry en;
    const u8* data = &d[data_off + doff];
    if (fmt == 0x0404) {
      en.is_string = false;
      en.num = len >= 4 ? le32(data) : 0;
    } else {
      en.is_string = true;
      en.str.assign(reinterpret_cast<const char*>(data), len);
      const size_t z = en.str.find('\0');
      if (z != std::string::npos) en.str.resize(z);
      en.max_len = maxlen;
    }
    entries_[key] = en;
  }
  return true;
}

std::vector<u8> Sfo::serialize() const {
  // keys are sorted (std::map order), as in files the console writes
  std::vector<u8> keys, data;
  std::vector<std::vector<u8>> idx;
  for (auto& kv : entries_) {
    std::vector<u8> e;
    put16(e, static_cast<u16>(keys.size()));
    const Entry& en = kv.second;
    u32 len, maxlen;
    std::vector<u8> bytes;
    if (en.is_string) {
      bytes.assign(en.str.begin(), en.str.end());
      bytes.push_back(0);
      len = static_cast<u32>(bytes.size());
      maxlen = std::max<u32>(en.max_len, len);
      bytes.resize(maxlen, 0);
      put16(e, 0x0204);
    } else {
      put32(bytes, en.num);
      len = maxlen = 4;
      put16(e, 0x0404);
    }
    put32(e, len);
    put32(e, maxlen);
    put32(e, static_cast<u32>(data.size()));
    data.insert(data.end(), bytes.begin(), bytes.end());
    keys.insert(keys.end(), kv.first.begin(), kv.first.end());
    keys.push_back(0);
    idx.push_back(e);
  }
  while (keys.size() % 4) keys.push_back(0);
  std::vector<u8> out = {0, 'P', 'S', 'F', 1, 1, 0, 0};
  const u32 key_off = 20 + 16 * static_cast<u32>(entries_.size());
  put32(out, key_off);
  put32(out, key_off + static_cast<u32>(keys.size()));
  put32(out, static_cast<u32>(entries_.size()));
  for (auto& e : idx) out.insert(out.end(), e.begin(), e.end());
  out.insert(out.end(), keys.begin(), keys.end());
  out.insert(out.end(), data.begin(), data.end());
  return out;
}

std::string Sfo::get_string(const std::string& k, const std::string& def) const {
  auto it = entries_.find(k);
  if (it == entries_.end()) return def;
  return it->second.is_string ? it->second.str : std::to_string(it->second.num);
}
u32 Sfo::get_int(const std::string& k, u32 def) const {
  auto it = entries_.find(k);
  return it == entries_.end() || it->second.is_string ? def : it->second.num;
}
void Sfo::set_string(const std::string& k, const std::string& v, u32 max_len) {
  Entry e;
  e.is_string = true;
  e.str = v;
  e.max_len = max_len;
  entries_[k] = e;
}
void Sfo::set_int(const std::string& k, u32 v) {
  Entry e;
  e.is_string = false;
  e.num = v;
  entries_[k] = e;
}

}  // namespace ps3rt
