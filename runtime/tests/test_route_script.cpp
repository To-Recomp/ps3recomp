// Route scripts: screen signatures and the script grammar, with values computed by hand.
#include <filesystem>
#include <fstream>
#include <vector>

#include "check.hpp"
#include "ps3rt/route_script.hpp"

using namespace ps3rt;
using namespace ps3rt::route;

static std::vector<u8> solid(u32 w, u32 h, u8 r, u8 g, u8 b) {
  std::vector<u8> v(static_cast<size_t>(w) * h * 4);
  for (size_t i = 0; i < v.size(); i += 4) v[i] = r, v[i + 1] = g, v[i + 2] = b, v[i + 3] = 255;
  return v;
}

int main() {
  // luma = (77 R + 150 G + 29 B) >> 8: white 65280 >> 8 = 255, red 19635 >> 8 = 76, green 38250 >> 8 = 149, blue 7395 >> 8 = 28
  CHECK(frame_signature(16, 8, solid(16, 8, 255, 255, 255).data()).cell[63] == 255);
  CHECK(frame_signature(16, 8, solid(16, 8, 255, 0, 0).data()).cell[0] == 76);
  CHECK(frame_signature(16, 8, solid(16, 8, 0, 255, 0).data()).cell[0] == 149);
  CHECK(frame_signature(16, 8, solid(16, 8, 0, 0, 255).data()).cell[0] == 28);

  // left half red, right half green: cells with cx < 4 are 76, the others 149; distance to white = (32 * 179 + 32 * 106) / 64 = 142.5
  std::vector<u8> split = solid(16, 8, 0, 255, 0);
  for (u32 y = 0; y < 8; ++y)
    for (u32 x = 0; x < 8; ++x) split[(y * 16 + x) * 4] = 255, split[(y * 16 + x) * 4 + 1] = 0;
  const Signature ss = frame_signature(16, 8, split.data());
  CHECK(ss.cell[3] == 76 && ss.cell[4] == 149 && ss.cell[59] == 76 && ss.cell[60] == 149);
  const Signature white = frame_signature(16, 8, solid(16, 8, 255, 255, 255).data());
  CHECK(signature_distance(ss, white) == 142.5);
  CHECK(signature_distance(ss, ss) == 0);

  // a width that 8 does not divide: cell x ranges are [0,1) [1,2) [2,3) [3,5) [5,6) [6,7) [7,8) [8,10); columns 3 and 4 white = exactly cell 3
  std::vector<u8> odd = solid(10, 8, 0, 0, 0);
  for (u32 y = 0; y < 8; ++y)
    for (u32 x = 3; x < 5; ++x) odd[(y * 10 + x) * 4] = odd[(y * 10 + x) * 4 + 1] = odd[(y * 10 + x) * 4 + 2] = 255;
  const Signature so = frame_signature(10, 8, odd.data());
  for (u32 cx = 0; cx < 8; ++cx) CHECK(so.cell[cx] == (cx == 3 ? 255 : 0));

  // hex round trip
  Signature back;
  CHECK(parse_signature_hex(signature_hex(ss), back) && back.cell == ss.cell);
  CHECK(signature_hex(so).substr(0, 10) == "000000ff00");
  CHECK(!parse_signature_hex("00", back));
  CHECK(!parse_signature_hex(std::string(127, '0') + "g", back));

  // grammar and conditions
  const std::string w = signature_hex(white), s = signature_hex(ss);
  Script sc;
  std::string err;
  CHECK(parse_script("sig white 3 " + w + "  # all white\nsig split 143 " + s + "\n" +
                         "press CROSS 0.1\nstick 255 0 2\ntap START 0.2 1.5 until white,split timeout 30\nwaitfor !white timeout 5\n"
                         "poke 0x10 0x20 2\nshot a.png\nmark here\nat 7\nwait 2\nquit\n",
                     sc, err));
  CHECK(sc.steps.size() == 10 && sc.steps[9].kind == Step::Quit);
  CHECK(sc.steps[0].kind == Step::Press && sc.steps[0].digital2 == 0x40 && sc.steps[0].seconds == 0.1);
  CHECK(sc.steps[1].lx == 255 && sc.steps[1].ly == 0);
  const Step& tap = sc.steps[2];
  CHECK(tap.kind == Step::Tap && tap.digital1 == 0x08 && tap.every == 1.5 && tap.timeout == 30 && tap.cond.names.size() == 2 && !tap.cond.negate);
  CHECK(sc.steps[3].cond.negate && sc.steps[3].line == 6);
  CHECK(sc.steps[4].addr == 0x10 && sc.steps[4].val == 0x20 && sc.steps[4].size == 2);

  // walk: the stick held until a screen shows
  Script wk;
  CHECK(parse_script("sig white 3 " + w + "\nwalk 128 0 until !white timeout 20\n", wk, err));
  CHECK(wk.steps.size() == 1 && wk.steps[0].kind == Step::Walk && wk.steps[0].lx == 128 && wk.steps[0].ly == 0 && wk.steps[0].timeout == 20 &&
        wk.steps[0].cond.negate);
  CHECK(!parse_script("sig white 3 " + w + "\nwalk 128 300 until white timeout 20\n", wk, err));
  CHECK(!parse_script("sig white 3 " + w + "\nwalk 128 0 until white\n", wk, err));

  // patrol: stick positions in turn
  Script pt;
  CHECK(parse_script("sig white 3 " + w + "\npatrol 4 255 128 128 255 until white timeout 90\n", pt, err));
  CHECK(pt.steps.size() == 1 && pt.steps[0].kind == Step::Patrol && pt.steps[0].every == 4 && pt.steps[0].timeout == 90 && pt.steps[0].path.size() == 2 &&
        pt.steps[0].path[1].first == 128 && pt.steps[0].path[1].second == 255);
  CHECK(!parse_script("sig white 3 " + w + "\npatrol 4 until white timeout 9\n", pt, err));
  CHECK(!parse_script("sig white 3 " + w + "\npatrol 4 255 until white timeout 9\n", pt, err));
  CHECK(!parse_script("sig white 3 " + w + "\npatrol 4 255 300 until white timeout 9\n", pt, err));
  CHECK(!parse_script("sig white 3 " + w + "\npatrol 4 255 128 until white\n", pt, err));

  // tap ... for: no screen involved
  Script fx;
  CHECK(parse_script("tap CROSS 0.3 2 for 90\n", fx, err));
  CHECK(fx.steps.size() == 1 && fx.steps[0].kind == Step::Tap && fx.steps[0].fixed && fx.steps[0].timeout == 90 && fx.steps[0].every == 2);
  CHECK(!parse_script("tap CROSS 0.3 2 for\n", fx, err));
  CHECK(!parse_script("tap CROSS 0.3 2 for 0\n", fx, err));
  CHECK(!parse_script("tap CROSS 0.5 0.5 for 9\n", fx, err));

  // retry ... endretry: the block's steps are run again until the screen shows; blocks nest, each endretry knows its retry and the reverse
  Script rt;
  CHECK(parse_script("sig white 3 " + w + "\nretry 3 until white timeout 20\nstick 0 128 5\nretry 2 until !white timeout 4\npress CROSS 0.1\nendretry\nendretry\nquit\n", rt, err));
  CHECK(rt.steps.size() == 7 && rt.steps[0].kind == Step::Retry && rt.steps[0].attempts == 3 && rt.steps[0].timeout == 20 && rt.steps[0].match == 5);
  CHECK(rt.steps[2].kind == Step::Retry && rt.steps[2].match == 4 && rt.steps[4].kind == Step::EndRetry && rt.steps[4].match == 2 && rt.steps[4].attempts == 2 &&
        rt.steps[4].timeout == 4 && rt.steps[4].cond.negate);
  CHECK(rt.steps[5].kind == Step::EndRetry && rt.steps[5].match == 0 && rt.steps[5].attempts == 3 && rt.steps[5].cond.names[0] == "white" && rt.open_retries.empty());
  CHECK(!parse_script("sig white 3 " + w + "\nretry 3 until white timeout 20\npress CROSS 0.1\n", rt, err) && err.find("line 2") != std::string::npos &&
        err.find("endretry") != std::string::npos);
  CHECK(!parse_script("endretry\n", rt, err) && err.find("line 1") != std::string::npos);
  CHECK(!parse_script("sig white 3 " + w + "\nretry 0 until white timeout 20\nendretry\n", rt, err));
  CHECK(!parse_script("sig white 3 " + w + "\nretry 2 until white\nendretry\n", rt, err));
  // a parse that fails leaves no open block behind for the next script parsed into the same object
  CHECK(parse_script("sig white 3 " + w + "\nwait 1\n", rt, err) && rt.open_retries.empty());

  // tolerance 3 around white: a frame 2 off every cell is at distance 2 and matches, one 4 off is at distance 4 and does not
  Script one;
  CHECK(parse_script("sig white 3 " + w + "\nwaitfor white timeout 1\nwaitfor !white timeout 1\n", one, err));
  Signature near = white, far = white;
  for (auto& c : near.cell) c -= 2;
  for (auto& c : far.cell) c -= 4;
  CHECK(signature_distance(near, white) == 2 && signature_distance(far, white) == 4);
  CHECK(one.steps[0].cond.holds(one.sigs, near) && !one.steps[0].cond.holds(one.sigs, far));
  CHECK(!one.steps[1].cond.holds(one.sigs, near) && one.steps[1].cond.holds(one.sigs, far));
  // `white,split`: `far` (251 per cell) is 138.5 from `split` ((175 * 32 + 102 * 32) / 64), inside its tolerance of 143
  CHECK(tap.cond.holds(sc.sigs, far) && tap.cond.holds(sc.sigs, near));

  // a cell rectangle limits the comparison: a frame that differs only below row 6 matches a signature on rows 0..5 and not the whole screen
  Script rg;
  CHECK(parse_script("sig top 3 " + w + " 0 0 8 6\nsig all 3 " + w + "\nwaitfor top timeout 1\nwaitfor all timeout 1\n", rg, err));
  Signature hud = white;
  for (size_t i = 48; i < 64; ++i) hud.cell[i] = 0;
  CHECK(rg.steps[0].cond.holds(rg.sigs, hud) && !rg.steps[1].cond.holds(rg.sigs, hud));
  CHECK(signature_distance(hud, white, Region{0, 6, 8, 8}) == 255);
  CHECK(!parse_script("sig a 3 " + w + " 0 0 9 8\nwaitfor a timeout 1\n", rg, err) && err.find("X0 Y0 X1 Y1") != std::string::npos);
  CHECK(!parse_script("sig a 3 " + w + " 4 0 4 8\n", rg, err));
  CHECK(!parse_script("sig a 3 " + w + " 0 0 8\n", rg, err));

  // include: the screens of a game in one file, found relative to the including script, nested one level, steps and signatures kept in order
  {
    namespace fs = std::filesystem;
    const fs::path d = fs::temp_directory_path() / "ps3rt_route_include_test";
    fs::remove_all(d);
    fs::create_directories(d / "sub");
    std::ofstream(d / "screens.txt") << "sig white 3 " << w << "\nwait 1\n";
    std::ofstream(d / "sub" / "outer.txt") << "include ../screens.txt\nsig other 5 " << w << "\n";
    std::ofstream(d / "loop.txt") << "include loop.txt\n";
    Script inc;
    CHECK(parse_script("include sub/outer.txt\nwaitfor white,other timeout 1\n", inc, err, d.string()));
    CHECK(inc.sigs.count("white") && inc.sigs.count("other") && inc.sigs["other"].tolerance == 5);
    CHECK(inc.steps.size() == 2 && inc.steps[0].kind == Step::Wait && inc.steps[1].kind == Step::WaitFor);
    Script bad2;
    CHECK(!parse_script("include loop.txt\n", bad2, err, d.string()) && err.find("nested") != std::string::npos);
    CHECK(!parse_script("include missing.txt\n", bad2, err, d.string()) && err.find("missing.txt") != std::string::npos);
    CHECK(!parse_script("include\n", bad2, err, d.string()));
    fs::remove_all(d);
  }

  // errors name the line
  Script bad;
  CHECK(!parse_script("press CROSS 0.1\nwaitfor nowhere timeout 1\n", bad, err) && err.rfind("line 2:", 0) == 0);
  CHECK(!parse_script("tap CROSS 0.5 0.5 until x timeout 1\n", bad, err));  // x unknown (checked before the EVERY > HOLD rule)
  CHECK(!parse_script("sig a 1 " + w + "\ntap CROSS 0.5 0.5 until a timeout 1\n", bad, err) && err.find("EVERY") != std::string::npos);
  CHECK(!parse_script("press JUMP 1\n", bad, err));
  return TEST_RESULT();
}
