// Debugging aids: guest call stack walk, file system trace hook, memory watch (accesses to a watched page still work and nothing is lost).
#include <fstream>
#include <thread>

#include "../src/watch.hpp"
#include "fixture.hpp"

using namespace ps3rt;

int main() {
  TestRuntime t("debug");
  Memory& m = t.mem();

  // Call stack: r1 -> frame A (back chain B, saved lr 0x1111 at B+16) -> frame B (back chain C, saved lr 0x2222) -> C (chain 0)
  {
    const ea_t a = t.scratch + 0x1000, b = t.scratch + 0x1100, c = t.scratch + 0x1200;
    m.w64(a, b);
    m.w64(b, c);
    m.w64(c, 0);
    m.w64(b + 16, 0x1111);  // saved lr of the function that owns frame b
    m.w64(c + 16, 0x2222);
    PPCContext ctx{};
    ctx.r[1].u64 = a;
    ctx.lr = 0x9999;
    ctx.thread_id = 7;
    const std::string s = guest_backtrace(m, &ctx);
    CHECK(s.find("lr  0x00009999") != std::string::npos);
    CHECK(s.find("#0  0x00001111  (frame at 0x" ) != std::string::npos);
    CHECK(s.find("#1  0x00002222") != std::string::npos);
    CHECK(s.find("#2") == std::string::npos);  // the chain ends at c
  }

  // File system trace: path, arguments and results are reported
  {
    std::ofstream(t.root / "bdvd" / "PS3_GAME" / "USRDIR" / "f.bin") << "0123456789";
    std::vector<std::string> lines;
    t.rt->vfs.trace = [&](const std::string& s) { lines.push_back(s); };
    u32 fd = 0;
    CHECK(t.rt->vfs.open("/app_home/f.bin", 0, &fd) == 0);
    char buf[16];
    u64 n = 0;
    CHECK(t.rt->vfs.read(fd, buf, 4, &n) == 0 && n == 4);
    CHECK(t.rt->vfs.open("/app_home/missing", 0, &fd) != 0);
    CHECK(lines.size() == 3);
    CHECK(lines[0].find("open(path=\"/app_home/f.bin\"") == 0 && lines[0].find("= 0x00000000") != std::string::npos);
    CHECK(lines[1].find("nread=4") != std::string::npos);
    CHECK(lines[2].find("= 0x80010006") != std::string::npos);
    t.rt->vfs.trace = nullptr;
  }

  // Watch: guest memory inside watched pages stays correct for reads and writes from several threads
  {
    const ea_t w = t.scratch + 0x4000;
    CHECK(watch_add(*t.rt, w + 0x10, 8));
    m.w32(w + 0x10, 0xdeadbeef);  // hit (logged), page opens for a moment
    CHECK(m.r32(w + 0x10) == 0xdeadbeef);
    std::atomic<int> bad{0};
    auto work = [&](u32 off) {
      for (u32 i = 0; i < 2000; ++i) {
        m.w32(w + off, i);
        if (m.r32(w + off) != i) ++bad;
      }
    };
    std::thread t1(work, 0x200), t2(work, 0x300), t3(work, 0x400);  // other data in the watched page
    t1.join();
    t2.join();
    t3.join();
    CHECK(bad == 0);
    CHECK(m.r32(w + 0x10) == 0xdeadbeef);
  }
  std::printf("ok\n");
  return 0;
}
