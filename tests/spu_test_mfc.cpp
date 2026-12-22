// SPU channels and MFC: DMA (plain, list, small sizes, errors), tag groups, atomics (single thread and PPU-host/SPU/SPU concurrency),
// mailboxes, signal notification, events, decrementer, and an end-to-end hand assembled program.
#include <atomic>
#include <chrono>
#include <thread>

#include "spu_asm.hpp"

using namespace st;
namespace s = sa;

namespace {

struct Mem : TestMem {
  std::vector<std::pair<u64, u32>> signals;
  bool sndsig(u64 ea, u32 value) override { signals.push_back({ea, value}); return ea == 0xE0000000ull; }
  explicit Mem(size_t n = 1 << 20) : TestMem(n) {}
};

// ---- program builder ----
struct P {
  std::vector<u32> w;
  void e(u32 x) { w.push_back(x); }
  void li(u32 reg, u32 v) { e(s::ilhu(reg, static_cast<s32>(v >> 16))); e(s::iohl(reg, static_cast<s32>(v & 0xFFFF))); }
  void ch(u32 channel, u32 v) { li(30, v); e(s::wrch(channel, 30)); }
  // issues an MFC command: lsa, ea, size, tag, cmd
  void mfc(u32 lsa, u32 ea, u32 size, u32 tag, u32 cmd) {
    ch(MFC_LSA, lsa); ch(MFC_EAH, 0); ch(MFC_EAL, ea); ch(MFC_Size, size); ch(MFC_TagID, tag); ch(MFC_Cmd, cmd);
  }
  void wait_tags(u32 mask) { ch(MFC_WrTagMask, mask); ch(MFC_WrTagUpdate, 2); e(s::rdch(31, MFC_RdTagStat)); }
  u32 here() const { return static_cast<u32>(w.size()) * 4; }
};

void set_ch(Spu& c, u32 ch, u32 v) { CHECK(c.wrch(ch, v)); }
u32 get_ch(Spu& c, u32 ch) { u32 v = 0xDEADBEEF; CHECK(c.rdch(ch, v)); return v; }

void dma_cmd(Spu& c, u32 cmd, u32 lsa, u64 ea, u32 size, u32 tag) {
  set_ch(c, MFC_LSA, lsa);
  set_ch(c, MFC_EAH, static_cast<u32>(ea >> 32));
  set_ch(c, MFC_EAL, static_cast<u32>(ea));
  set_ch(c, MFC_Size, size);
  set_ch(c, MFC_TagID, tag);
  set_ch(c, MFC_Cmd, cmd);
}

void test_dma_program() {
  // GET 64 bytes, add 1 to each word with vector adds, PUT them back, report through the outbound mailbox
  Mem mem;
  for (u32 i = 0; i < 64; i++) mem.ram[0x10000 + i] = static_cast<u8>(i);
  Spu cpu(&mem);
  P p;
  p.mfc(0x1000, 0x10000, 64, 3, MFC_GET);
  p.wait_tags(1u << 3);
  p.e(s::il(20, 1));  // r20 = 1 in every word
  for (int q = 0; q < 4; q++) { p.e(s::lqa(21, 0x1000 + 16 * q)); p.e(s::a(21, 21, 20)); p.e(s::stqa(21, 0x1000 + 16 * q)); }
  p.mfc(0x1000, 0x20000, 64, 3, MFC_PUT);
  p.wait_tags(1u << 3);
  p.li(22, 0xC0DE);
  p.e(s::wrch(SPU_WrOutMbox, 22));
  p.e(s::stop(0));
  load_program(cpu, p.w);
  CHECK(cpu.run(10000) == StopReason::Stop);
  // lane order: the first word read from memory is 00 01 02 03 big-endian
  CHECK_EQ(cpu.ls_r32(0x1000), 0x00010204u);  // after +1
  for (u32 i = 0; i < 16; i++) CHECK_EQ(mem.get32(0x20000 + 4 * i), ((4 * i) << 24 | (4 * i + 1) << 16 | (4 * i + 2) << 8 | (4 * i + 3)) + 1);
  u32 v = 0;
  CHECK(cpu.pop_out_mbox(v));
  CHECK_EQ(v, 0xC0DEu);
  CHECK(!cpu.pop_out_mbox(v));
}

void test_dma_sizes_and_errors() {
  Mem mem;
  for (u32 i = 0; i < 256; i++) mem.ram[0x4000 + i] = static_cast<u8>(0x80 + i);
  {
    Spu c(&mem);
    // sizes 1, 2, 4, 8 need ea % size == 0 and the same offset inside the quadword in the local store
    dma_cmd(c, MFC_GET, 0x2001, 0x4001, 1, 0);
    dma_cmd(c, MFC_GET, 0x2012, 0x4002, 2, 0);
    dma_cmd(c, MFC_GET, 0x2024, 0x4004, 4, 0);
    dma_cmd(c, MFC_GET, 0x2038, 0x4008, 8, 0);
    dma_cmd(c, MFC_GET, 0x2100, 0x4010, 48, 0);
    CHECK_EQ(c.ls()[0x2001], 0x81);
    CHECK_EQ(c.ls_r32(0x2024), 0x84858687u);
    CHECK_EQ(c.ls()[0x2012], 0x82);
    CHECK_EQ(c.ls()[0x2013], 0x83);
    CHECK_EQ(c.ls()[0x203B], 0x8B);
    CHECK_EQ(c.ls()[0x2100 + 47], 0x80 + 0x10 + 47);
    // PUT of the same bytes elsewhere (16 KiB maximum size)
    dma_cmd(c, MFC_PUT, 0x2100, 0x8000, 48, 1);
    for (u32 i = 0; i < 48; i++) CHECK_EQ(mem.ram[0x8000 + i], static_cast<u8>(0x90 + i));
    set_ch(c, MFC_WrTagMask, 0x3);
    set_ch(c, MFC_WrTagUpdate, 0);
    CHECK_EQ(get_ch(c, MFC_RdTagStat), 0x3u);  // everything completed
  }
  struct Bad { u32 cmd, lsa; u64 ea; u32 size; const char* why; };
  const Bad bad[] = {{MFC_GET, 0x2000, 0x4004, 8, "alignment"}, {MFC_GET, 0x2004, 0x4000, 4, "lsa/ea quadword offset differ"},
                     {MFC_GET, 0x2000, 0x4008, 16, "ea not 16 aligned"}, {MFC_GET, 0x2008, 0x4000, 16, "lsa not 16 aligned"},
                     {MFC_GET, 0x2000, 0x4000, 24, "size not a multiple of 16"}, {MFC_GET, 0x2000, 0x4000, 0x4010, "over 16 KiB"},
                     {MFC_GET, 0x2000, 0x4000, 0, "size 0"}, {MFC_GET, 0x3FFF0, 0x4000, 32, "past the end of local store"},
                     {MFC_GET, 0x2000, 0x2000000, 16, "unmapped ea"}, {MFC_PUT, 0x2000, 0xFFFFFFF0ull, 16, "unmapped ea"},
                     {0x3, 0x2000, 0x4000, 16, "unknown command"}};
  for (const Bad& b : bad) {
    Spu c(&mem);
    set_ch(c, MFC_LSA, b.lsa); set_ch(c, MFC_EAH, static_cast<u32>(b.ea >> 32)); set_ch(c, MFC_EAL, static_cast<u32>(b.ea));
    set_ch(c, MFC_Size, b.size); set_ch(c, MFC_TagID, 0);
    CHECK(!c.wrch(MFC_Cmd, b.cmd));
    if (c.fault_message().empty()) std::fprintf(stderr, "no fault for %s\n", b.why);
    CHECK(!c.fault_message().empty());
  }
}

void test_list_dma() {
  Mem mem;
  for (u32 i = 0; i < 0x400; i++) mem.ram[0x30000 + i] = static_cast<u8>(i * 7 + 1);
  Spu c(&mem);
  // list of three elements in the local store at 0x2000: (stall 0, size 32, ea 0x30040) (16 @ 0x30100) (48 @ 0x30200)
  auto elem = [&](u32 at, bool stall, u32 size, u32 ea) { c.ls_w32(at, (stall ? 0x80000000u : 0) | size); c.ls_w32(at + 4, ea); };
  elem(0x2000, false, 32, 0x30040);
  elem(0x2008, false, 16, 0x30100);
  elem(0x2010, false, 48, 0x30200);
  // for list commands MFC_EAL carries the local store address of the list and MFC_EAH the high part of every element's address
  set_ch(c, MFC_LSA, 0x3000); set_ch(c, MFC_EAH, 0); set_ch(c, MFC_EAL, 0x2000); set_ch(c, MFC_Size, 24); set_ch(c, MFC_TagID, 2); set_ch(c, MFC_Cmd, MFC_GETL);
  for (u32 i = 0; i < 32; i++) CHECK_EQ(c.ls()[0x3000 + i], static_cast<u8>((0x40 + i) * 7 + 1));
  for (u32 i = 0; i < 16; i++) CHECK_EQ(c.ls()[0x3020 + i], static_cast<u8>((0x100 + i) * 7 + 1));
  for (u32 i = 0; i < 48; i++) CHECK_EQ(c.ls()[0x3030 + i], static_cast<u8>((0x200 + i) * 7 + 1));
  // elements smaller than 16 bytes take the low 4 bits of the local store address from their effective address; each element advances
  // the local store address to the next quadword
  elem(0x2100, false, 4, 0x30004);
  elem(0x2108, false, 4, 0x30008);
  set_ch(c, MFC_LSA, 0x4000); set_ch(c, MFC_EAL, 0x2100); set_ch(c, MFC_Size, 16); set_ch(c, MFC_TagID, 2); set_ch(c, MFC_Cmd, MFC_GETL);
  CHECK_EQ(c.ls()[0x4004], static_cast<u8>(4 * 7 + 1));
  CHECK_EQ(c.ls()[0x4018], static_cast<u8>(8 * 7 + 1));
  CHECK_EQ(c.ls()[0x4000], 0);
  // PUTL gathers: write the buffer to three places
  elem(0x2200, false, 16, 0x50000);
  elem(0x2208, false, 16, 0x50040);
  c.ls_wq(0x5000, Q(0x11111111, 0x22222222, 0x33333333, 0x44444444));
  c.ls_wq(0x5010, Q(0x55555555, 0x66666666, 0x77777777, 0x88888888));
  set_ch(c, MFC_LSA, 0x5000); set_ch(c, MFC_EAL, 0x2200); set_ch(c, MFC_Size, 16); set_ch(c, MFC_TagID, 4); set_ch(c, MFC_Cmd, MFC_PUTL);
  CHECK_EQ(mem.get32(0x50000), 0x11111111u);
  CHECK_EQ(mem.get32(0x5000C), 0x44444444u);
  CHECK_EQ(mem.get32(0x50040), 0x55555555u);
  CHECK_EQ(mem.get32(0x5004C), 0x88888888u);
  // stall-and-notify: the second element has the stall flag; the third is only transferred after the acknowledge
  Mem m2;
  for (u32 i = 0; i < 0x100; i++) m2.ram[0x1000 + i] = static_cast<u8>(0xA0 + i);
  Spu d(&m2);
  d.ls_w32(0x2000, 16); d.ls_w32(0x2004, 0x1000);
  d.ls_w32(0x2008, 0x80000000u | 16); d.ls_w32(0x200C, 0x1010);
  d.ls_w32(0x2010, 16); d.ls_w32(0x2014, 0x1020);
  set_ch(d, MFC_LSA, 0x3000); set_ch(d, MFC_EAH, 0); set_ch(d, MFC_EAL, 0x2000); set_ch(d, MFC_Size, 24); set_ch(d, MFC_TagID, 5); set_ch(d, MFC_Cmd, MFC_GETL);
  CHECK_EQ(d.ls()[0x3000], 0xA0);
  CHECK_EQ(d.ls()[0x3010], 0xB0);
  CHECK_EQ(d.ls()[0x3020], 0x00);  // not transferred yet
  CHECK_EQ(d.rchcnt(MFC_RdListStallStat), 1u);
  CHECK_EQ(get_ch(d, MFC_RdListStallStat), 1u << 5);
  CHECK_EQ(d.rchcnt(MFC_RdListStallStat), 0u);
  // the stalled tag is not complete
  set_ch(d, MFC_WrTagMask, 1u << 5);
  set_ch(d, MFC_WrTagUpdate, 0);
  CHECK_EQ(get_ch(d, MFC_RdTagStat), 0u);
  set_ch(d, MFC_WrListStallAck, 5);
  CHECK_EQ(d.ls()[0x3020], 0xC0);
  set_ch(d, MFC_WrTagUpdate, 0);
  CHECK_EQ(get_ch(d, MFC_RdTagStat), 1u << 5);
}

void test_tag_status() {
  Mem mem;
  Spu c(&mem);
  set_ch(c, MFC_WrTagMask, 0xF0);
  CHECK_EQ(get_ch(c, MFC_RdTagMask), 0xF0u);
  set_ch(c, MFC_WrTagUpdate, 1);  // any
  CHECK_EQ(c.rchcnt(MFC_RdTagStat), 1u);
  CHECK_EQ(get_ch(c, MFC_RdTagStat), 0xF0u);
  set_ch(c, MFC_WrTagUpdate, 2);  // all
  CHECK_EQ(get_ch(c, MFC_RdTagStat), 0xF0u);
  CHECK_EQ(c.rchcnt(MFC_RdTagStat), 0u);
  CHECK_EQ(c.rchcnt(MFC_Cmd), 16u);
}

void test_atomics_single() {
  Mem mem;
  mem.put32(0x6000, 100);
  mem.put32(0x6004, 200);
  Spu c(&mem);
  // getllar / putllc success
  dma_cmd(c, MFC_GETLLAR, 0x2000, 0x6000, 128, 0);
  CHECK_EQ(get_ch(c, MFC_RdAtomicStat), static_cast<u32>(MFC_GETLLAR_SUCCESS));
  CHECK_EQ(c.ls_r32(0x2000), 100u);
  CHECK_EQ(c.ls_r32(0x2004), 200u);
  CHECK(c.reservation_intact());
  c.ls_w32(0x2000, 101);
  set_ch(c, MFC_Cmd, MFC_PUTLLC);
  CHECK_EQ(get_ch(c, MFC_RdAtomicStat), static_cast<u32>(MFC_PUTLLC_SUCCESS));
  CHECK_EQ(mem.get32(0x6000), 101u);
  CHECK(!c.reservation_intact());
  // second putllc without a reservation fails and leaves memory alone
  c.ls_w32(0x2000, 999);
  set_ch(c, MFC_Cmd, MFC_PUTLLC);
  CHECK_EQ(get_ch(c, MFC_RdAtomicStat), static_cast<u32>(MFC_PUTLLC_FAILURE));
  CHECK_EQ(mem.get32(0x6000), 101u);
  // the line changes between getllar and putllc (as a PPU store would do): the putllc fails
  dma_cmd(c, MFC_GETLLAR, 0x2000, 0x6000, 128, 0);
  CHECK_EQ(get_ch(c, MFC_RdAtomicStat), static_cast<u32>(MFC_GETLLAR_SUCCESS));
  mem.put32(0x6004, 777);
  CHECK(!c.reservation_intact());
  c.ls_w32(0x2000, 555);
  set_ch(c, MFC_Cmd, MFC_PUTLLC);
  CHECK_EQ(get_ch(c, MFC_RdAtomicStat), static_cast<u32>(MFC_PUTLLC_FAILURE));
  CHECK_EQ(mem.get32(0x6000), 101u);
  CHECK_EQ(mem.get32(0x6004), 777u);
  // putllc to another line than the reserved one fails
  dma_cmd(c, MFC_GETLLAR, 0x2000, 0x6000, 128, 0);
  get_ch(c, MFC_RdAtomicStat);
  set_ch(c, MFC_EAL, 0x6080);
  set_ch(c, MFC_Cmd, MFC_PUTLLC);
  CHECK_EQ(get_ch(c, MFC_RdAtomicStat), static_cast<u32>(MFC_PUTLLC_FAILURE));
  // putlluc is unconditional; putqlluc has no status
  c.ls_w32(0x2000, 0x01020304);
  dma_cmd(c, MFC_PUTLLUC, 0x2000, 0x6100, 128, 0);
  CHECK_EQ(get_ch(c, MFC_RdAtomicStat), static_cast<u32>(MFC_PUTLLUC_SUCCESS));
  CHECK_EQ(mem.get32(0x6100), 0x01020304u);
  c.ls_w32(0x2000, 0x0A0B0C0D);
  dma_cmd(c, MFC_PUTQLLUC, 0x2000, 0x6100, 128, 0);
  CHECK_EQ(c.rchcnt(MFC_RdAtomicStat), 0u);
  CHECK_EQ(mem.get32(0x6100), 0x0A0B0C0Du);
  // alignment is enforced
  set_ch(c, MFC_LSA, 0x2000); set_ch(c, MFC_EAL, 0x6040); set_ch(c, MFC_Size, 128);
  CHECK(!c.wrch(MFC_Cmd, MFC_GETLLAR));
  // LLR lost event
  Spu e(&mem);
  dma_cmd(e, MFC_GETLLAR, 0x2000, 0x6000, 128, 0);
  get_ch(e, MFC_RdAtomicStat);
  set_ch(e, SPU_WrEventMask, MFC_LLR_LOST_EVENT);
  CHECK_EQ(e.rchcnt(SPU_RdEventStat), 0u);
  mem.put32(0x6010, 1);
  CHECK_EQ(e.rchcnt(SPU_RdEventStat), 1u);
  CHECK_EQ(get_ch(e, SPU_RdEventStat), static_cast<u32>(MFC_LLR_LOST_EVENT));
  set_ch(e, SPU_WrEventAck, MFC_LLR_LOST_EVENT);
  CHECK_EQ(e.rchcnt(SPU_RdEventStat), 0u);
}

// Increment of a counter in a shared line by two SPUs (getllar/putllc retry loops) and by this thread with a PPU style compare-and-swap on
// the same big-endian word.
void test_atomics_concurrent() {
  Mem mem;
  const u32 kLine = 0x7000, kIters = 3000;
  mem.put32(kLine, 0);
  auto make = [&]() {
    P p;
    // r3 = iterations in word 0 (set from the host), r4 = ea. Loop: getllar; lqa; ai; stqa; putllc; retry on failure
    p.li(2, kLine);
    p.ch(MFC_Size, 128);
    p.ch(MFC_TagID, 0);
    p.ch(MFC_LSA, 0x2000);
    p.e(s::wrch(MFC_EAL, 2));
    p.ch(MFC_EAH, 0);
    const u32 retry = p.here();
    p.ch(MFC_Cmd, MFC_GETLLAR);
    p.e(s::rdch(5, MFC_RdAtomicStat));
    p.e(s::lqa(6, 0x2000));
    p.e(s::ai(6, 6, 1));
    p.e(s::stqa(6, 0x2000));
    p.ch(MFC_Cmd, MFC_PUTLLC);
    p.e(s::rdch(5, MFC_RdAtomicStat));
    p.e(s::brnz(5, -static_cast<s32>((p.here() - retry) / 4)));  // status 1 = lost: try again
    p.e(s::ai(3, 3, -1));
    p.e(s::brnz(3, -static_cast<s32>((p.here() - retry) / 4)));
    p.e(s::stop(0));
    return p;
  };
  Spu a(&mem), b(&mem);
  const P pa = make();
  load_program(a, pa.w);
  load_program(b, pa.w);
  a.r[3] = Q(kIters);
  b.r[3] = Q(kIters);
  StopReason ra = StopReason::None, rb = StopReason::None;
  std::thread ta([&] { ra = a.run(); });
  std::thread tb([&] { rb = b.run(); });
  // PPU side: lwarx/stwcx style compare-and-swap on the 32 bit big-endian word
  std::uint32_t done = 0;
  auto* word = reinterpret_cast<std::atomic<u32>*>(mem.ram.data() + kLine);
  while (done < kIters) {
    u32 raw = word->load();
    const u32 val = be32(raw);
    if (word->compare_exchange_strong(raw, be32(val + 1))) done++;
  }
  ta.join();
  tb.join();
  CHECK(ra == StopReason::Stop);
  CHECK(rb == StopReason::Stop);
  CHECK_EQ(mem.get32(kLine), 3 * kIters);
}

void test_mailboxes() {
  Mem mem;
  Spu c(&mem);
  // inbound: four entries, the fifth is refused (or overwrites the newest with overwrite = true)
  CHECK_EQ(c.rchcnt(SPU_RdInMbox), 0u);
  for (u32 i = 1; i <= 4; i++) CHECK(c.push_in_mbox(i));
  CHECK(!c.push_in_mbox(5));
  CHECK_EQ(c.rchcnt(SPU_RdInMbox), 4u);
  CHECK(c.push_in_mbox(99, true));
  CHECK_EQ(get_ch(c, SPU_RdInMbox), 1u);
  CHECK_EQ(get_ch(c, SPU_RdInMbox), 2u);
  CHECK_EQ(get_ch(c, SPU_RdInMbox), 3u);
  CHECK_EQ(get_ch(c, SPU_RdInMbox), 99u);
  CHECK_EQ(c.rchcnt(SPU_RdInMbox), 0u);
  // outbound mailbox holds one value; a second write blocks until the PPU side reads
  CHECK_EQ(c.rchcnt(SPU_WrOutMbox), 1u);
  set_ch(c, SPU_WrOutMbox, 0x1111);
  CHECK_EQ(c.rchcnt(SPU_WrOutMbox), 0u);
  std::atomic<bool> second_done{false};
  std::thread w([&] { CHECK(c.wrch(SPU_WrOutMbox, 0x2222)); second_done = true; });
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  CHECK(!second_done.load());
  u32 v = 0;
  CHECK(c.pop_out_mbox(v));
  CHECK_EQ(v, 0x1111u);
  CHECK(c.wait_out_mbox(v, 2000000));
  CHECK_EQ(v, 0x2222u);
  w.join();
  CHECK(second_done.load());
  CHECK(!c.wait_out_mbox(v, 10000));  // time-out
  // blocking read is woken by the PPU side; request_stop() wakes it with failure
  std::atomic<u32> got{0};
  std::thread r([&] { u32 x = 0; if (c.rdch(SPU_RdInMbox, x)) got = x + 1; });
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  CHECK_EQ(got.load(), 0u);
  c.push_in_mbox(41);
  r.join();
  CHECK_EQ(got.load(), 42u);
  std::atomic<bool> read_failed{false};
  std::thread r2([&] { u32 x; read_failed = !c.rdch(SPU_RdInMbox, x); });
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  c.request_stop();
  r2.join();
  CHECK(read_failed.load());
  // outbound interrupt mailbox (no lv2 layer in this environment: kept for the PPU)
  Spu d(&mem);
  set_ch(d, SPU_WrOutIntrMbox, 0xABCD);
  CHECK(d.pop_out_intr_mbox(v));
  CHECK_EQ(v, 0xABCDu);
  CHECK(!d.pop_out_intr_mbox(v));
}

void test_signals() {
  Mem mem;
  Spu c(&mem);
  CHECK_EQ(c.rchcnt(SPU_RdSigNotify1), 0u);
  c.write_snr(0, 0x1);
  c.write_snr(0, 0x2);  // overwrite mode: the last value wins
  CHECK_EQ(c.rchcnt(SPU_RdSigNotify1), 1u);
  CHECK_EQ(get_ch(c, SPU_RdSigNotify1), 0x2u);
  CHECK_EQ(c.rchcnt(SPU_RdSigNotify1), 0u);
  c.set_snr_mode(3);  // OR mode for both
  c.write_snr(0, 0x1);
  c.write_snr(0, 0x4);
  c.write_snr(1, 0x10);
  c.write_snr(1, 0x20);
  CHECK_EQ(get_ch(c, SPU_RdSigNotify1), 0x5u);
  CHECK_EQ(get_ch(c, SPU_RdSigNotify2), 0x30u);
  // blocking read
  std::atomic<u32> got{0};
  std::thread r([&] { u32 x = 0; if (c.rdch(SPU_RdSigNotify2, x)) got = x; });
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  CHECK_EQ(got.load(), 0u);
  c.write_snr(1, 0x80);
  r.join();
  CHECK_EQ(got.load(), 0x80u);
  // MFC_SNDSIG goes to the environment (another SPU's notification register address)
  c.ls_w32(0x2000, 0xCAFEF00D);
  dma_cmd(c, MFC_SNDSIG, 0x2000, 0xE0000000ull, 4, 0);
  CHECK_EQ(mem.signals.size(), 1u);
  CHECK_EQ(mem.signals[0].second, 0xCAFEF00Du);
  Spu bad(&mem);
  bad.ls_w32(0x2000, 1);
  set_ch(bad, MFC_LSA, 0x2000); set_ch(bad, MFC_EAH, 0); set_ch(bad, MFC_EAL, 0x1234); set_ch(bad, MFC_Size, 4);
  CHECK(!bad.wrch(MFC_Cmd, MFC_SNDSIG));
}

void test_events_and_decrementer() {
  Mem mem;
  Spu c(&mem);
  // out mailbox empty and command queue free are always "available" events; in-mbox available only with data
  set_ch(c, SPU_WrEventMask, SPU_IN_MBOX_AVAILABLE_EVENT | SPU_SIGNAL_NOTIFY_1_AVAILABLE_EVENT);
  CHECK_EQ(get_ch(c, SPU_RdEventMask), static_cast<u32>(SPU_IN_MBOX_AVAILABLE_EVENT | SPU_SIGNAL_NOTIFY_1_AVAILABLE_EVENT));
  CHECK_EQ(c.rchcnt(SPU_RdEventStat), 0u);
  c.push_in_mbox(7);
  CHECK_EQ(get_ch(c, SPU_RdEventStat), static_cast<u32>(SPU_IN_MBOX_AVAILABLE_EVENT));
  c.write_snr(0, 1);
  CHECK_EQ(get_ch(c, SPU_RdEventStat), static_cast<u32>(SPU_IN_MBOX_AVAILABLE_EVENT | SPU_SIGNAL_NOTIFY_1_AVAILABLE_EVENT));
  u32 v;
  CHECK(c.rdch(SPU_RdInMbox, v));
  CHECK(c.rdch(SPU_RdSigNotify1, v));
  CHECK_EQ(c.rchcnt(SPU_RdEventStat), 0u);
  // event wait blocks until the PPU side signals
  std::atomic<u32> got{0};
  std::thread w([&] { u32 x = 0; if (c.rdch(SPU_RdEventStat, x)) got = x; });
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  CHECK_EQ(got.load(), 0u);
  c.write_snr(0, 5);
  w.join();
  CHECK_EQ(got.load(), static_cast<u32>(SPU_SIGNAL_NOTIFY_1_AVAILABLE_EVENT));
  // decrementer: counts down at 79.8 MHz and raises an event when it passes zero; the event stays until acknowledged
  Spu d(&mem);
  set_ch(d, SPU_WrEventMask, SPU_DECREMENTER_EVENT);
  set_ch(d, SPU_WrDec, 0xFFFFFFF0u);
  const u32 d0 = get_ch(d, SPU_RdDec);
  std::this_thread::sleep_for(std::chrono::milliseconds(5));
  const u32 d1 = get_ch(d, SPU_RdDec);
  CHECK(d1 < d0);
  CHECK(d0 - d1 > 100000);  // 5 ms = ~399000 ticks at 79.8 MHz; wide margin for slow hosts
  CHECK_EQ(d.rchcnt(SPU_RdEventStat), 0u);
  set_ch(d, SPU_WrDec, 20000);  // 0.25 ms
  CHECK_EQ(get_ch(d, SPU_RdEventStat), static_cast<u32>(SPU_DECREMENTER_EVENT));
  CHECK_EQ(d.rchcnt(SPU_RdEventStat), 1u);
  set_ch(d, SPU_WrEventAck, SPU_DECREMENTER_EVENT);
  CHECK_EQ(d.rchcnt(SPU_RdEventStat), 0u);
  // unknown channels are a loud fault
  Spu f(&mem);
  u32 x;
  CHECK(!f.rdch(SPU_WrOutMbox, x));
  CHECK(f.fault_message().find("28") != std::string::npos);
  Spu g(&mem);
  CHECK(!g.wrch(SPU_RdInMbox, 1));
  Spu m(&mem);
  CHECK(!m.wrch(31, 1));
}

void test_end_to_end_program() {
  // A SPU program as the PPU sees it: waits for a start value in the inbound mailbox, DMAs an input array in, computes the sum of squares with
  // multiply-add, DMAs the result record out and reports through the outbound mailbox.
  Mem mem;
  const u32 kIn = 0x18000, kOut = 0x19000;
  const s32 vals[8] = {3, -4, 5, 12, 7, -1, 0, 9};
  for (int i = 0; i < 8; i++) mem.put32(kIn + 4 * i, static_cast<u32>(vals[i]));
  Spu cpu(&mem);
  P p;
  p.e(s::rdch(10, SPU_RdInMbox));                 // r10 = ea of the array (mailbox value)
  p.e(s::wrch(MFC_EAL, 10));
  p.ch(MFC_LSA, 0x1000); p.ch(MFC_EAH, 0); p.ch(MFC_Size, 32); p.ch(MFC_TagID, 1); p.ch(MFC_Cmd, MFC_GET);
  p.wait_tags(2);
  p.e(s::lqa(11, 0x1000));
  p.e(s::lqa(12, 0x1010));
  p.e(s::il(13, 0));
  p.e(s::mpya(13, 11, 11, 13));   // r13 = a*a + 0
  p.e(s::mpya(13, 12, 12, 13));   // r13 += b*b
  // horizontal sum of the four words: rotate by 8 and 4 bytes
  p.e(s::rotqbyi(14, 13, 8));
  p.e(s::a(13, 13, 14));
  p.e(s::rotqbyi(14, 13, 4));
  p.e(s::a(13, 13, 14));
  p.e(s::stqa(13, 0x2000));
  p.e(s::rdch(10, SPU_RdInMbox));                 // r10 = ea of the result
  p.e(s::wrch(MFC_EAL, 10));
  p.ch(MFC_LSA, 0x2000); p.ch(MFC_Size, 16); p.ch(MFC_TagID, 2); p.ch(MFC_Cmd, MFC_PUT);
  p.wait_tags(4);
  p.e(s::wrch(SPU_WrOutMbox, 13));                // report the sum itself
  p.e(s::stop(0x2000));
  load_program(cpu, p.w);
  StopReason r = StopReason::None;
  std::thread t([&] { r = cpu.run(); });
  cpu.push_in_mbox(kIn);
  cpu.push_in_mbox(kOut);
  u32 sum = 0;
  CHECK(cpu.wait_out_mbox(sum, 5000000));
  t.join();
  CHECK(r == StopReason::Stop);
  CHECK_EQ(cpu.stop_code(), 0x2000u);
  CHECK_EQ(sum, 9u + 16 + 25 + 144 + 49 + 1 + 0 + 81);  // 325
  CHECK_EQ(mem.get32(kOut), 325u);
}

}  // namespace

int main() {
  test_dma_program();
  test_dma_sizes_and_errors();
  test_list_dma();
  test_tag_status();
  test_atomics_single();
  test_atomics_concurrent();
  test_mailboxes();
  test_signals();
  test_events_and_decrementer();
  test_end_to_end_program();
  return finish("spu_test_mfc");
}
