#include "rsx_fifo.hpp"

namespace ps3rt::rsx {

bool FifoParser::run(std::string& err) {
  for (;;) {
    if (sink_.stop_requested()) return true;
    const u32 put = sink_.put() & ~3u;
    if (get == put) return true;
    u32 hdr;
    if (!mem_.read32(get, hdr)) {
      err = "FIFO read at unmapped io offset 0x" + std::to_string(get);
      return false;
    }
    const u32 at = get;
    if (hdr == 0) {
      get += 4;
    } else if ((hdr & 0xE0000003) == 0x20000000) {
      get = hdr & 0x1FFFFFFC;
    } else if ((hdr & 0xE0000003) == 0x00000001) {
      get = hdr & 0xFFFFFFFC;
    } else if ((hdr & 3) == 2) {
      stack_.push_back(get + 4);
      get = hdr & 0x1FFFFFFC;
    } else if ((hdr & 0xFFFF0003) == 0x00020000) {
      if (stack_.empty()) {
        sink_.invalid(hdr, at);
        get += 4;
      } else {
        get = stack_.back();
        stack_.pop_back();
      }
    } else if ((hdr & 0xA0030003) == 0) {
      const u32 count = (hdr >> 18) & 0x7FF;
      u32 method = hdr & 0xFFFC;
      const bool non_inc = (hdr & 0x40000000) != 0;
      u32 p = get + 4;
      for (u32 i = 0; i < count; ++i, p += 4) {
        u32 v;
        if (!mem_.read32(p, v)) {
          err = "FIFO argument read at unmapped io offset 0x" + std::to_string(p);
          return false;
        }
        sink_.method(method, v);
        if (!non_inc) method += 4;
      }
      get = p;
    } else {
      sink_.invalid(hdr, at);
      get += 4;
    }
    sink_.advanced(get);
  }
}

}  // namespace ps3rt::rsx
