// The flip that completes at a vblank reports before the vblank handler of that vblank; with no flip waiting the handler is not delayed.
#include <chrono>
#include <mutex>
#include <string>
#include <thread>

#include "../runtime/tests/check.hpp"
#include "vblank_order.hpp"

using namespace ps3rt::rsx;
using std::chrono::milliseconds;

int main() {
  // no flip waiting: the gate opens at once
  {
    VblankOrder o;
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(o.gate(milliseconds(500)));
    CHECK(std::chrono::steady_clock::now() - t0 < milliseconds(200));
  }
  // a flip waiting: the vblank thread's handler runs only after the flip reported, whatever the thread timing
  for (int round = 0; round < 20; ++round) {
    VblankOrder o;
    std::mutex m;
    std::string order;
    o.flip_waiting();
    std::thread vblank([&] {
      o.gate(milliseconds(2000));
      std::lock_guard<std::mutex> lk(m);
      order += "V";  // the vblank handler
    });
    std::this_thread::sleep_for(milliseconds(round % 3 ? 5 : 0));  // the vblank thread is first or the flip thread is
    {
      std::lock_guard<std::mutex> lk(m);
      order += "F";  // the flip handler
    }
    o.flip_reported();
    vblank.join();
    CHECK(order == "FV");
  }
  // a flip that never reports (the GPU thread is busy elsewhere) does not stop the vblank handler for longer than the limit
  {
    VblankOrder o;
    o.flip_waiting();
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(!o.gate(milliseconds(30)));
    CHECK(std::chrono::steady_clock::now() - t0 >= milliseconds(25));
  }
  return TEST_RESULT();
}
