#include "ps3rt/route_script.hpp"

#include <cmath>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace ps3rt::route {

Signature frame_signature(u32 w, u32 h, const u8* rgba) {
  Signature s;
  if (!w || !h) return s;
  for (u32 cy = 0; cy < 8; ++cy) {
    for (u32 cx = 0; cx < 8; ++cx) {
      const u32 x0 = cx * w / 8, x1 = (cx + 1) * w / 8, y0 = cy * h / 8, y1 = (cy + 1) * h / 8;
      u64 sum = 0, n = 0;
      for (u32 y = y0; y < y1; ++y) {
        const u8* p = rgba + (static_cast<size_t>(y) * w + x0) * 4;
        for (u32 x = x0; x < x1; ++x, p += 4) sum += (77u * p[0] + 150u * p[1] + 29u * p[2]) >> 8;
        n += x1 - x0;
      }
      s.cell[cy * 8 + cx] = n ? static_cast<u8>(sum / n) : 0;
    }
  }
  return s;
}

double signature_distance(const Signature& a, const Signature& b, const Region& r) {
  u32 sum = 0, n = 0;
  for (u32 cy = r.y0; cy < r.y1; ++cy)
    for (u32 cx = r.x0; cx < r.x1; ++cx, ++n) sum += static_cast<u32>(std::abs(int(a.cell[cy * 8 + cx]) - int(b.cell[cy * 8 + cx])));
  return n ? sum / double(n) : 0.0;
}

std::string signature_hex(const Signature& s) {
  static const char* d = "0123456789abcdef";
  std::string r;
  for (u8 v : s.cell) {
    r += d[v >> 4];
    r += d[v & 15];
  }
  return r;
}

bool parse_signature_hex(const std::string& hex, Signature& out) {
  if (hex.size() != 128) return false;
  auto nib = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  for (size_t i = 0; i < 64; ++i) {
    const int a = nib(hex[2 * i]), b = nib(hex[2 * i + 1]);
    if (a < 0 || b < 0) return false;
    out.cell[i] = static_cast<u8>(a * 16 + b);
  }
  return true;
}

bool Condition::holds(const std::map<std::string, NamedSignature>& sigs, const Signature& frame) const {
  bool any = false;
  for (const auto& n : names) {
    auto it = sigs.find(n);
    if (it != sigs.end() && signature_distance(frame, it->second.sig, it->second.region) <= it->second.tolerance) any = true;
  }
  return any != negate;
}

bool button_mask(const std::string& b, u8& d1, u8& d2) {
  static const struct { const char* n; int d; u8 m; } kBtn[] = {
      {"SELECT", 1, 0x01}, {"L3", 1, 0x02}, {"R3", 1, 0x04}, {"START", 1, 0x08}, {"UP", 1, 0x10}, {"RIGHT", 1, 0x20}, {"DOWN", 1, 0x40}, {"LEFT", 1, 0x80},
      {"L2", 2, 0x01}, {"R2", 2, 0x02}, {"L1", 2, 0x04}, {"R1", 2, 0x08}, {"TRIANGLE", 2, 0x10}, {"CIRCLE", 2, 0x20}, {"CROSS", 2, 0x40}, {"SQUARE", 2, 0x80}};
  d1 = d2 = 0;
  for (const auto& k : kBtn)
    if (b == k.n) {
      (k.d == 1 ? d1 : d2) = k.m;
      return true;
    }
  return false;
}

namespace {
bool parse_condition(std::istringstream& ss, const Script& sc, Condition& c, std::string& why) {
  std::string w;
  if (!(ss >> w)) {
    why = "missing screen name";
    return false;
  }
  if (w[0] == '!') {
    c.negate = true;
    w.erase(0, 1);
  }
  std::istringstream names(w);
  std::string n;
  while (std::getline(names, n, ',')) {
    if (!sc.sigs.count(n)) {
      why = "unknown screen '" + n + "' (define it with sig first)";
      return false;
    }
    c.names.push_back(n);
  }
  if (c.names.empty()) {
    why = "missing screen name";
    return false;
  }
  return true;
}
}  // namespace

