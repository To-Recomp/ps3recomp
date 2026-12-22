// FIFO decoder: hand assembled method streams (big endian words) with jumps, calls, returns, non incrementing writes.
#include <map>
#include <vector>

#include "../runtime/tests/check.hpp"
#include "rsx_fifo.hpp"

using namespace ps3rt;
using namespace ps3rt::rsx;

namespace {

struct Mem : FifoMemory {
  std::map<u32, u32> w;
  bool read32(u32 off, u32& v) override {
    auto it = w.find(off);
    if (it == w.end()) return false;
    v = it->second;
    return true;
  }
  void put(u32 at, std::initializer_list<u32> words) {
    for (u32 x : words) { w[at] = x; at += 4; }
  }
};

struct Rec : FifoSink {
  std::vector<std::pair<u32, u32>> calls;
  std::vector<u32> gets;
  std::vector<u32> bad;
  u32 put_value = 0;
  void method(u32 m, u32 v) override { calls.push_back({m, v}); }
  void advanced(u32 g) override { gets.push_back(g); }
  u32 put() override { return put_value; }
  void invalid(u32 word, u32) override { bad.push_back(word); }
  bool stop_requested() override { return false; }
};

constexpr u32 hdr(u32 count, u32 method) { return (count << 18) | method; }

}  // namespace

int main() {
  // increment: 3 arguments to 0x1d94-ish methods -> 0x0100, 0x0104, 0x0108 (byte offsets)
  {
    Mem m;
    Rec r;
    m.put(0x1000, {hdr(3, 0x0100), 0xAAAA0001, 0xBBBB0002, 0xCCCC0003});
    r.put_value = 0x1010;
    FifoParser p(m, r);
    p.get = 0x1000;
    std::string err;
    CHECK(p.run(err));
    CHECK_EQ(r.calls.size(), 3u);
    CHECK_EQ(r.calls[0].first, 0x0100u); CHECK_EQ(r.calls[0].second, 0xAAAA0001u);
    CHECK_EQ(r.calls[1].first, 0x0104u); CHECK_EQ(r.calls[1].second, 0xBBBB0002u);
    CHECK_EQ(r.calls[2].first, 0x0108u); CHECK_EQ(r.calls[2].second, 0xCCCC0003u);
    CHECK_EQ(p.get, 0x1010u);
    CHECK_EQ(r.gets.size(), 1u);  // one command, one get update
  }
  // non-incrementing: every argument goes to the same method (0x1818 = INLINE_ARRAY), sub channel bits kept (method 0x2184)
  {
    Mem m;
    Rec r;
    m.put(0x1000, {0x40000000u | hdr(2, 0x1818), 1, 2, hdr(1, 0x2184), 0x66});
    r.put_value = 0x1014;
    FifoParser p(m, r);
    p.get = 0x1000;
    std::string err;
    CHECK(p.run(err));
    CHECK_EQ(r.calls.size(), 3u);
    CHECK_EQ(r.calls[0].first, 0x1818u); CHECK_EQ(r.calls[1].first, 0x1818u);
    CHECK_EQ(r.calls[2].first, 0x2184u);
    CHECK_EQ(r.calls[2].first >> 13, 1u);  // sub channel 1 (NV0039 window)
  }
  // old style jump, new style jump, call and return
  {
    Mem m;
    Rec r;
    m.put(0x1000, {0x20000000u | 0x2000});            // jump (old) to 0x2000
    m.put(0x2000, {hdr(1, 0x0100), 0x11, 0x00000001u | 0x3000});  // method, then long jump to 0x3000
    m.put(0x3000, {0x00000002u | 0x4000, hdr(1, 0x0104), 0x33});  // call 0x4000, then a method
    m.put(0x4000, {hdr(1, 0x0108), 0x22, 0x00020000});      // method, return
    r.put_value = 0x300C;  // stop after the method at 0x3004..0x3008
    FifoParser p(m, r);
    p.get = 0x1000;
    std::string err;
    CHECK(p.run(err));
    CHECK_EQ(r.calls.size(), 3u);
    CHECK_EQ(r.calls[0].first, 0x0100u); CHECK_EQ(r.calls[0].second, 0x11u);
    CHECK_EQ(r.calls[1].first, 0x0108u); CHECK_EQ(r.calls[1].second, 0x22u);
    CHECK_EQ(r.calls[2].first, 0x0104u); CHECK_EQ(r.calls[2].second, 0x33u);
    CHECK_EQ(p.call_depth(), 0u);
    CHECK_EQ(p.get, 0x300Cu);
  }
  // no-ops are skipped, junk words are reported and skipped, return without call is junk
  {
    Mem m;
    Rec r;
    m.put(0x1000, {0, 0, 0x80000000u, 0x00020000, hdr(1, 0x0100), 7});
    r.put_value = 0x1018;
    FifoParser p(m, r);
    p.get = 0x1000;
    std::string err;
    CHECK(p.run(err));
    CHECK_EQ(r.calls.size(), 1u);
    CHECK_EQ(r.bad.size(), 2u);
    CHECK_EQ(r.bad[0], 0x80000000u);
    CHECK_EQ(r.bad[1], 0x00020000u);
  }
  // reading from unmapped io memory is an error, not a crash
  {
    Mem m;
    Rec r;
    r.put_value = 0x1004;
    FifoParser p(m, r);
    p.get = 0x1000;
    std::string err;
    CHECK(!p.run(err));
    CHECK(!err.empty());
  }
  // a command with 0x7FF arguments (maximum count) is accepted
  {
    Mem m;
    Rec r;
    m.w[0x1000] = hdr(0x7FF, 0x0B80);
    for (u32 i = 0; i < 0x7FF; ++i) m.w[0x1004 + 4 * i] = i;
    r.put_value = 0x1004 + 4 * 0x7FF;
    FifoParser p(m, r);
    p.get = 0x1000;
    std::string err;
    CHECK(p.run(err));
    CHECK_EQ(r.calls.size(), 0x7FFu);
    CHECK_EQ(r.calls[0x7FE].first, 0x0B80u + 4 * 0x7FE);
  }
  return TEST_RESULT();
}
