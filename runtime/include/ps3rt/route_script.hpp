// Route scripts (ps3-run --script): a sequence of controller inputs, screenshots and waits that follows what the game shows instead of
// counting flips, so a machine that loads a scene later than the one the route was written on still reaches the same state.
//
// A screen is recognised by its signature: the mean luma of an 8x8 grid of cells (64 bytes). Two frames are "the same screen" when the mean
// absolute difference of their cells is at most the signature's tolerance. `mark TAG` prints the signature of the current frame, which is how
// the `sig` lines of a route are made.
//
//   sig NAME TOL HEX128 [X0 Y0 X1 Y1]         define a screen (TOL: max mean abs difference, 0..255). With a cell rectangle [X0,X1) x [Y0,Y1) of the
//                                             8x8 grid, only those cells are compared (a HUD, a banner), whatever the rest of the frame shows
//   at SEC | wait SEC                         wait until the clock reaches SEC | for SEC (flip-seconds with --pad-clock flips, else wall seconds)
//   press BTN HOLD                            hold a button for HOLD, release
//   stick LX LY HOLD                          left stick (0..255) for HOLD, then centred
//   rstick LX LY HOLD                         right stick (0..255) for HOLD, then centred (the camera of most games)
//   walk LX LY until [!]A[,B..] timeout SEC   hold the left stick (0..255, 128 = centre) until the frame matches one of the screens (`!`: none of them), then centre it
//   patrol SEC LX LY [LX LY ..] until [!]A[,B..] timeout SEC
//                                             like walk, but the stick takes each direction in turn for SEC (the list repeats): a search for something that
//                                             comes to the player (a field monster) when the way to it is not known
//   tap BTN HOLD EVERY until [!]A[,B..] timeout SEC
//                                             press BTN for HOLD every EVERY until the frame matches one of the screens (`!`: none of them)
//   tap BTN HOLD EVERY for SEC                press BTN for HOLD every EVERY for SEC in all (a battle or a dialog whose end has no screen of its own)
//   waitfor [!]A[,B..] timeout SEC            wait for the same condition without pressing
//   poke ADDR VAL [1|2|4]                     write guest memory (TEST STATES ONLY)
//   shot FILE                                 screenshot
//   mark TAG                                  log the signature of the current frame, with the wall-clock time and the frames presented so far
//                                             (frames per wall-clock second between two marks is the speed of the scene between them)
//   retry N until [!]A[,B..] timeout SEC      the steps up to the matching `endretry` are run; then the screen must show within SEC, else the block runs again, N times at most
//   endretry                                  (a walk that has to end at a scene, with the scene as the check: a step list repeated until the game is where the route expects it;
//                                             the last pass failing ends the run with exit code 3). Blocks nest
//   include FILE                              parse FILE here (relative to this script's folder): the screens of a game or region in one file shared by its routes
//   quit                                      end the run (exit code 0)
//   autoshot PREFIX EVERY                     from now on, a screenshot PREFIX_<time>.png every EVERY seconds (EVERY 0: stop)
// A condition holds only when it is seen on two consecutive polls. A timeout ends the run with exit code 3.
#pragma once
#include <array>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "ps3rt/types.hpp"

namespace ps3rt::route {

struct Signature {
  std::array<u8, 64> cell{};
};

// 8x8 grid of cell means of the luma (0.299 R + 0.587 G + 0.114 B in integers: (77 R + 150 G + 29 B) >> 8) over RGBA pixels, top row first.
// Cell (cx, cy) covers x in [cx*w/8, (cx+1)*w/8) and y in [cy*h/8, (cy+1)*h/8).
Signature frame_signature(u32 width, u32 height, const u8* rgba);
// cells [x0, x1) x [y0, y1) of the 8x8 grid
struct Region {
  u32 x0 = 0, y0 = 0, x1 = 8, y1 = 8;
};
// mean over the cells of the region (default: all 64) of |a - b|
double signature_distance(const Signature& a, const Signature& b, const Region& r = Region{});
std::string signature_hex(const Signature& s);
bool parse_signature_hex(const std::string& hex, Signature& out);

struct NamedSignature {
  Signature sig;
  Region region;
  double tolerance = 0;
};

struct Condition {
  std::vector<std::string> names;
  bool negate = false;
  // true when `frame` matches one of the names (negate: none of them)
  bool holds(const std::map<std::string, NamedSignature>& sigs, const Signature& frame) const;
};

struct Step {
  enum Kind { At, Wait, Press, Stick, RStick, Walk, Patrol, Tap, WaitFor, Poke, Shot, Mark, AutoShot, Retry, EndRetry, Quit } kind = At;
  int line = 0;
  double seconds = 0;          // at / wait time; press / stick / tap hold
  double every = 0, timeout = 0;
  bool fixed = false;          // tap ... for SEC: stops by itself after `timeout`, no condition
  u8 digital1 = 0, digital2 = 0;
  u8 lx = 128, ly = 128;
  std::vector<std::pair<u8, u8>> path;  // patrol: the stick positions in turn, each held for `every`
  Condition cond;
  u32 addr = 0, val = 0, size = 4;
  int attempts = 0;            // retry: passes of the block at most
  size_t match = 0;            // retry: index of its endretry step; endretry: index of its retry step
  std::string text;            // shot file, mark tag
};

struct Script {
  std::map<std::string, NamedSignature> sigs;
  std::vector<Step> steps;
  std::vector<size_t> open_retries;  // parser state: retry steps without their endretry yet
};

bool button_mask(const std::string& name, u8& digital1, u8& digital2);
// Parses a script; on failure `err` is "line N: why".
// `include FILE` lines read FILE (relative to `dir`, the folder of the script) in place: a game's signatures live in one file shared by its routes.
bool parse_script(const std::string& text, Script& out, std::string& err, const std::string& dir = std::string());

}  // namespace ps3rt::route