namespace {
bool parse_text(const std::string& text, const std::string& dir, int depth, Script& out, std::string& err);

// include FILE: the file's signatures and steps are parsed in place; FILE is relative to the folder of the including script
bool include_file(const std::string& name, const std::string& dir, int depth, Script& out, std::string& why) {
  if (depth >= 4) {
    why = "include nested more than 4 deep";
    return false;
  }
  const bool absolute = name[0] == '/' || name[0] == '\\' || name.find(':') != std::string::npos;
  const std::string path = dir.empty() || absolute ? name : dir + "/" + name;
  std::ifstream f(path);
  if (!f) {
    why = "cannot read " + path;
    return false;
  }
  std::stringstream text;
  text << f.rdbuf();
  const size_t slash = path.find_last_of("/\\");
  std::string err;
  if (!parse_text(text.str(), slash == std::string::npos ? std::string() : path.substr(0, slash), depth + 1, out, err)) {
    why = name + ": " + err;
    return false;
  }
  return true;
}
}  // namespace

bool parse_script(const std::string& text, Script& out, std::string& err, const std::string& dir) {
  out.open_retries.clear();
  if (!parse_text(text, dir, 0, out, err)) return false;
  if (!out.open_retries.empty()) {
    err = "line " + std::to_string(out.steps[out.open_retries.back()].line) + ": retry without endretry";
    return false;
  }
  return true;
}

