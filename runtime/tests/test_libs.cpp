// Library HLE through the HLE call path with fake guest callbacks: cellSysutil callbacks, cellGame, cellSaveData directory layout,
// cellGcmSys setup + command buffer, cellPad, cellAudio, cellSync, cellRtc, PARAM.SFO. Expected values are hand computed.
#include <atomic>
#include <fstream>
#include <vector>

#include "ps3rt/audio_ring.hpp"
#include "fixture.hpp"
#include "libs.hpp"
#include "ps3rt/sfo.hpp"

using namespace ps3rt;
namespace fs = std::filesystem;

static TestRuntime* g_t;

// ---- recorded callbacks ----
struct Rec {
  std::vector<std::vector<u64>> calls;
} g_sysutil_calls, g_dialog_calls, g_vblank_calls;

static void cb_sysutil(PPCContext& c, uint8_t*) { g_sysutil_calls.calls.push_back({c.r[3].u64, c.r[4].u64, c.r[5].u64}); }
static void cb_dialog(PPCContext& c, uint8_t*) { g_dialog_calls.calls.push_back({c.r[3].u64, c.r[4].u64}); }
static std::atomic<int> g_vblanks{0};
static void cb_vblank(PPCContext& c, uint8_t*) {
  if (c.r[3].u64 == 1) ++g_vblanks;
}

// ---- save data callbacks ----
static ea_t g_sd_name, g_sd_data, g_sd_param, g_sd_newdata;
static int g_sd_file_calls, g_sd_stat_isnew = -1;
static u32 g_sd_stat_filenum, g_sd_stat_size, g_sd_excsize;
static std::string g_sd_stat_title, g_sd_first_file;
static ea_t g_sd_load_buf;

static void sd_list_save(PPCContext& c, uint8_t*) {  // (cbResult, listGet, listSet): offer a new save "SAVE0000"
  Memory& m = g_t->mem();
  const ea_t set = static_cast<ea_t>(c.r[5].u64);
  m.w32(set, 5);              // focus position NEWDATA
  m.w32(set + 16, g_sd_newdata);
}
static void sd_list_last(PPCContext& c, uint8_t*) {  // ends the dialog at the list stage (CELL_SAVEDATA_CBRESULT_OK_LAST), as a probe does
  g_t->mem().w32(static_cast<ea_t>(c.r[3].u64), 1);
}
static void sd_list_load(PPCContext& c, uint8_t*) {  // focus the latest save
  g_t->mem().w32(static_cast<ea_t>(c.r[5].u64), 3);
}
static void sd_stat_save(PPCContext& c, uint8_t*) {
  Memory& m = g_t->mem();
  const ea_t get = static_cast<ea_t>(c.r[4].u64), set = static_cast<ea_t>(c.r[5].u64);
  g_sd_stat_isnew = static_cast<int>(m.r32(get + 4));
  m.w32(set, g_sd_param);  // setParam
}
static void sd_stat_load(PPCContext& c, uint8_t*) {
  Memory& m = g_t->mem();
  const ea_t get = static_cast<ea_t>(c.r[4].u64);
  g_sd_stat_isnew = static_cast<int>(m.r32(get + 4));
  g_sd_stat_title = m.read_cstr(get + 64, 128);  // getParam.title
  g_sd_stat_filenum = m.r32(get + 1628);
  const ea_t list = m.r32(get + 1636);
  if (g_sd_stat_filenum) {
    g_sd_stat_size = static_cast<u32>(m.r64(list + 8));
    g_sd_first_file = m.read_cstr(list + 40, 13);
  }
}
static void sd_file_save(PPCContext& c, uint8_t*) {
  Memory& m = g_t->mem();
  const ea_t result = static_cast<ea_t>(c.r[3].u64), set = static_cast<ea_t>(c.r[5].u64);
  if (g_sd_file_calls++ == 0) {
    m.w32(set, 1);           // WRITE
    m.w32(set + 8, 1);       // NORMALFILE
    m.w32(set + 28, g_sd_name);
    m.w32(set + 32, 0);      // offset
    m.w32(set + 36, 5);      // size
    m.w32(set + 40, 5);      // buffer size
    m.w32(set + 44, g_sd_data);
    m.w32(result, 0);        // OK_NEXT
  } else {
    m.w32(result, 1);        // OK_LAST
  }
}
static void sd_file_load(PPCContext& c, uint8_t*) {
  Memory& m = g_t->mem();
  const ea_t result = static_cast<ea_t>(c.r[3].u64), get = static_cast<ea_t>(c.r[4].u64), set = static_cast<ea_t>(c.r[5].u64);
  if (g_sd_file_calls++ == 0) {
    m.w32(set, 0);           // READ
    m.w32(set + 8, 1);
    m.w32(set + 28, g_sd_name);
    m.w32(set + 36, 5);
    m.w32(set + 40, 8);
    m.w32(set + 44, g_sd_load_buf);
    m.w32(result, 0);
  } else {
    g_sd_excsize = m.r32(get);
    m.w32(result, 1);
  }
}

