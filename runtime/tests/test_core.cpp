// NID derivation, memory, allocator. Expected values come from sha1sum on name+suffix (little endian first word) and by hand.
#include "check.hpp"
#include <chrono>
#include <thread>

#include "ps3rt/host.hpp"
#include "ps3rt/memory.hpp"
#include "ps3rt/nid.hpp"

using namespace ps3rt;

int main() {
  // FIPS 180 vectors: sha1("abc") = a9993e36 4706816a ba3e2571 7850c26c 9cd0d89d, sha1("") = da39a3ee ...
  const auto d = sha1("abc", 3);
  CHECK_EQ(d[0], 0xa9);
  CHECK_EQ(d[1], 0x99);
  CHECK_EQ(d[19], 0x9d);
  CHECK_EQ(sha1("", 0)[0], 0xda);
  // sha1sum(name + suffix) first digest bytes, read little endian.
  CHECK_EQ(nid_of("sys_initialize_tls"), 0x744680a2u);     // digest a2804674
  CHECK_EQ(nid_of("sys_lwmutex_create"), 0x2f85c0efu);     // digest efc0852f
  CHECK_EQ(nid_of("sys_ppu_thread_create"), 0x24a1ea07u);  // digest 07eaa124
  CHECK_EQ(nid_of("cellFsOpen"), 0x718bf5f8u);             // digest f8f58b71
  CHECK_EQ(nid_of("cellGcmInit"), 0xb477f06au);            // digest 6af077b4

  RangeAllocator a(0x1000, 0x10000);
  CHECK_EQ(a.alloc(0x1000, 0x1000), 0x1000u);
  CHECK_EQ(a.alloc(0x1800, 0x1000), 0x2000u);  // size rounded up to 0x2000
  CHECK_EQ(a.alloc(0x1000, 0x1000), 0x4000u);
  CHECK_EQ(a.free(0x2000), 0x2000u);
  CHECK_EQ(a.alloc(0x2000, 0x1000), 0x2000u);  // reuses the hole
  CHECK_EQ(a.free(0x1000), 0x1000u);
  CHECK_EQ(a.free(0x1234), 0u);  // not a block start
  CHECK_EQ(a.free(0x2000), 0x2000u);
  CHECK_EQ(a.free(0x4000), 0x1000u);
  CHECK_EQ(a.free_bytes(), 0x10000u);  // coalesced again
  CHECK(a.alloc_fixed(0x3000, 0x1000));
  CHECK(!a.alloc_fixed(0x3800, 0x100));
  CHECK_EQ(a.alloc(0x100, 0x10000), 0u);  // the size is rounded up to the alignment: 0x10000 bytes at 0x10000 would end past 0x11000

  Memory m;
  CHECK(m.valid());
  CHECK(m.map(0x10000, 0x2000));
  CHECK(m.is_mapped(0x10000, 0x2000));
  CHECK(!m.is_mapped(0x10000, 0x3000));
  m.w32(0x10000, 0x11223344);
  CHECK_EQ(m.r8(0x10000), 0x11);  // big endian
  CHECK_EQ(m.r8(0x10003), 0x44);
  CHECK_EQ(m.r16(0x10001), 0x2233);
  m.w64(0x10008, 0x0102030405060708ull);
  CHECK_EQ(m.r8(0x10008), 1);
  CHECK_EQ(m.r32(0x1000c), 0x05060708u);
  CHECK(m.map(0x11000, 0x3000));  // overlaps the existing mapping: content kept
  CHECK_EQ(m.r32(0x10000), 0x11223344u);
  CHECK(m.is_mapped(0x10000, 0x4000));
  m.write_cstr(0x10100, "hello");
  CHECK(m.read_cstr(0x10100) == "hello");
  m.unmap(0x11000, 0x1000);
  CHECK(m.is_mapped(0x10000, 0x1000));
  CHECK(!m.is_mapped(0x11000, 1));
  CHECK(m.is_mapped(0x12000, 0x2000));
  CHECK(m.map(0x11000, 0x1000));
  CHECK_EQ(m.r32(0x11000), 0u);  // released pages come back zeroed
  // time scale (test accelerator): guest durations shrink by the factor, guest time advances by it
  {
    ps3rt::set_time_scale(1.0);
    CHECK_EQ(ps3rt::scaled_host_us(1000), 1000u);
    ps3rt::set_time_scale(4.0);
    CHECK_EQ(ps3rt::scaled_host_us(1000), 251u);  // 1000 / 4 + 1
    const ps3rt::u64 g0 = ps3rt::monotonic_us();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    const ps3rt::u64 dg = ps3rt::monotonic_us() - g0;
    CHECK(dg >= 195000 && dg < 600000);  // about 4 x 50 ms of guest time (generous upper bound for a loaded host)
    ps3rt::set_time_scale(1.0);
  }
  return TEST_RESULT();
}