namespace {
bool parse_text(const std::string& text, const std::string& dir, int depth, Script& out, std::string& err) {
  std::istringstream in(text);
  std::string line;
  int ln = 0;
  while (std::getline(in, line)) {
    ++ln;
    const size_t h = line.find('#');
    if (h != std::string::npos) line.resize(h);
    std::istringstream ss(line);
    std::string cmd;
    if (!(ss >> cmd)) continue;
    std::string why;
    Step st;
    st.line = ln;
    bool ok = true;
    if (cmd == "include") {
      std::string name;
      if (!(ss >> name)) why = "include FILE", ok = false;
      else if (!include_file(name, dir, depth, out, why)) ok = false;
      else continue;
    } else if (cmd == "sig") {
      std::string name, hex;
      NamedSignature ns;
      if (!(ss >> name >> ns.tolerance >> hex) || !parse_signature_hex(hex, ns.sig)) why = "sig NAME TOL HEX128 [X0 Y0 X1 Y1] (128 hex digits)", ok = false;
      else if (ss >> ns.region.x0) {
        // optional cell rectangle [X0, X1) x [Y0, Y1) of the 8x8 grid the distance is measured on
        if (!(ss >> ns.region.y0 >> ns.region.x1 >> ns.region.y1) || ns.region.x0 >= ns.region.x1 || ns.region.y0 >= ns.region.y1 || ns.region.x1 > 8 ||
            ns.region.y1 > 8)
          why = "sig NAME TOL HEX128 X0 Y0 X1 Y1 (cells of the 8x8 grid, X0 < X1 <= 8, Y0 < Y1 <= 8)", ok = false;
      }
      if (ok) out.sigs[name] = ns;
      if (ok) continue;
    } else if (cmd == "at" || cmd == "wait") {
      st.kind = cmd == "at" ? Step::At : Step::Wait;
      if (!(ss >> st.seconds)) why = cmd + " SEC", ok = false;
    } else if (cmd == "press") {
      std::string b;
      st.kind = Step::Press;
      if (!(ss >> b >> st.seconds) || !button_mask(b, st.digital1, st.digital2)) why = "press BUTTON HOLD (unknown button?)", ok = false;
    } else if (cmd == "stick") {
      int lx, ly;
      st.kind = Step::Stick;
      if (!(ss >> lx >> ly >> st.seconds) || lx < 0 || lx > 255 || ly < 0 || ly > 255) why = "stick LX LY HOLD", ok = false;
      else st.lx = static_cast<u8>(lx), st.ly = static_cast<u8>(ly);
    } else if (cmd == "rstick") {
      int lx, ly;
      st.kind = Step::RStick;
      if (!(ss >> lx >> ly >> st.seconds) || lx < 0 || lx > 255 || ly < 0 || ly > 255) why = "rstick LX LY HOLD", ok = false;
      else st.lx = static_cast<u8>(lx), st.ly = static_cast<u8>(ly);
    } else if (cmd == "walk") {
      int lx, ly;
      std::string kw;
      st.kind = Step::Walk;
      if (!(ss >> lx >> ly >> kw) || kw != "until" || lx < 0 || lx > 255 || ly < 0 || ly > 255) why = "walk LX LY until SCREEN timeout SEC", ok = false;
      else if (!parse_condition(ss, out, st.cond, why)) ok = false;
      else if (!(ss >> kw >> st.timeout) || kw != "timeout") why = "walk ... timeout SEC is required", ok = false;
      else st.lx = static_cast<u8>(lx), st.ly = static_cast<u8>(ly);
    } else if (cmd == "patrol") {
      std::string tok;
      st.kind = Step::Patrol;
      if (!(ss >> st.every) || st.every <= 0) why = "patrol SEC LX LY [LX LY ..] until SCREEN timeout SEC", ok = false;
      while (ok && (ss >> tok) && tok != "until") {
        int lx, ly;
        std::istringstream a(tok);
        if (!(a >> lx) || !(ss >> ly) || lx < 0 || lx > 255 || ly < 0 || ly > 255) why = "patrol: stick positions are LX LY pairs of 0..255", ok = false;
        else st.path.emplace_back(static_cast<u8>(lx), static_cast<u8>(ly));
      }
      if (ok && (tok != "until" || st.path.empty())) why = "patrol SEC LX LY [LX LY ..] until SCREEN timeout SEC", ok = false;
      else if (ok && !parse_condition(ss, out, st.cond, why)) ok = false;
      else if (ok && (!(ss >> tok >> st.timeout) || tok != "timeout")) why = "patrol ... timeout SEC is required", ok = false;
    } else if (cmd == "tap") {
      std::string b, kw;
      st.kind = Step::Tap;
      if (!(ss >> b >> st.seconds >> st.every >> kw) || (kw != "until" && kw != "for") || !button_mask(b, st.digital1, st.digital2))
        why = "tap BUTTON HOLD EVERY until SCREEN timeout SEC | for SEC", ok = false;
      else if (kw == "for") {
        st.fixed = true;
        if (!(ss >> st.timeout) || st.timeout <= 0) why = "tap BUTTON HOLD EVERY for SEC", ok = false;
      } else if (!parse_condition(ss, out, st.cond, why)) ok = false;
      else if (!(ss >> kw >> st.timeout) || kw != "timeout") why = "tap ... timeout SEC is required", ok = false;
      if (ok && st.every <= st.seconds) why = "tap: EVERY must exceed HOLD (the button must be seen released)", ok = false;
    } else if (cmd == "waitfor") {
      std::string kw;
      st.kind = Step::WaitFor;
      if (!parse_condition(ss, out, st.cond, why)) ok = false;
      else if (!(ss >> kw >> st.timeout) || kw != "timeout") why = "waitfor SCREEN timeout SEC", ok = false;
    } else if (cmd == "retry") {
      std::string kw;
      st.kind = Step::Retry;
      if (!(ss >> st.attempts >> kw) || kw != "until" || st.attempts < 1) why = "retry N until SCREEN timeout SEC (N >= 1)", ok = false;
      else if (!parse_condition(ss, out, st.cond, why)) ok = false;
      else if (!(ss >> kw >> st.timeout) || kw != "timeout") why = "retry ... timeout SEC is required", ok = false;
      else out.open_retries.push_back(out.steps.size());
    } else if (cmd == "endretry") {
      st.kind = Step::EndRetry;
      if (out.open_retries.empty()) why = "endretry without retry", ok = false;
      else {
        st.match = out.open_retries.back();
        out.open_retries.pop_back();
        out.steps[st.match].match = out.steps.size();
        st.cond = out.steps[st.match].cond;
        st.timeout = out.steps[st.match].timeout;
        st.attempts = out.steps[st.match].attempts;
      }
    } else if (cmd == "poke") {
      std::string a, v;
      st.kind = Step::Poke;
      if (!(ss >> a >> v)) why = "poke ADDR VAL [SIZE]", ok = false;
      else {
        st.addr = static_cast<u32>(std::strtoul(a.c_str(), nullptr, 0));
        st.val = static_cast<u32>(std::strtoul(v.c_str(), nullptr, 0));
        ss >> st.size;
        if (st.size != 1 && st.size != 2 && st.size != 4) why = "poke size must be 1, 2 or 4", ok = false;
      }
    } else if (cmd == "autoshot") {
      st.kind = Step::AutoShot;
      if (!(ss >> st.text >> st.every) || st.every < 0) why = "autoshot PREFIX EVERY", ok = false;
    } else if (cmd == "quit") {
      st.kind = Step::Quit;
    } else if (cmd == "shot" || cmd == "mark") {
      st.kind = cmd == "shot" ? Step::Shot : Step::Mark;
      if (!(ss >> st.text)) why = cmd + (cmd == "shot" ? " FILE" : " TAG"), ok = false;
    } else {
      why = "unknown command '" + cmd + "'", ok = false;
    }
    if (!ok) {
      err = "line " + std::to_string(ln) + ": " + why;
      return false;
    }
    out.steps.push_back(std::move(st));
  }
  return true;
}
}  // namespace

}  // namespace ps3rt::route