// The window's audio buffer: nothing plays before the cushion is there, running dry is counted and waits for the cushion again, and
// the latency bound drops what exceeds it.
static void test_audio_ring() {
  AudioRing r(4, 8);
  const auto block = [](float first, u32 frames) {
    std::vector<float> v;
    for (u32 i = 0; i < frames; ++i) { v.push_back(first + static_cast<float>(i)); v.push_back(-(first + static_cast<float>(i))); }
    return v;
  };
  std::vector<float> out(6, 9.0f);
  r.push(block(1, 2).data(), 2);
  r.pull(out.data(), 3);
  CHECK(out == (std::vector<float>{0, 0, 0, 0, 0, 0}));  // below the cushion: silence, not a gap
  CHECK(r.stats().gaps == 0);
  r.push(block(3, 2).data(), 2);
  r.pull(out.data(), 3);
  CHECK(out == (std::vector<float>{1, -1, 2, -2, 3, -3}));
  r.pull(out.data(), 3);
  CHECK(out == (std::vector<float>{4, -4, 0, 0, 0, 0}));
  CHECK(r.stats().gaps == 1 && r.stats().missing == 2);
  r.push(block(5, 2).data(), 2);
  r.pull(out.data(), 3);
  CHECK(out == (std::vector<float>{0, 0, 0, 0, 0, 0}));  // collecting the cushion again
  r.push(block(7, 8).data(), 8);  // 2 held: room for 6 (and the write wraps)
  CHECK(r.stats().dropped == 2);
  out.assign(16, 9.0f);
  r.pull(out.data(), 8);
  CHECK(out == (std::vector<float>{5, -5, 6, -6, 7, -7, 8, -8, 9, -9, 10, -10, 11, -11, 12, -12}));
  CHECK(r.stats().gaps == 1);
}

