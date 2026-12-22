// lv2 view: ELF images, thread groups (start/join/terminate/exit/restart/suspend/scheduling), thread calls (events, receive_event, exit
// status, LS windows, signals), error codes.
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>

#include "spu_asm.hpp"

using namespace st;
namespace s = sa;

namespace {

// ---- ELF builder ----
void be32w(std::vector<u8>& v, size_t at, u32 x) { for (int i = 0; i < 4; i++) v[at + i] = static_cast<u8>(x >> (24 - 8 * i)); }
void be16w(std::vector<u8>& v, size_t at, u32 x) { v[at] = static_cast<u8>(x >> 8); v[at + 1] = static_cast<u8>(x); }

struct Seg { u32 type, vaddr, memsz; std::vector<u8> data; };

std::vector<u8> make_elf(u32 entry, const std::vector<Seg>& segs) {
  std::vector<u8> v(0x34 + 0x20 * segs.size(), 0);
  v[0] = 0x7F; v[1] = 'E'; v[2] = 'L'; v[3] = 'F'; v[4] = 1; v[5] = 2; v[6] = 1;
  be16w(v, 16, 2); be16w(v, 18, 0x17); be32w(v, 20, 1); be32w(v, 24, entry); be32w(v, 28, 0x34); be16w(v, 40, 0x34); be16w(v, 42, 0x20);
  be16w(v, 44, static_cast<u32>(segs.size()));
  size_t at = 0x34;
  for (const Seg& sg : segs) {
    while (v.size() % 16) v.push_back(0);
    const u32 off = static_cast<u32>(v.size());
    v.insert(v.end(), sg.data.begin(), sg.data.end());
    be32w(v, at, sg.type); be32w(v, at + 4, off); be32w(v, at + 8, sg.vaddr); be32w(v, at + 12, sg.vaddr);
    be32w(v, at + 16, static_cast<u32>(sg.data.size())); be32w(v, at + 20, sg.memsz); be32w(v, at + 24, 5); be32w(v, at + 28, 0x80);
    at += 0x20;
  }
  return v;
}

std::vector<u8> words_to_bytes(const std::vector<u32>& w) {
  std::vector<u8> b;
  for (u32 x : w) for (int i = 0; i < 4; i++) b.push_back(static_cast<u8>(x >> (24 - 8 * i)));
  return b;
}

struct P {
  std::vector<u32> w;
  void e(u32 x) { w.push_back(x); }
  void li(u32 reg, u32 v) { e(s::ilhu(reg, static_cast<s32>(v >> 16))); e(s::iohl(reg, static_cast<s32>(v & 0xFFFF))); }
  void ch(u32 channel, u32 v) { li(30, v); e(s::wrch(channel, 30)); }
  void wait_tag0() { ch(MFC_WrTagMask, 1); ch(MFC_WrTagUpdate, 2); e(s::rdch(31, MFC_RdTagStat)); }
  u32 here() const { return static_cast<u32>(w.size()) * 4; }
};

constexpr u32 kEntry = 0x100;

// ---- environment ----
struct Env {
  std::vector<u8> ram = std::vector<u8>(1 << 22, 0);
  std::mutex m;
  struct Ev { u32 queue; u64 source, d1, d2, d3; };
  std::vector<Ev> events;
  std::vector<std::string> fatals;
  // receive_event script: number of "timeouts" before the event, then the event
  std::atomic<int> recv_timeouts{3};
  u64 recv_event[4] = {0, 0x1111, 0x2222, 0x3333};
  std::unique_ptr<SpuSystem> sys;
  Env() {
    SystemHost h;
    h.mem = ram.data();
    h.mem_size = ram.size();
    h.send_event = [this](u32 q, u64 src, u64 d1, u64 d2, u64 d3) -> s32 {
      std::lock_guard<std::mutex> lk(m);
      events.push_back({q, src, d1, d2, d3});
      return 0;
    };
    h.receive_event = [this](u32 q, u64 out[4], u64, s32& err) -> bool {
      err = 0;
      if (q != 0x8D000002) { err = LV2_ESRCH; return false; }
      if (recv_timeouts-- > 0) { std::this_thread::sleep_for(std::chrono::milliseconds(2)); return false; }
      for (int i = 0; i < 4; i++) out[i] = recv_event[i];
      return true;
    };
    h.queue_exists = [](u32 q) -> s32 { return (q >> 24) == 0x8D ? 0 : LV2_ESRCH; };
    h.fatal = [this](const std::string& msg) { std::lock_guard<std::mutex> lk(m); fatals.push_back(msg); };
    sys.reset(new SpuSystem(h));
  }
  u32 get32(u32 ea) const { u32 v; std::memcpy(&v, ram.data() + ea, 4); return be32(v); }
  // Places the program in guest memory as an ELF and returns the init record.
  SpuThreadInit image(const P& p, u32 at, const std::string& name, std::vector<Seg> extra = {}) {
    std::vector<Seg> segs;
    segs.push_back({1, kEntry, static_cast<u32>(p.w.size() * 4), words_to_bytes(p.w)});
    for (auto& e : extra) segs.push_back(e);
    const std::vector<u8> elf = make_elf(kEntry, segs);
    std::memcpy(ram.data() + at, elf.data(), elf.size());
    SpuThreadInit init;
    const std::string err = parse_spu_elf(ram.data() + at, elf.size(), at, init.image);
    if (!err.empty()) { std::fprintf(stderr, "parse failed: %s\n", err.c_str()); g_failures++; }
    init.name = name;
    return init;
  }
};

// writes `value` (register r4, word 0) to the EA in r3 and exits with status r5
P store_and_exit() {
  P p;
  p.e(s::rotqbyi(3, 3, 4));
  p.e(s::rotqbyi(4, 4, 4));
  p.e(s::stqa(4, 0x2000));
  p.ch(MFC_LSA, 0x2000); p.ch(MFC_EAH, 0); p.e(s::wrch(MFC_EAL, 3)); p.ch(MFC_Size, 16); p.ch(MFC_TagID, 0); p.ch(MFC_Cmd, MFC_PUT);
  p.wait_tag0();
  p.e(s::wrch(SPU_WrOutMbox, 4));
  p.e(s::stop(SYS_SPU_THREAD_STOP_THREAD_EXIT));
  return p;
}

void test_elf() {
  std::vector<u32> code = {s::il(3, 1), s::stop(0)};
  std::vector<Seg> segs = {{1, 0x3000, 8, words_to_bytes(code)}, {1, 0x4000, 0x100, std::vector<u8>(0x20, 0xAB)}, {4, 0, 0x20, std::vector<u8>(0x20, 0)}};
  const std::vector<u8> elf = make_elf(0x3000, segs);
  Image img;
  CHECK(parse_spu_elf(elf.data(), elf.size(), 0x1000, img).empty());
  CHECK_EQ(img.entry, 0x3000u);
  CHECK_EQ(img.segs.size(), 4u);  // copy, copy, fill, info
  CHECK_EQ(img.segs[0].type, SYS_SPU_SEGMENT_TYPE_COPY);
  CHECK_EQ(img.segs[0].ls, 0x3000u);
  CHECK_EQ(img.segs[0].size, 8u);
  CHECK_EQ(img.segs[0].addr, 0x1000u + 0xA0);  // 0x34 header + 3 * 0x20 program headers = 0x94, segments are 16 byte aligned
  CHECK_EQ(img.segs[1].type, SYS_SPU_SEGMENT_TYPE_COPY);
  CHECK_EQ(img.segs[1].size, 0x20u);
  CHECK_EQ(img.segs[2].type, SYS_SPU_SEGMENT_TYPE_FILL);
  CHECK_EQ(img.segs[2].ls, 0x4020u);
  CHECK_EQ(img.segs[2].size, 0xE0u);
  CHECK_EQ(img.segs[3].type, SYS_SPU_SEGMENT_TYPE_INFO);
  // rejections
  std::vector<u8> bad = elf;
  bad[18] = 0; bad[19] = 0x14;  // PowerPC
  CHECK(!parse_spu_elf(bad.data(), bad.size(), 0, img).empty());
  bad = elf; bad[5] = 1;
  CHECK(!parse_spu_elf(bad.data(), bad.size(), 0, img).empty());
  bad = elf; bad[0] = 0;
  CHECK(!parse_spu_elf(bad.data(), bad.size(), 0, img).empty());
  bad = elf; bad.resize(0x40);
  CHECK(!parse_spu_elf(bad.data(), bad.size(), 0, img).empty());
  std::vector<Seg> big = {{1, 0x3F000, 0x2000, words_to_bytes(code)}};
  const std::vector<u8> e2 = make_elf(0x3F000, big);
  CHECK(parse_spu_elf(e2.data(), e2.size(), 0, img).find("fit") != std::string::npos);
}

void test_group_basic() {
  Env env;
  SpuSystem& S = *env.sys;
  u32 g = 0;
  CHECK_EQ(S.group_create(2, 100, 0, "test", &g), LV2_OK);
  CHECK(S.group_state(g) == GroupState::NotInitialized);
  u32 t0 = 0, t1 = 0;
  SpuThreadInit i0 = env.image(store_and_exit(), 0x10000, "t0"), i1 = env.image(store_and_exit(), 0x20000, "t1");
  i0.args[0] = 0x30000; i0.args[1] = 0x11111111;
  i1.args[0] = 0x30010; i1.args[1] = 0x22222222;
  CHECK_EQ(S.group_start(g), LV2_ESTAT);                       // not initialized
  CHECK_EQ(S.thread_initialize(g, 0, i0, &t0), LV2_OK);
  CHECK_EQ(S.thread_initialize(g, 0, i1, &t1), LV2_EBUSY);     // slot taken
  CHECK_EQ(S.thread_initialize(g, 2, i1, &t1), LV2_EINVAL);    // slot out of range
  CHECK_EQ(S.thread_initialize(g, 1, i1, &t1), LV2_OK);
  CHECK(S.group_state(g) == GroupState::Initialized);
  CHECK_EQ(S.thread_initialize(g, 1, i1, &t1), LV2_ESTAT);
  s32 st = 0;
  CHECK_EQ(S.thread_get_exit_status(t0, &st), LV2_ESTAT);       // not finished
  std::vector<std::pair<u32, u64>> dummy;
  CHECK_EQ(S.group_connect_event(g, 0x8D000001, SYS_SPU_THREAD_GROUP_EVENT_RUN), LV2_OK);
  CHECK_EQ(S.group_connect_event(g, 0x8D000001, SYS_SPU_THREAD_GROUP_EVENT_RUN), LV2_EISCONN);
  CHECK_EQ(S.group_start(g), LV2_OK);
  JoinResult jr;
  CHECK_EQ(S.group_join(g, &jr, 5000000), LV2_OK);
  CHECK_EQ(jr.cause, static_cast<u32>(SYS_SPU_THREAD_GROUP_JOIN_ALL_THREADS_EXIT));
  CHECK_EQ(jr.status, 0);
  CHECK(S.group_state(g) == GroupState::Initialized);
  CHECK_EQ(env.get32(0x30000), 0x11111111u);
  CHECK_EQ(env.get32(0x30010), 0x22222222u);
  CHECK_EQ(S.thread_get_exit_status(t0, &st), LV2_OK);
  CHECK_EQ(st, 0x11111111);
  CHECK_EQ(S.thread_get_exit_status(t1, &st), LV2_OK);
  CHECK_EQ(st, 0x22222222);
  {
    std::lock_guard<std::mutex> lk(env.m);
    CHECK_EQ(env.events.size(), 1u);
    if (!env.events.empty()) {
      CHECK_EQ(env.events[0].queue, 0x8D000001u);
      CHECK_EQ(env.events[0].source, static_cast<u64>(SYS_SPU_THREAD_GROUP_EVENT_RUN_KEY));
      CHECK_EQ(env.events[0].d1, static_cast<u64>(g));
    }
    CHECK(env.fatals.empty());
  }
  // the group can run again (new arguments through set_argument), join clears the join state
  const u64 args[4] = {0x30020, 0x33333333, 0, 0};
  CHECK_EQ(S.thread_set_argument(t0, args), LV2_OK);
  CHECK_EQ(S.group_start(g), LV2_OK);
  CHECK_EQ(S.group_join(g, &jr, 5000000), LV2_OK);
  CHECK_EQ(env.get32(0x30020), 0x33333333u);
  CHECK_EQ(S.group_join(g, &jr, 20000), LV2_ETIMEDOUT);          // nothing left to join
  CHECK_EQ(S.group_disconnect_event(g, SYS_SPU_THREAD_GROUP_EVENT_RUN), LV2_OK);
  CHECK_EQ(S.group_disconnect_event(g, SYS_SPU_THREAD_GROUP_EVENT_RUN), LV2_ENOTCONN);
  CHECK_EQ(S.group_destroy(g), LV2_OK);
  CHECK_EQ(S.group_destroy(g), LV2_ESRCH);
  CHECK_EQ(S.group_join(g, &jr, 1000), LV2_ESRCH);
}

P spin() {
  P p;
  p.e(s::br(0));
  return p;
}

void test_exit_and_terminate() {
  {  // group exit by one thread stops the others: status in the join result
    Env env;
    SpuSystem& S = *env.sys;
    u32 g = 0, t0 = 0, t1 = 0;
    CHECK_EQ(S.group_create(2, 100, 0, "exit", &g), LV2_OK);
    P ex;
    ex.li(4, 77);
    ex.e(s::wrch(SPU_WrOutMbox, 4));
    ex.e(s::stop(SYS_SPU_THREAD_STOP_GROUP_EXIT));
    CHECK_EQ(S.thread_initialize(g, 0, env.image(ex, 0x10000, "a"), &t0), LV2_OK);
    CHECK_EQ(S.thread_initialize(g, 1, env.image(spin(), 0x20000, "b"), &t1), LV2_OK);
    CHECK_EQ(S.group_start(g), LV2_OK);
    JoinResult jr;
    CHECK_EQ(S.group_join(g, &jr, 5000000), LV2_OK);
    CHECK_EQ(jr.cause, static_cast<u32>(SYS_SPU_THREAD_GROUP_JOIN_GROUP_EXIT));
    CHECK_EQ(jr.status, 77);
    s32 st;
    CHECK_EQ(S.thread_get_exit_status(t0, &st), LV2_ESTAT);   // group exit is not a thread exit
    CHECK_EQ(S.group_destroy(g), LV2_OK);
  }
  {  // terminate a running group
    Env env;
    SpuSystem& S = *env.sys;
    u32 g = 0, t0 = 0, t1 = 0;
    CHECK_EQ(S.group_create(2, 100, 0, "term", &g), LV2_OK);
    CHECK_EQ(S.thread_initialize(g, 0, env.image(spin(), 0x10000, "a"), &t0), LV2_OK);
    CHECK_EQ(S.thread_initialize(g, 1, env.image(spin(), 0x20000, "b"), &t1), LV2_OK);
    CHECK_EQ(S.group_terminate(g, 1), LV2_ESTAT);              // not running
    CHECK_EQ(S.group_start(g), LV2_OK);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(S.group_state(g) == GroupState::Running);
    CHECK_EQ(S.group_destroy(g), LV2_EBUSY);
    CHECK_EQ(S.group_terminate(g, -5), LV2_OK);
    JoinResult jr;
    CHECK_EQ(S.group_join(g, &jr, 5000000), LV2_OK);
    CHECK_EQ(jr.cause, static_cast<u32>(SYS_SPU_THREAD_GROUP_JOIN_TERMINATED));
    CHECK_EQ(jr.status, -5);
    CHECK_EQ(S.group_destroy(g), LV2_OK);
  }
  {  // unknown stop code: loud (fatal callback) and the thread stops
    Env env;
    SpuSystem& S = *env.sys;
    u32 g = 0, t0 = 0;
    CHECK_EQ(S.group_create(1, 100, 0, "stop", &g), LV2_OK);
    P p;
    p.e(s::stop(0x3333));
    CHECK_EQ(S.thread_initialize(g, 0, env.image(p, 0x10000, "a"), &t0), LV2_OK);
    CHECK_EQ(S.group_start(g), LV2_OK);
    JoinResult jr;
    CHECK_EQ(S.group_join(g, &jr, 5000000), LV2_OK);
    CHECK_EQ(env.fatals.size(), 1u);
    CHECK(!env.fatals.empty() && env.fatals[0].find("stop 0x3333") != std::string::npos);
    CHECK_EQ(S.group_destroy(g), LV2_OK);
  }
  {  // illegal instruction: fault is reported with the thread name
    Env env;
    SpuSystem& S = *env.sys;
    u32 g = 0, t0 = 0;
    CHECK_EQ(S.group_create(1, 100, 0, "ill", &g), LV2_OK);
    P p;
    p.e(0x00800000);
    CHECK_EQ(S.thread_initialize(g, 0, env.image(p, 0x10000, "illegal-thread"), &t0), LV2_OK);
    CHECK_EQ(S.group_start(g), LV2_OK);
    JoinResult jr;
    CHECK_EQ(S.group_join(g, &jr, 5000000), LV2_OK);
    CHECK_EQ(env.fatals.size(), 1u);
    CHECK(!env.fatals.empty() && env.fatals[0].find("illegal-thread") != std::string::npos && env.fatals[0].find("0x00800000") != std::string::npos);
  }
}

void test_events_from_spu() {
  Env env;
  SpuSystem& S = *env.sys;
  u32 g = 0, t0 = 0;
  CHECK_EQ(S.group_create(1, 100, 0, "ev", &g), LV2_OK);
  // send_event on spup 3 (connected) and spup 4 (not connected); result words go to the exit record in memory
  P p;
  p.li(20, 0x55);
  p.e(s::wrch(SPU_WrOutMbox, 20));
  p.li(21, (3u << 24) | 0x123456);
  p.e(s::wrch(SPU_WrOutIntrMbox, 21));
  p.e(s::rdch(22, SPU_RdInMbox));                      // lv2 result
  p.li(20, 0x66);
  p.e(s::wrch(SPU_WrOutMbox, 20));
  p.li(21, (4u << 24) | 0x1);
  p.e(s::wrch(SPU_WrOutIntrMbox, 21));
  p.e(s::rdch(23, SPU_RdInMbox));
  // throw_event (64 + spup) has no result
  p.li(20, 0x77);
  p.e(s::wrch(SPU_WrOutMbox, 20));
  p.li(21, ((64u + 3) << 24) | 0x9);
  p.e(s::wrch(SPU_WrOutIntrMbox, 21));
  // pack r22 into word 0 and r23 into word 1 of r24: r24 = (r22, r23, 0, 0)
  p.e(s::rotqbyi(26, 23, 12));    // r23 word 0 -> word 1
  p.e(s::or_(24, 22, 26));
  p.e(s::stqa(24, 0x2000));
  p.ch(MFC_LSA, 0x2000); p.ch(MFC_EAH, 0); p.ch(MFC_EAL, 0x40000); p.ch(MFC_Size, 16); p.ch(MFC_TagID, 0); p.ch(MFC_Cmd, MFC_PUT);
  p.wait_tag0();
  p.e(s::wrch(SPU_WrOutMbox, 0));
  p.e(s::stop(SYS_SPU_THREAD_STOP_THREAD_EXIT));
  CHECK_EQ(S.thread_initialize(g, 0, env.image(p, 0x10000, "ev"), &t0), LV2_OK);
  CHECK_EQ(S.thread_connect_event(t0, 0x8D000001, SYS_SPU_THREAD_EVENT_USER, 3), LV2_OK);
  CHECK_EQ(S.thread_connect_event(t0, 0x8D000001, SYS_SPU_THREAD_EVENT_USER, 3), LV2_EISCONN);
  CHECK_EQ(S.thread_connect_event(t0, 0x7D000001, SYS_SPU_THREAD_EVENT_USER, 5), LV2_ESRCH);  // no such queue
  CHECK_EQ(S.thread_connect_event(t0, 0x8D000001, SYS_SPU_THREAD_EVENT_USER, 64), LV2_EINVAL);
  CHECK_EQ(S.group_start(g), LV2_OK);
  JoinResult jr;
  CHECK_EQ(S.group_join(g, &jr, 5000000), LV2_OK);
  CHECK(env.fatals.empty());
  CHECK_EQ(env.get32(0x40000), 0u);                          // send_event to spup 3: CELL_OK
  CHECK_EQ(env.get32(0x40004), static_cast<u32>(LV2_ENOTCONN));   // spup 4: ENOTCONN
  std::lock_guard<std::mutex> lk(env.m);
  CHECK_EQ(env.events.size(), 2u);                           // the send and the throw
  if (env.events.size() == 2) {
    CHECK_EQ(env.events[0].queue, 0x8D000001u);
    CHECK_EQ(env.events[0].source, static_cast<u64>(SYS_SPU_THREAD_EVENT_USER_KEY));
    CHECK_EQ(env.events[0].d1, static_cast<u64>(t0));
    CHECK_EQ(env.events[0].d2, (3ull << 32) | 0x123456);
    CHECK_EQ(env.events[0].d3, 0x55u);
    CHECK_EQ(env.events[1].d2, (3ull << 32) | 0x9);
    CHECK_EQ(env.events[1].d3, 0x77u);
  }
}

void test_receive_event_and_bind() {
  Env env;
  SpuSystem& S = *env.sys;
  u32 g = 0, t0 = 0;
  CHECK_EQ(S.group_create(1, 100, 0, "recv", &g), LV2_OK);
  P p;
  auto receive = [&](u32 spuq, u32 out_ea, bool full) {
    p.li(20, spuq);
    p.e(s::wrch(SPU_WrOutMbox, 20));
    p.e(s::stop(SYS_SPU_THREAD_STOP_RECEIVE_EVENT));
    p.e(s::rdch(21, SPU_RdInMbox));  // status (an error is the only entry)
    p.e(s::il(25, 0));
    p.e(s::or_(25, 21, 25));
    if (full) {  // success: three more entries, the data words
      p.e(s::rdch(22, SPU_RdInMbox));
      p.e(s::rdch(23, SPU_RdInMbox));
      p.e(s::rdch(24, SPU_RdInMbox));
      // r21..r24 -> quad (21, 22, 23, 24) via rotates and or
      p.e(s::rotqbyi(22, 22, 12)); p.e(s::rotqbyi(23, 23, 8)); p.e(s::rotqbyi(24, 24, 4));
      p.e(s::or_(25, 21, 22)); p.e(s::or_(25, 25, 23)); p.e(s::or_(25, 25, 24));
    }
    p.e(s::stqa(25, 0x2000));
    p.ch(MFC_LSA, 0x2000); p.ch(MFC_EAH, 0); p.ch(MFC_EAL, out_ea); p.ch(MFC_Size, 16); p.ch(MFC_TagID, 0); p.ch(MFC_Cmd, MFC_PUT);
    p.wait_tag0();
  };
  receive(7, 0x40000, true);
  receive(9, 0x40010, false);   // not bound: EINVAL
  p.li(20, 0);
  p.e(s::wrch(SPU_WrOutMbox, 20));
  p.e(s::stop(SYS_SPU_THREAD_STOP_THREAD_EXIT));
  CHECK_EQ(S.thread_initialize(g, 0, env.image(p, 0x10000, "recv"), &t0), LV2_OK);
  CHECK_EQ(S.thread_bind_queue(t0, 0x8D000002, 7), LV2_OK);
  CHECK_EQ(S.thread_bind_queue(t0, 0x8D000002, 7), LV2_EBUSY);
  CHECK_EQ(S.thread_bind_queue(t0, 0x8D000002, 64), LV2_EINVAL);
  CHECK_EQ(S.thread_bind_queue(t0, 0x7D000002, 8), LV2_ESRCH);
  CHECK_EQ(S.thread_unbind_queue(t0, 8), LV2_ESRCH);
  CHECK_EQ(S.group_start(g), LV2_OK);
  JoinResult jr;
  CHECK_EQ(S.group_join(g, &jr, 5000000), LV2_OK);
  CHECK(env.fatals.empty());
  CHECK_EQ(env.get32(0x40000), 0u);
  CHECK_EQ(env.get32(0x40004), 0x1111u);
  CHECK_EQ(env.get32(0x40008), 0x2222u);
  CHECK_EQ(env.get32(0x4000C), 0x3333u);
  CHECK_EQ(env.get32(0x40010), static_cast<u32>(LV2_EINVAL));
  CHECK_EQ(S.thread_unbind_queue(t0, 7), LV2_OK);
}

void test_thread_calls_ls_signal_mailbox() {
  Env env;
  SpuSystem& S = *env.sys;
  u32 g = 0, t0 = 0, t1 = 0;
  CHECK_EQ(S.group_create(2, 100, 0, "calls", &g), LV2_OK);
  // thread 0: waits for the PPU mailbox word (an EA), then DMAs 16 bytes of its LS at 0x3000 into thread 1's LS window (slot 1, 0x3000),
  // then signals thread 1 (SNR1 of slot 1) with 0xBEEF and exits.
  P a;
  a.e(s::rdch(10, SPU_RdInMbox));
  a.e(s::stqa(10, 0x3000));
  a.ch(MFC_LSA, 0x3000); a.ch(MFC_EAH, 0); a.ch(MFC_EAL, kSpuThreadBase + 1 * kSpuThreadStride + 0x3000); a.ch(MFC_Size, 16); a.ch(MFC_TagID, 0); a.ch(MFC_Cmd, MFC_PUT);
  a.wait_tag0();
  a.li(11, 0xBEEF);
  a.e(s::stqa(11, 0x3010));
  a.ch(MFC_LSA, 0x3010); a.ch(MFC_EAL, kSpuThreadBase + 1 * kSpuThreadStride + kSpuSnr1Offset); a.ch(MFC_Size, 4); a.ch(MFC_Cmd, MFC_SNDSIG);
  a.li(12, 0);
  a.e(s::wrch(SPU_WrOutMbox, 12));
  a.e(s::stop(SYS_SPU_THREAD_STOP_THREAD_EXIT));
  // thread 1: waits for the signal and exits with it as status
  P b;
  b.e(s::rdch(10, SPU_RdSigNotify1));
  b.e(s::wrch(SPU_WrOutMbox, 10));
  b.e(s::stop(SYS_SPU_THREAD_STOP_THREAD_EXIT));
  CHECK_EQ(S.thread_initialize(g, 0, env.image(a, 0x10000, "a"), &t0), LV2_OK);
  CHECK_EQ(S.thread_initialize(g, 1, env.image(b, 0x20000, "b"), &t1), LV2_OK);
  CHECK_EQ(S.thread_write_snr(t1, 2, 1), LV2_EINVAL);
  CHECK_EQ(S.thread_set_spu_cfg(t1, 7), LV2_EINVAL);
  CHECK_EQ(S.thread_set_spu_cfg(t1, 1), LV2_OK);
  u64 cfg = 0;
  CHECK_EQ(S.thread_get_spu_cfg(t1, &cfg), LV2_OK);
  CHECK_EQ(cfg, 1u);
  CHECK_EQ(S.group_start(g), LV2_OK);
  CHECK_EQ(S.thread_write_spu_mb(t0, 0x12345678), LV2_OK);
  JoinResult jr;
  CHECK_EQ(S.group_join(g, &jr, 5000000), LV2_OK);
  CHECK(env.fatals.empty());
  s32 st = 0;
  CHECK_EQ(S.thread_get_exit_status(t1, &st), LV2_OK);
  CHECK_EQ(st, 0xBEEF);
  u64 v = 0;
  CHECK_EQ(S.thread_read_ls(t1, 0x3000, &v, 8), LV2_OK);
  CHECK_EQ(v, 0x1234567800000000ull ^ 0x0ull);   // word 0 of the quadword is the mailbox value
  CHECK_EQ(S.thread_read_ls(t1, 0x3000, &v, 4), LV2_OK);
  CHECK_EQ(v, 0x12345678u);
  CHECK_EQ(S.thread_read_ls(t1, 0x3002, &v, 2), LV2_OK);
  CHECK_EQ(v, 0x5678u);
  CHECK_EQ(S.thread_read_ls(t1, 0x3001, &v, 2), LV2_EINVAL);   // misaligned
  CHECK_EQ(S.thread_read_ls(t1, 0x3001, &v, 1), LV2_OK);
  CHECK_EQ(v, 0x34u);
  CHECK_EQ(S.thread_read_ls(t1, 0x3001, &v, 4), LV2_EINVAL);   // misaligned
  CHECK_EQ(S.thread_read_ls(t1, 0x3FFFF, &v, 2), LV2_EINVAL);
  CHECK_EQ(S.thread_read_ls(t1, 0x3000, &v, 3), LV2_EINVAL);
  CHECK_EQ(S.thread_write_ls(t1, 0x5000, 0x0102030405060708ull, 8), LV2_OK);
  CHECK_EQ(S.thread_read_ls(t1, 0x5004, &v, 4), LV2_OK);
  CHECK_EQ(v, 0x05060708u);
  CHECK_EQ(S.thread_write_ls(0xDEAD, 0, 0, 4), LV2_ESRCH);
  CHECK(S.find_thread(t0) != nullptr && S.find_thread(0xDEAD) == nullptr);
}

void test_scheduling_and_priority() {
  Env env;
  SpuSystem& S = *env.sys;
  P wait_exit;  // waits for a mailbox word, exits with it
  wait_exit.e(s::rdch(10, SPU_RdInMbox));
  wait_exit.e(s::wrch(SPU_WrOutMbox, 10));
  wait_exit.e(s::stop(SYS_SPU_THREAD_STOP_THREAD_EXIT));
  u32 g1 = 0, g2 = 0, g3 = 0;
  CHECK_EQ(S.group_create(6, 100, 0, "big", &g1), LV2_OK);
  CHECK_EQ(S.group_create(7, 100, 0, "toobig", &g3), LV2_EINVAL);
  CHECK_EQ(S.group_create(0, 100, 0, "zero", &g3), LV2_EINVAL);
  CHECK_EQ(S.group_create(1, 5, 0, "prio", &g3), LV2_EINVAL);
  CHECK_EQ(S.group_create(1, 100, 0x77, "type", &g3), LV2_EINVAL);
  CHECK_EQ(S.group_create(2, 100, 0, "small", &g2), LV2_OK);
  u32 ids1[6], ids2[2];
  for (u32 i = 0; i < 6; i++) CHECK_EQ(S.thread_initialize(g1, i, env.image(wait_exit, 0x10000, "w"), &ids1[i]), LV2_OK);
  for (u32 i = 0; i < 2; i++) CHECK_EQ(S.thread_initialize(g2, i, env.image(wait_exit, 0x20000, "w"), &ids2[i]), LV2_OK);
  s32 pr = 0;
  CHECK_EQ(S.group_get_priority(g1, &pr), LV2_OK);
  CHECK_EQ(pr, 100);
  CHECK_EQ(S.group_set_priority(g1, 3), LV2_EINVAL);
  CHECK_EQ(S.group_set_priority(g1, 50), LV2_OK);
  CHECK_EQ(S.group_get_priority(g1, &pr), LV2_OK);
  CHECK_EQ(pr, 50);
  CHECK_EQ(S.group_start(g1), LV2_OK);
  CHECK_EQ(S.group_start(g2), LV2_OK);
  CHECK(S.group_state(g1) == GroupState::Running);
  CHECK_EQ(S.group_start(g1), LV2_ESTAT);            // already running
  CHECK(S.group_state(g2) == GroupState::Ready);     // all six SPUs are busy
  for (u32 i = 0; i < 6; i++) CHECK_EQ(S.thread_write_spu_mb(ids1[i], i + 1), LV2_OK);
  JoinResult jr;
  CHECK_EQ(S.group_join(g1, &jr, 5000000), LV2_OK);
  CHECK_EQ(jr.cause, static_cast<u32>(SYS_SPU_THREAD_GROUP_JOIN_ALL_THREADS_EXIT));
  // g2 starts when the SPUs are free
  for (int tries = 0; tries < 200 && S.group_state(g2) == GroupState::Ready; tries++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
  CHECK(S.group_state(g2) == GroupState::Running);
  for (u32 i = 0; i < 2; i++) CHECK_EQ(S.thread_write_spu_mb(ids2[i], 0x40 + i), LV2_OK);
  CHECK_EQ(S.group_join(g2, &jr, 5000000), LV2_OK);
  s32 st = 0;
  for (u32 i = 0; i < 6; i++) { CHECK_EQ(S.thread_get_exit_status(ids1[i], &st), LV2_OK); CHECK_EQ(st, static_cast<s32>(i + 1)); }
  for (u32 i = 0; i < 2; i++) { CHECK_EQ(S.thread_get_exit_status(ids2[i], &st), LV2_OK); CHECK_EQ(st, static_cast<s32>(0x40 + i)); }
  CHECK_EQ(S.group_destroy(g1), LV2_OK);
  CHECK_EQ(S.group_destroy(g2), LV2_OK);
  // thread_connect_event_all_threads picks a free port number for every thread of a group
  u32 g4 = 0, a = 0, b = 0;
  CHECK_EQ(S.group_create(2, 100, 0, "all", &g4), LV2_OK);
  CHECK_EQ(S.thread_initialize(g4, 0, env.image(wait_exit, 0x10000, "w"), &a), LV2_OK);
  CHECK_EQ(S.thread_initialize(g4, 1, env.image(wait_exit, 0x10000, "w"), &b), LV2_OK);
  CHECK_EQ(S.thread_connect_event(a, 0x8D000001, SYS_SPU_THREAD_EVENT_USER, 0), LV2_OK);
  u8 spup = 99;
  CHECK_EQ(S.group_connect_event_all_threads(g4, 0x8D000001, 0x7, &spup), LV2_OK);
  CHECK_EQ(spup, 1);                                          // port 0 is already used by thread a
  CHECK_EQ(S.group_connect_event_all_threads(g4, 0x8D000001, 0x3, &spup), LV2_EISCONN);
  CHECK_EQ(S.group_connect_event_all_threads(g4, 0x8D000001, 0, &spup), LV2_EINVAL);
  CHECK_EQ(S.group_disconnect_event_all_threads(g4, 1), LV2_OK);
  CHECK_EQ(S.group_destroy(g4), LV2_OK);
}

void test_suspend_resume() {
  Env env;
  SpuSystem& S = *env.sys;
  u32 g = 0, t = 0;
  CHECK_EQ(S.group_create(1, 100, 0, "susp", &g), LV2_OK);
  // counts in a register and stores it to LS 0x2000 every iteration
  P p;
  p.e(s::il(5, 0));
  p.e(s::ai(5, 5, 1));
  p.e(s::stqa(5, 0x2000));
  p.e(s::br(-2));
  CHECK_EQ(S.thread_initialize(g, 0, env.image(p, 0x10000, "count"), &t), LV2_OK);
  CHECK_EQ(S.group_suspend(g), LV2_ESTAT);
  CHECK_EQ(S.group_start(g), LV2_OK);
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  CHECK_EQ(S.group_suspend(g), LV2_OK);
  CHECK(S.group_state(g) == GroupState::Suspended);
  std::this_thread::sleep_for(std::chrono::milliseconds(10));   // let the thread notice
  u64 v1 = 0, v2 = 0, v3 = 0;
  S.thread_read_ls(t, 0x2000, &v1, 4);
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  S.thread_read_ls(t, 0x2000, &v2, 4);
  CHECK_EQ(v1, v2);
  CHECK(v1 > 0);
  CHECK_EQ(S.group_resume(g), LV2_OK);
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  S.thread_read_ls(t, 0x2000, &v3, 4);
  CHECK(v3 > v2);
  CHECK_EQ(S.group_yield(g), LV2_OK);
  CHECK_EQ(S.group_terminate(g, 0), LV2_OK);
  JoinResult jr;
  CHECK_EQ(S.group_join(g, &jr, 5000000), LV2_OK);
  CHECK_EQ(jr.cause, static_cast<u32>(SYS_SPU_THREAD_GROUP_JOIN_TERMINATED));
}

void test_bss_and_args() {
  // a FILL segment clears memory that the image shares with garbage; registers r3..r6 hold the four 64 bit arguments in their preferred
  // doubleword, r1 the stack pointer
  Env env;
  SpuSystem& S = *env.sys;
  u32 g = 0, t = 0;
  CHECK_EQ(S.group_create(1, 100, 0, "bss", &g), LV2_OK);
  P p;
  p.e(s::stqa(3, 0x2000));
  p.e(s::stqa(4, 0x2010));
  p.e(s::stqa(5, 0x2020));
  p.e(s::stqa(6, 0x2030));
  p.e(s::stqa(1, 0x2040));
  p.e(s::lqa(7, 0x4010));   // bss (memsz > filesz): must read as zero
  p.e(s::stqa(7, 0x2050));
  p.e(s::lqa(9, 0x4000));   // the copied part of the segment
  p.e(s::stqa(9, 0x2060));
  p.ch(MFC_LSA, 0x2000); p.ch(MFC_EAH, 0); p.ch(MFC_EAL, 0x40000); p.ch(MFC_Size, 0x70); p.ch(MFC_TagID, 0); p.ch(MFC_Cmd, MFC_PUT);
  p.wait_tag0();
  p.e(s::il(8, 0));
  p.e(s::wrch(SPU_WrOutMbox, 8));
  p.e(s::stop(SYS_SPU_THREAD_STOP_THREAD_EXIT));
  SpuThreadInit init = env.image(p, 0x10000, "bss", {{1, 0x4000, 0x100, std::vector<u8>(16, 0xFF)}, });
  { Segment f; f.type = SYS_SPU_SEGMENT_TYPE_FILL; f.ls = 0x4800; f.size = 0x20; f.addr = 0x01020304; init.image.segs.push_back(f); }
  init.args[0] = 0x1122334455667788ull; init.args[1] = 2; init.args[2] = 3; init.args[3] = 0xFFFFFFFFFFFFFFFFull;
  CHECK_EQ(S.thread_initialize(g, 0, init, &t), LV2_OK);
  CHECK_EQ(S.group_start(g), LV2_OK);
  JoinResult jr;
  CHECK_EQ(S.group_join(g, &jr, 5000000), LV2_OK);
  CHECK_EQ(env.get32(0x40000), 0x11223344u);
  CHECK_EQ(env.get32(0x40004), 0x55667788u);
  CHECK_EQ(env.get32(0x40008), 0u);
  CHECK_EQ(env.get32(0x40014), 2u);
  CHECK_EQ(env.get32(0x40024), 3u);
  CHECK_EQ(env.get32(0x40030), 0xFFFFFFFFu);
  CHECK_EQ(env.get32(0x40034), 0xFFFFFFFFu);
  CHECK_EQ(env.get32(0x40040), 0x3FFF0u);   // stack pointer
  CHECK_EQ(env.get32(0x40050), 0u);
  CHECK_EQ(env.get32(0x4005C), 0u);
  CHECK_EQ(env.get32(0x40060), 0xFFFFFFFFu);
  CHECK_EQ(env.get32(0x4006C), 0xFFFFFFFFu);
  // FILL segments with a pattern value (hand built, the ELF loader only produces zero fills)
  u64 v = 0;
  CHECK_EQ(S.thread_read_ls(t, 0x4800, &v, 4), LV2_OK);
  CHECK_EQ(v, 0x01020304u);
  CHECK_EQ(S.thread_read_ls(t, 0x4801, &v, 1), LV2_OK);
  CHECK_EQ(v, 0x02u);
}

}  // namespace

int main() {
  test_elf();
  test_group_basic();
  test_exit_and_terminate();
  test_events_from_spu();
  test_receive_event_and_bind();
  test_thread_calls_ls_signal_mailbox();
  test_scheduling_and_priority();
  test_suspend_resume();
  test_bss_and_args();
  return finish("spu_test_system");
}
