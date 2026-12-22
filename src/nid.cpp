#include "ps3rec/nid.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>

namespace ps3rec
{
namespace
{
struct Sha1
{
    uint32_t h[5] = { 0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u };
    uint8_t buf[64];
    size_t len = 0;
    uint64_t total = 0;

    static uint32_t rol(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }
    void block(const uint8_t* p)
    {
        uint32_t w[80];
        for (int i = 0; i < 16; i++)
            w[i] = uint32_t(p[4 * i]) << 24 | uint32_t(p[4 * i + 1]) << 16 | uint32_t(p[4 * i + 2]) << 8 | p[4 * i + 3];
        for (int i = 16; i < 80; i++)
            w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; i++)
        {
            uint32_t f, k;
            if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999u; }
            else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1u; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCu; }
            else { f = b ^ c ^ d; k = 0xCA62C1D6u; }
            uint32_t t = rol(a, 5) + f + e + k + w[i];
            e = d; d = c; c = rol(b, 30); b = a; a = t;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }
    void update(const uint8_t* p, size_t n)
    {
        total += n;
        while (n)
        {
            size_t take = 64 - len < n ? 64 - len : n;
            std::memcpy(buf + len, p, take);
            len += take; p += take; n -= take;
            if (len == 64) { block(buf); len = 0; }
        }
    }
    void finish(uint8_t out[20])
    {
        uint64_t bits = total * 8;
        uint8_t pad = 0x80;
        update(&pad, 1);
        uint8_t z = 0;
        while (len != 56) update(&z, 1);
        uint8_t l[8];
        for (int i = 0; i < 8; i++) l[i] = uint8_t(bits >> (56 - 8 * i));
        update(l, 8);
        for (int i = 0; i < 5; i++)
            for (int j = 0; j < 4; j++) out[4 * i + j] = uint8_t(h[i] >> (24 - 8 * j));
    }
};
} // namespace

uint32_t nid_of(const std::string& name)
{
    static const uint8_t suffix[16] = { 0x67, 0x59, 0x65, 0x99, 0x04, 0x25, 0x04, 0x90, 0x56, 0x64, 0x27, 0x49, 0x94, 0x89, 0x74, 0x1A };
    Sha1 s;
    s.update(reinterpret_cast<const uint8_t*>(name.data()), name.size());
    s.update(suffix, 16);
    uint8_t d[20];
    s.finish(d);
    return uint32_t(d[0]) | uint32_t(d[1]) << 8 | uint32_t(d[2]) << 16 | uint32_t(d[3]) << 24;
}

void NidDb::add(const std::string& name)
{
    if (!name.empty())
        names_.emplace(nid_of(name), name);
}

bool NidDb::load(const std::string& path)
{
    std::ifstream in(path);
    if (!in)
        return false;
    std::string line;
    while (std::getline(in, line))
    {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
            line.pop_back();
        if (line.empty() || line[0] == '#')
            continue;
        add(line);
    }
    return true;
}

bool NidDb::load_default()
{
    if (const char* dir = std::getenv("PS3REC_CONFIG_DIR"))
        if (load(std::string(dir) + "/nids.txt"))
            return true;
#ifdef PS3REC_CONFIG_DIR
    return load(std::string(PS3REC_CONFIG_DIR) + "/nids.txt");
#else
    return false;
#endif
}

const std::string& NidDb::name(uint32_t nid) const
{
    static const std::string empty;
    auto it = names_.find(nid);
    return it == names_.end() ? empty : it->second;
}
} // namespace ps3rec