int main() {
  test_audio_ring();
  TestRuntime t("libs");
  g_t = &t;
  Memory& m = t.mem();
  auto x = t.make_ctx();
  PPCContext& c = *x.c;

  // ---- PARAM.SFO round trip ----
  {
    Sfo s;
    s.set_string("TITLE", "Tales of Test", 128);
    s.set_string("TITLE_ID", "BLUS00000", 16);
    s.set_int("PARENTAL_LEVEL", 5);
    const auto bytes = s.serialize();
    // header: "\0PSF", version 1.1, three entries
    CHECK(bytes[0] == 0 && bytes[1] == 'P' && bytes[2] == 'S' && bytes[3] == 'F');
    CHECK_EQ(bytes[8] | (bytes[9] << 8), 20 + 16 * 3);  // key table right after the three 16 byte index entries
    Sfo r;
    CHECK(r.parse(bytes));
    CHECK(r.get_string("TITLE") == "Tales of Test");
    CHECK(r.get_string("TITLE_ID") == "BLUS00000");
    CHECK_EQ(r.get_int("PARENTAL_LEVEL"), 5u);
    CHECK(!r.parse({0, 1, 2}));
  }

  // ---- cellSysutil callbacks, parameters, video, message dialog ----
  {
    const ea_t cb = t.func(cb_sysutil);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellSysutilRegisterCallback", 0, cb, 0x5150)), 0u);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellSysutilRegisterCallback", 4, cb, 0)), 0x8002b102u);  // slot out of range
    sysutil_post_event(*t.rt, SYSUTIL_REQUEST_EXITGAME, 0);
    CHECK(g_sysutil_calls.calls.empty());  // delivered only from cellSysutilCheckCallback, on the calling guest thread
    t.hle(x, "cellSysutilCheckCallback");
    CHECK_EQ(g_sysutil_calls.calls.size(), 1u);
    CHECK(g_sysutil_calls.calls[0] == (std::vector<u64>{0x0101, 0, 0x5150}));
    t.hle(x, "cellSysutilCheckCallback");
    CHECK_EQ(g_sysutil_calls.calls.size(), 1u);  // consumed
    t.hle(x, "cellSysutilUnregisterCallback", 0);
    sysutil_post_event(*t.rt, SYSUTIL_DRAWING_BEGIN, 0);
    t.hle(x, "cellSysutilCheckCallback");
    CHECK_EQ(g_sysutil_calls.calls.size(), 1u);  // no callback registered any more

    const ea_t v = t.alloc(4);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellSysutilGetSystemParamInt", 0x0111, v)), 0u);
    CHECK_EQ(m.r32(v), 1u);  // English (US)
    t.hle(x, "cellSysutilGetSystemParamInt", 0x0112, v);
    CHECK_EQ(m.r32(v), 1u);  // enter = cross
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellSysutilGetSystemParamInt", 0x9999, v)), 0x8002b102u);
    // license area follows the region letter of the title id: BLJS J, BLUS A, BLES E, NPEB E, BCAS/NPHB Asia, BLKS Korea
    const std::pair<const char*, u32> areas[] = {{"BLJS00001", 0}, {"NPJB00420", 0}, {"BLUS31172", 1}, {"BLES01864", 2}, {"NPEB01389", 2}, {"BCAS20001", 3}, {"NPHB00001", 3}, {"BLKS20001", 4}, {"", 0}};
    for (const auto& ar : areas) {
      t.rt->set_title_id(ar.first);
      t.hle(x, "cellSysutilGetSystemParamInt", 0x0122, v);
      CHECK_EQ(m.r32(v), ar.second);
    }
    // language and enter button: a J title id boots as a Japanese console does (Japanese, circle confirms); anything else English, cross; options win
    t.rt->set_title_id("BLJS10231");
    t.hle(x, "cellSysutilGetSystemParamInt", 0x0111, v);
    CHECK_EQ(m.r32(v), 0u);
    t.hle(x, "cellSysutilGetSystemParamInt", 0x0112, v);
    CHECK_EQ(m.r32(v), 0u);
    t.rt->cfg.language = 1;
    t.rt->cfg.enter_button = 1;
    t.hle(x, "cellSysutilGetSystemParamInt", 0x0111, v);
    CHECK_EQ(m.r32(v), 1u);
    t.hle(x, "cellSysutilGetSystemParamInt", 0x0112, v);
    CHECK_EQ(m.r32(v), 1u);
    t.rt->cfg.language = -1;
    t.rt->cfg.enter_button = -1;
    t.rt->set_title_id("BLES01864");
    t.hle(x, "cellSysutilGetSystemParamInt", 0x0111, v);
    CHECK_EQ(m.r32(v), 1u);
    t.hle(x, "cellSysutilGetSystemParamInt", 0x0112, v);
    CHECK_EQ(m.r32(v), 1u);
    t.rt->set_title_id("");
    const ea_t nick = t.alloc(0x80);
    t.hle(x, "cellSysutilGetSystemParamString", 0x0113, nick, 0x80);
    CHECK(m.read_cstr(nick) == "ps3rt");

    // video out: default 720, configure 1080, resolution table
    const ea_t st = t.alloc(16), res = t.alloc(4), cfg = t.alloc(16);
    t.hle(x, "cellVideoOutGetState", 0, 0, st);
    CHECK_EQ(m.r8(st + 8), 2);  // 720 resolutionId
    m.fill(cfg, 0, 16);
    m.w8(cfg, 1);               // 1080
    m.w8(cfg + 2, 2);
    m.w32(cfg + 12, 1920 * 4);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellVideoOutConfigure", 0, cfg, 0, 0)), 0u);
    t.hle(x, "cellVideoOutGetState", 0, 0, st);
    CHECK_EQ(m.r8(st + 8), 1);
    t.hle(x, "cellVideoOutGetResolution", 1, res);
    CHECK_EQ(m.r16(res), 1920);
    CHECK_EQ(m.r16(res + 2), 1080);
    t.hle(x, "cellVideoOutGetResolution", 2, res);
    CHECK_EQ(m.r16(res), 1280);
    CHECK_EQ(m.r16(res + 2), 720);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellVideoOutGetResolution", 3, res)), 0x8002b222u);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellVideoOutGetState", 1, 0, st)), 0x8002b225u);  // no secondary output

    // message dialog: YES/NO is answered YES (1) through the callback queue
    const ea_t dcb = t.func(cb_dialog);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellMsgDialogOpen2", 0x10 /* YESNO */, t.str("Really?"), dcb, 0x77, 0)), 0u);
    CHECK(g_dialog_calls.calls.empty());
    t.hle(x, "cellSysutilCheckCallback");
    CHECK_EQ(g_dialog_calls.calls.size(), 1u);
    CHECK(g_dialog_calls.calls[0] == (std::vector<u64>{1, 0x77}));

    // a progress dialog (type 0x1000: no button, one bar) reports to its callback only when the game closes it: the install thread of a game
    // waits for that report; Abort reports CELL_MSGDIALOG_BUTTON_ESCAPE (3)
    g_dialog_calls.calls.clear();
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellMsgDialogOpen2", 0x1000, t.str("Installing"), dcb, 0x55, 0)), 0u);
    t.hle(x, "cellMsgDialogProgressBarInc", 0, 50);
    t.hle(x, "cellSysutilCheckCallback");
    CHECK(g_dialog_calls.calls.empty());  // still open
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellMsgDialogClose", 0)), 0u);
    t.hle(x, "cellSysutilCheckCallback");
    CHECK_EQ(g_dialog_calls.calls.size(), 1u);
    CHECK(g_dialog_calls.calls[0] == (std::vector<u64>{0xFFFFFFFFFFFFFFFFull, 0x55}));
    t.hle(x, "cellMsgDialogClose", 0);  // closing twice reports once
    t.hle(x, "cellSysutilCheckCallback");
    CHECK_EQ(g_dialog_calls.calls.size(), 1u);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellMsgDialogOpen2", 0x1000, t.str("Installing"), dcb, 0x56, 0)), 0u);
    t.hle(x, "cellMsgDialogAbort");
    t.hle(x, "cellSysutilCheckCallback");
    CHECK_EQ(g_dialog_calls.calls.size(), 2u);
    CHECK(g_dialog_calls.calls[1] == (std::vector<u64>{3, 0x56}));
  }

  // ---- cellGame ----
  {
    Sfo s;
    s.set_string("TITLE", "Tales Test", 128);
    s.set_string("TITLE_ID", "BLUS31172", 16);
    s.set_string("TITLE_01", "English Title", 128);
    s.set_int("PARENTAL_LEVEL", 3);
    const auto bytes = s.serialize();
    {
      std::ofstream f(t.root / "bdvd" / "PS3_GAME" / "PARAM.SFO", std::ios::binary);
      f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    const ea_t type = t.alloc(4), attr = t.alloc(4), size = t.alloc(12), ci = t.alloc(128), us = t.alloc(128);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellGameBootCheck", type, attr, size, 0)), 0u);
    CHECK_EQ(m.r32(type), 1u);                     // CELL_GAME_GAMETYPE_DISC
    CHECK_EQ(m.r32(attr), 0u);
    CHECK_EQ(m.r32(size + 4), 0xFFFFFFFFu);        // sizeKB not calculated
    CHECK_EQ(m.r32(size + 8), 4u);                 // sysSizeKB
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellGameBootCheck", 0, attr, size, 0)), 0x8002cb07u);  // null type = parameter error
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellGameContentPermit", ci, us)), 0u);
    CHECK(m.read_cstr(ci) == "/dev_bdvd/PS3_GAME");
    CHECK(m.read_cstr(us) == "/dev_bdvd/PS3_GAME/USRDIR");
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellGameContentPermit", ci, us)), 0x8002cb22u);  // not in a check any more
    // parameters of the content checked last
    t.hle(x, "cellGameBootCheck", type, attr, 0, 0);
    const ea_t out = t.alloc(64), iv = t.alloc(4);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellGameGetParamString", 100, out, 64)), 0u);
    CHECK(m.read_cstr(out) == "BLUS31172");
    t.hle(x, "cellGameGetParamString", 0, out, 64);  // current language (1 = English US): TITLE_01
    CHECK(m.read_cstr(out) == "English Title");
    t.hle(x, "cellGameGetParamInt", 102, iv);
    CHECK_EQ(m.r32(iv), 3u);
    // game data: DataCheck of a missing directory reports "none", then create + permit
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellGameDataCheck", 3, t.str("TESTDATA"), size)), 2u);  // CELL_GAME_RET_NONE
    const ea_t init = t.alloc(0x100);
    m.fill(init, 0, 0x100);
    m.write(init, "My Data", 7);
    m.write(init + 128, "BLUS31172", 9);
    m.write(init + 140, "01.00", 5);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellGameCreateGameData", init, ci, us)), 0u);
    CHECK(m.read_cstr(us) == "/dev_hdd0/game/TESTDATA/USRDIR");
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellGameContentPermit", ci, us)), 0u);
    CHECK(fs::is_directory(t.root / "user" / "hdd0" / "game" / "TESTDATA" / "USRDIR"));
    Sfo made;
    std::ifstream f(t.root / "user" / "hdd0" / "game" / "TESTDATA" / "PARAM.SFO", std::ios::binary);
    std::vector<u8> d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    CHECK(made.parse(d));
    CHECK(made.get_string("TITLE") == "My Data");
    CHECK(made.get_string("CATEGORY") == "GD");
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellGameDataCheck", 3, t.str("TESTDATA"), size)), 0u);  // exists now
    t.hle(x, "cellGameContentPermit", ci, us);
  }

  // ---- cellSaveData: directory layout, PARAM.SFO, round trip ----
  {
    g_sd_name = t.str("SAVE.DAT");
    g_sd_data = t.str("hello");
    g_sd_load_buf = t.alloc(16);
    g_sd_param = t.alloc(1552);
    m.fill(g_sd_param, 0, 1552);
    m.write(g_sd_param, "My Save", 7);
    m.write(g_sd_param + 128, "chapter 1", 9);
    m.write(g_sd_param + 256, "details", 7);
    m.write(g_sd_param + 1288, "LP", 2);
    const ea_t icon = t.alloc(32), nd = t.alloc(16);
    m.fill(icon, 0, 32);
    g_sd_newdata = nd;
    m.w32(nd, 0);
    m.w32(nd + 4, t.str("SAVE0000"));
    m.w32(nd + 8, icon);
    const ea_t set_list = t.alloc(16), set_buf = t.alloc(40), sbuf = t.alloc(0x1000);
    m.fill(set_list, 0, 16);
    m.w32(set_list + 8, t.str("SAVE"));  // dirNamePrefix
    m.fill(set_buf, 0, 40);
    m.w32(set_buf, 8);       // dirListMax
    m.w32(set_buf + 4, 8);   // fileListMax
    m.w32(set_buf + 32, 0x1000);
    m.w32(set_buf + 36, sbuf);
    g_sd_file_calls = 0;
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellSaveDataListSave2", 0, set_list, set_buf, t.func(sd_list_save), t.func(sd_stat_save), t.func(sd_file_save), 0, 0)), 0u);
    CHECK_EQ(g_sd_stat_isnew, 1);   // the stat callback saw new data
    CHECK_EQ(g_sd_file_calls, 2);   // one WRITE then OK_LAST
    const fs::path dir = t.root / "user" / "hdd0" / "home" / "00000001" / "savedata" / "SAVE0000";
    CHECK(fs::is_directory(dir));
    CHECK_EQ(fs::file_size(dir / "SAVE.DAT"), 5u);
    {
      std::ifstream f(dir / "SAVE.DAT");
      std::string s;
      f >> s;
      CHECK(s == "hello");
    }
    Sfo sfo;
    {
      std::ifstream f(dir / "PARAM.SFO", std::ios::binary);
      std::vector<u8> d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
      CHECK(sfo.parse(d));
    }
    CHECK(sfo.get_string("TITLE") == "My Save");
    CHECK(sfo.get_string("SUB_TITLE") == "chapter 1");
    CHECK(sfo.get_string("DETAIL") == "details");
    CHECK(sfo.get_string("SAVEDATA_DIRECTORY") == "SAVE0000");
    CHECK(sfo.get_string("SAVEDATA_LIST_PARAM") == "LP");

    // load it back
    g_sd_file_calls = 0;
    g_sd_stat_isnew = -1;
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellSaveDataListLoad2", 0, set_list, set_buf, t.func(sd_list_load), t.func(sd_stat_load), t.func(sd_file_load), 0, 0)), 0u);
    CHECK_EQ(g_sd_stat_isnew, 0);
    CHECK(g_sd_stat_title == "My Save");
    CHECK_EQ(g_sd_stat_filenum, 1u);
    CHECK_EQ(g_sd_stat_size, 5u);
    CHECK(g_sd_first_file == "SAVE.DAT");
    CHECK(m.read_cstr(g_sd_load_buf, 5) == "hello");
    CHECK_EQ(g_sd_excsize, 5u);
    // loading with a prefix that matches nothing: no data
    m.w32(set_list + 8, t.str("NOPE"));
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellSaveDataListLoad2", 0, set_list, set_buf, t.func(sd_list_load), t.func(sd_stat_load), t.func(sd_file_load), 0, 0)), 0x8002b40bu);
    // a probe that ends the dialog at the list stage (OK_LAST) gets CELL_OK even though nothing matches, as in RPCS3
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellSaveDataListLoad2", 0, set_list, set_buf, t.func(sd_list_last), t.func(sd_stat_load), t.func(sd_file_load), 0, 0)), 0u);
    // PARAM.SFO carries the fields a console writes
    CHECK(sfo.get_string("CATEGORY") == "SD");
    CHECK(sfo.get_string("ACCOUNT_ID") == "0000000000000000");
    CHECK(sfo.get_string("TITLE_ID").empty());
    // cellSaveDataDelete2 removes the title's newest save (directories starting with the title id) and reports CELL_CANCEL
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellSaveDataDelete2", 0)), 1u);
    CHECK(fs::is_directory(dir));  // the test title id does not prefix SAVE0000
    t.rt->set_title_id("SAVE");
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellSaveDataDelete2", 0)), 1u);
    CHECK(!fs::exists(dir));
  }

  // ---- cellPad ----
  {
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellPadInit", 7)), 0u);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellPadInit", 7)), 0x80121103u);  // already initialised
    PadState ps;
    ps.digital1 = 0x18;  // START | UP
    ps.digital2 = 0x40;  // CROSS
    ps.left_x = 200;
    ps.right_y = 10;
    frontend_set_pad(*t.rt, 0, ps);
    const ea_t d = t.alloc(132);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellPadGetData", 0, d)), 0u);
    CHECK_EQ(m.r32(d), 8u);
    CHECK_EQ(m.r16(d + 4 + 2 * 2), 0x18);  // button[2] = digital 1
    CHECK_EQ(m.r16(d + 4 + 3 * 2), 0x40);  // button[3] = digital 2
    CHECK_EQ(m.r16(d + 4 + 5 * 2), 10);    // right Y
    CHECK_EQ(m.r16(d + 4 + 6 * 2), 200);   // left X
    CHECK_EQ(m.r16(d + 4 + 7 * 2), 128);   // left Y centred
    const ea_t info = t.alloc(124);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellPadGetInfo2", info)), 0u);
    CHECK_EQ(m.r32(info), 7u);        // max_connect
    CHECK_EQ(m.r32(info + 4), 1u);    // one pad connected (port 0)
    CHECK_EQ(m.r32(info + 12), 1u);   // port_status[0] = CONNECTED
    CHECK_EQ(m.r32(info + 16), 0u);
    // Scripted input (ps3-run --press/--stick) is applied on top of the front end state; pressure mode lengthens the data to 20 words
    {
      Config::PadScriptEvent press;
      press.digital2 = 0x20;  // CIRCLE
      press.start = 0;
      press.hold = 1e9;
      Config::PadScriptEvent stick;
      stick.stick = true;
      stick.lx = 0;
      stick.ly = 255;
      stick.start = 0;
      stick.hold = 1e9;
      Config::PadScriptEvent later;  // not active yet
      later.digital1 = 0x01;
      later.start = 1e8;
      later.hold = 1.0;
      t.rt->cfg.pad_script = {press, stick, later};
      t.hle(x, "cellPadGetData", 0, d);
      CHECK_EQ(m.r16(d + 4 + 3 * 2), 0x60);  // CROSS from the front end | CIRCLE from the script
      CHECK_EQ(m.r16(d + 4 + 2 * 2), 0x18);  // the later SELECT is not active
      CHECK_EQ(m.r16(d + 4 + 6 * 2), 0);     // scripted stick overrides the front end's left X
      CHECK_EQ(m.r16(d + 4 + 7 * 2), 255);
      CHECK_EQ(m.r32(d), 8u);
      CHECK_EQ(static_cast<u32>(t.hle(x, "cellPadSetPortSetting", 0, 1)), 0u);  // pressure on
      t.hle(x, "cellPadGetData", 0, d);
      CHECK_EQ(m.r32(d), 20u);
      CHECK_EQ(m.r16(d + 4 + (8 + 5) * 2), 0xFF);  // CIRCLE pressure
      CHECK_EQ(m.r16(d + 4 + (8 + 6) * 2), 0xFF);  // CROSS pressure
      CHECK_EQ(m.r16(d + 4 + (8 + 4) * 2), 0);     // TRIANGLE released
      t.rt->cfg.pad_script.clear();
      t.hle(x, "cellPadSetPortSetting", 0, 0);
    }
    {
      const ea_t act = t.alloc(8);
      m.w8(act, 1);
      m.w8(act + 1, 200);
      CHECK_EQ(static_cast<u32>(t.hle(x, "cellPadSetActDirect", 0, act)), 0u);
      CHECK(frontend_get_rumble(*t.rt, 0) == (PadRumble{1, 200}));
      CHECK(frontend_get_rumble(*t.rt, 1) == PadRumble{});
      CHECK_EQ(static_cast<u32>(t.hle(x, "cellPadSetActDirect", 7, act)), 0x80121102u);
      CHECK_EQ(static_cast<u32>(t.hle(x, "cellPadSetActDirect", 0, 0)), 0x80121102u);
    }
    PadState gone;
    gone.connected = false;
    frontend_set_pad(*t.rt, 0, gone);
    t.hle(x, "cellPadGetData", 0, d);
    CHECK_EQ(m.r32(d), 0u);  // len 0: no data
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellPadGetData", 7, d)), 0x80121102u);
    t.hle(x, "cellPadEnd");
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellPadEnd")), 0x80121104u);
  }

  // ---- cellAudio: port, read index advances, AddData is mixed once ----
  {
    std::mutex sm;
    std::vector<std::vector<float>> blocks;
    frontend_set_audio_sink(*t.rt, [&](const float* s, u32 n) {
      std::lock_guard<std::mutex> lk(sm);
      blocks.emplace_back(s, s + n * 2);
    });
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAudioInit")), 0u);
    const ea_t param = t.alloc(32), port = t.alloc(4), cfg = t.alloc(32);
    m.fill(param, 0, 32);
    m.w64(param, 2);        // channels
    m.w64(param + 8, 8);    // blocks
    m.w32(param + 24, 0x3F800000);  // level 1.0
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAudioPortOpen", param, port)), 0u);
    CHECK_EQ(m.r32(port), 0u);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAudioGetPortConfig", 0, cfg)), 0u);
    CHECK_EQ(m.r32(cfg + 4), 1u);               // READY
    CHECK_EQ(m.r64(cfg + 8), 2ull);
    CHECK_EQ(m.r64(cfg + 16), 8ull);
    CHECK_EQ(m.r32(cfg + 24), 2u * 8 * 256 * 4);  // port size in bytes
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAudioPortStop", 0)), 0x80310708u);  // not running yet
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAudioPortStart", 0)), 0u);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAudioPortStart", 0)), 0x80310706u);
    // 512 floats of 0.25
    const ea_t src = t.alloc(512 * 4);
    for (int i = 0; i < 512; ++i) m.w32(src + 4 * i, 0x3E800000);
    c.f[1].f64 = 1.0;
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAudioAddData", 0, src, 256)), 0u);
    for (int i = 0; i < 400; ++i) {  // wait for >= 8 blocks (5.33 ms each), at most 2 s on a loaded machine
      {
        std::lock_guard<std::mutex> lk(sm);
        if (blocks.size() >= 8) break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    const u64 ri = m.r64(m.r32(cfg));  // read index
    CHECK(ri < 8);
    t.hle(x, "cellAudioGetPortConfig", 0, cfg);
    int quarter = 0, silent = 0;
    {
      std::lock_guard<std::mutex> lk(sm);
      CHECK(blocks.size() >= 8);
      for (auto& b : blocks) {
        bool all_q = true, all_0 = true;
        for (float v : b) {
          all_q &= v == 0.25f;
          all_0 &= v == 0.0f;
        }
        quarter += all_q;
        silent += all_0;
      }
      CHECK_EQ(quarter, 1);                       // the added block was played exactly once
      CHECK_EQ(static_cast<size_t>(quarter + silent), blocks.size());  // and nothing else was non-silent
    }
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAudioPortStop", 0)), 0u);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAudioPortClose", 0)), 0u);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAudioQuit")), 0u);
  }

  // ---- cellSync ----
  {
    const ea_t mtx = t.alloc(4);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellSyncMutexInitialize", mtx)), 0u);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellSyncMutexInitialize", mtx + 1)), 0x80410110u);  // alignment
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellSyncMutexTryLock", mtx)), 0u);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellSyncMutexTryLock", mtx)), 0x8041010Au);  // busy
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellSyncMutexUnlock", mtx)), 0u);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellSyncMutexTryLock", mtx)), 0u);
    t.hle(x, "cellSyncMutexUnlock", mtx);
    const ea_t q = t.alloc(32), buf = t.alloc(64), e1 = t.alloc(16), e2 = t.alloc(16), out = t.alloc(16);
    m.w32(e1, 0x11111111);
    m.w32(e2, 0x22222222);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellSyncQueueInitialize", q, buf, 16, 2)), 0u);  // two entries of 16 bytes
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellSyncQueueInitialize", q, buf, 10, 2)), 0x80410102u);  // size not a multiple of 16
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellSyncQueuePush", q, e1)), 0u);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellSyncQueueTryPush", q, e2)), 0u);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellSyncQueueTryPush", q, e2)), 0x8041010Au);  // full
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellSyncQueueSize", q)), 2u);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellSyncQueuePop", q, out)), 0u);
    CHECK_EQ(m.r32(out), 0x11111111u);  // FIFO
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellSyncQueuePop", q, out)), 0u);
    CHECK_EQ(m.r32(out), 0x22222222u);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellSyncQueueTryPop", q, out)), 0x8041010Au);
  }

  // ---- cellSpurs event flag direction: the PPU sets PPU2SPU/ANY2ANY flags, waits on SPU2PPU/ANY2ANY flags ----
  {
    const ea_t raw = t.alloc(512), ef = (raw + 127) & ~127u;
    const u32 dirs[4] = {0, 1, 2, 3};   // SPU2SPU SPU2PPU PPU2SPU ANY2ANY
    const bool can_set[4] = {false, false, true, true};
    for (int d = 0; d < 4; d++) {
      CHECK_EQ(static_cast<u32>(t.hle(x, "_cellSpursEventFlagInitialize", 0x1000, 0, ef, 0, dirs[d])), 0u);
      CHECK_EQ(static_cast<u32>(t.hle(x, "cellSpursEventFlagSet", ef, 1)), can_set[d] ? 0u : 0x80410909u);
    }
  }

  // ---- cellSpursEventFlagSet records the events a waiting SPU task receives under the slot's own index (wait slot bit 0 <-> index 15) ----
  {
    const ea_t raw = t.alloc(512), ef = (raw + 127) & ~127u;
    CHECK_EQ(static_cast<u32>(t.hle(x, "_cellSpursEventFlagInitialize", 0x1000, 0, ef, 0, 3)), 0u);   // ANY2ANY, clear mode AUTO
    m.w16(ef + 8, 1);                 // usedSlots: slot bit 0
    m.w16(ef + 16 + 2 * 15, 0xFFFF);  // waitMask[15] (bit 0 <-> index 15), mode OR (waitMode bit 0 = 0)
    t.hle(x, "cellSpursEventFlagSet", ef, 0x0001);                        // the waiting task's taskset is unknown here: the call may report that
    CHECK_EQ(m.r16(ef + 48 + 2 * 15), 1);                                 // pendingEvents[15] = relevant events
    CHECK_EQ(m.r16(ef + 48 + 2 * 0), 0);
  }

  // ---- CellSpursQueue (layout as the SPU side queue code reads it): PPU push, counters, full queue, direction ----
  {
    const ea_t raw = t.alloc(512), q = (raw + 127) & ~127u, buf = t.alloc(64), e = t.alloc(16);
    const ea_t ts = (t.alloc(256) + 127) & ~127u;
    CHECK_EQ(static_cast<u32>(t.hle(x, "_cellSpursQueueInitialize", 0, ts, q, buf, 16, 2, 2)), 0u);   // 16 byte entries, depth 2, PPU2SPU
    CHECK_EQ(m.r32(q + 8), 16u);
    CHECK_EQ(m.r32(q + 12), 2u);
    CHECK_EQ(m.r64(q + 0x10), static_cast<u64>(buf));
    CHECK_EQ(m.r32(q + 0x18), 0xFFFFFFFFu);   // no event queue attached
    CHECK_EQ(m.r32(q + 0x1C), 2u);
    CHECK_EQ(m.r64(q + 0x60), static_cast<u64>(ts));   // taskset to signal
    for (u32 i = 0; i < 4; i++) m.w32(e + 4 * i, 0xA0 + i);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellSpursQueuePushBody", q, e, 0)), 0u);
    for (u32 i = 0; i < 4; i++) m.w32(e + 4 * i, 0xB0 + i);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellSpursQueuePushBody", q, e, 1)), 0u);
    CHECK_EQ(m.r32(q + 4), 2u);               // push counter
    CHECK_EQ(m.r32(q), 0u);                   // nothing popped
    CHECK_EQ(m.r32(buf), 0xA0u);              // entry 0 in slot 0
    CHECK_EQ(m.r32(buf + 16 + 12), 0xB3u);    // entry 1 in slot 1
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellSpursQueuePushBody", q, e, 0)), 0x80410901u);   // full, not blocking: AGAIN
    m.w32(q, ~0u);                            // an SPU pop of entry 0 is in progress: its slot is still occupied
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellSpursQueuePushBody", q, e, 0)), 0x80410901u);
    m.w32(q, 1);                              // pop completed: one slot free, the third entry goes to slot 0 (counter 2 mod depth 2)
    for (u32 i = 0; i < 4; i++) m.w32(e + 4 * i, 0xC0 + i);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellSpursQueuePushBody", q, e, 0)), 0u);
    CHECK_EQ(m.r32(buf), 0xC0u);
    CHECK_EQ(m.r32(q + 4), 3u);
    m.w32(q + 0x1C, 1);                       // SPU2PPU: the PPU may not push
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellSpursQueuePushBody", q, e, 0)), 0x80410909u);
    CHECK_EQ(static_cast<u32>(t.hle(x, "_cellSpursQueueInitialize", 0, ts, q, buf, 10, 2, 2)), 0x80410902u);   // size not a multiple of 16
  }

  // ---- cellRtc: 2000-01-01 00:00:00 is tick 63082281600000000 (730119 days since 0001-01-01) ----
  {
    const ea_t dt = t.alloc(16), tick = t.alloc(8), dt2 = t.alloc(16);
    m.w16(dt, 2000); m.w16(dt + 2, 1); m.w16(dt + 4, 1);
    m.w16(dt + 6, 0); m.w16(dt + 8, 0); m.w16(dt + 10, 0); m.w32(dt + 12, 0);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellRtcGetTick", dt, tick)), 0u);
    CHECK_EQ(m.r64(tick), 63082281600000000ull);
    m.w64(tick, 63082281600000000ull + 86400ull * 1000000 * 59 + 3723ull * 1000000 + 456);  // Feb 29 2000 (leap year) 01:02:03.000456
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellRtcSetTick", dt2, tick)), 0u);
    CHECK_EQ(m.r16(dt2), 2000);
    CHECK_EQ(m.r16(dt2 + 2), 3 - 1);  // 59 days after Jan 1 = Feb 29
    CHECK_EQ(m.r16(dt2 + 4), 29);
    CHECK_EQ(m.r16(dt2 + 6), 1);
    CHECK_EQ(m.r16(dt2 + 8), 2);
    CHECK_EQ(m.r16(dt2 + 10), 3);
    CHECK_EQ(m.r32(dt2 + 12), 456u);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellRtcGetDayOfWeek", 2000, 1, 1)), 6u);  // Saturday
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellRtcGetDayOfWeek", 1970, 1, 1)), 4u);  // Thursday
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellRtcGetDayOfWeek", 2024, 2, 29)), 4u);
    m.w16(dt + 2, 13);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellRtcCheckValid", dt)), 0x80010622u);  // month 13
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellRtcIsLeapYear", 1900)), 0u);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellRtcIsLeapYear", 2000)), 1u);
  }

  // ---- cellGcmSys with the bring-up GPU ----
  {
    t.rt->gpu.reset(new NullGpu);
    const ea_t io = t.rt->kernel.user_mem.alloc(0x400000, 0x100000);
    t.rt->mem.map(io, 0x400000);
    const ea_t ctxp = t.alloc(4), cmp = t.func(cb_vblank);
    CHECK_EQ(static_cast<u32>(t.hle(x, "_cellGcmInitBody", ctxp, 0x10000, 0x200000, io)), 0u);
    const ea_t gctx = m.r32(ctxp);
    CHECK_EQ(m.r32(gctx), io + 0x1000);        // begin: 4 KiB reserved at the start
    CHECK_EQ(m.r32(gctx + 4), io + 0x8000 - 4);  // end: one 32 KiB segment, last word kept for the jump
    CHECK_EQ(m.r32(gctx + 8), io + 0x1000);    // current
    const ea_t ctrl = static_cast<ea_t>(t.hle(x, "cellGcmGetControlRegister"));
    CHECK_EQ(m.r32(ctrl), 0x1000u);            // put
    CHECK_EQ(m.r32(ctrl + 4), 0x1000u);        // get
    const ea_t off = t.alloc(4);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellGcmAddressToOffset", io + 0x1234, off)), 0u);
    CHECK_EQ(m.r32(off), 0x1234u);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellGcmAddressToOffset", map::kRsxLocal + 0x5000, off)), 0u);
    CHECK_EQ(m.r32(off), 0x5000u);             // local memory: offset from the aperture
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellGcmAddressToOffset", 0x00100000, off)), 0x802100ffu);  // not mapped
    // map more main memory: placed after the initial 2 MiB io window
    const ea_t more = t.rt->kernel.user_mem.alloc(0x100000, 0x100000);
    t.rt->mem.map(more, 0x100000);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellGcmMapMainMemory", more, 0x100000, off)), 0u);
    CHECK_EQ(m.r32(off), 0x200000u);
    t.hle(x, "cellGcmAddressToOffset", more + 0x10, off);
    CHECK_EQ(m.r32(off), 0x200010u);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellGcmUnmapEaIoAddress", more)), 0u);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellGcmAddressToOffset", more, off)), 0x802100ffu);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellGcmMapMainMemory", more + 1, 0x100000, off)), 0x802100ffu);  // not 1 MiB aligned
    // flip: the command words appear in the buffer, put follows, status goes WAITING then DONE with the next vblank
    t.hle(x, "cellGcmSetFlipHandler", t.func(cb_vblank));
    t.hle(x, "cellGcmSetVBlankHandler", cmp);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellGcmGetFlipStatus")), 0u);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellGcmSetFlip", gctx, 1)), 0u);
    CHECK_EQ(m.r32(io + 0x1000), (1u << 18) | 0xFEAC);
    CHECK_EQ(m.r32(io + 0x1004), 1u);
    CHECK_EQ(m.r32(gctx + 8), io + 0x1008);
    CHECK_EQ(m.r32(ctrl), 0x1008u);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellGcmGetFlipStatus")), 1u);
    for (int i = 0; i < 1000 && t.hle(x, "cellGcmGetFlipStatus") != 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellGcmGetFlipStatus")), 0u);
    CHECK(g_vblanks.load() >= 1);  // the vblank handler ran on the GPU thread through call_guest_async
    CHECK(t.hle(x, "cellGcmGetVBlankCount") >= 1);
    // segment overflow: near the end of the segment the callback links to the next segment with a jump command
    m.w32(gctx + 8, io + 0x8000 - 4 - 8);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellGcmSetFlip", gctx, 2)), 0u);
    CHECK_EQ(m.r32(io + 0x8000 - 4 - 8), 0x20000000u | 0x8000u);  // JUMP to the second segment (io offset 0x8000)
    CHECK_EQ(m.r32(gctx), io + 0x8000);
    CHECK_EQ(m.r32(gctx + 8), io + 0x8000 + 8);
    CHECK_EQ(m.r32(io + 0x8000), (1u << 18) | 0xFEAC);
    CHECK_EQ(m.r32(io + 0x8004), 2u);
    // bad flip id, tile info validation
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellGcmSetFlip", gctx, 9)), 0x802100ffu);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellGcmSetTileInfo", 0, 0, 0x10000, 0x10000, 0x100, 0, 0, 0)), 0u);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellGcmSetTileInfo", 0, 0, 0x10001, 0x10000, 0x100, 0, 0, 0)), 0x80210004u);  // misaligned offset
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellGcmSetTileInfo", 15, 0, 0, 0, 0, 0, 0, 0)), 0x80210003u);              // index out of range
    CHECK_EQ(t.hle(x, "cellGcmGetTiledPitchSize", 0x300), 0x300ull);
    CHECK_EQ(t.hle(x, "cellGcmGetTiledPitchSize", 0x301), 0x400ull);
    t.rt->gpu.reset(new AbortingGpu);
  }
  return TEST_RESULT();
}
