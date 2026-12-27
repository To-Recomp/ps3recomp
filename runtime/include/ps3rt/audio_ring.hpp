// The buffer between the guest's mixer (256 frames every 5.3 ms, paced by sleeps) and the host's audio callback (its own block size and
// clock). It holds a cushion before it starts to play, and again after it ran dry, so that the jitter of either side does not turn into
// a crackle; it drops what exceeds the latency bound. Thread safe (one mutex: both sides touch it a few hundred times a second).
#pragma once
#include <algorithm>
#include <cstddef>
#include <mutex>
#include <vector>

#include "ps3rt/types.hpp"

namespace ps3rt {

class AudioRing {
 public:
  // `cushion` frames are collected before playing; the buffer never holds more than `limit` frames.
  AudioRing(u32 cushion, u32 limit) : cushion_(cushion), limit_(limit), buf_(static_cast<std::size_t>(limit) * 2) {}

  void push(const float* stereo, u32 frames) {
    std::lock_guard<std::mutex> lk(m_);
    const u32 take = std::min(frames, limit_ - fill_);
    dropped_ += frames - take;
    for (u32 i = 0; i < take; ++i) {
      const std::size_t at = static_cast<std::size_t>((head_ + fill_ + i) % limit_) * 2;
      buf_[at] = stereo[i * 2];
      buf_[at + 1] = stereo[i * 2 + 1];
    }
    fill_ += take;
    if (fill_ >= cushion_) playing_ = true;
  }

  // Fills `out` with `frames` frames; silence for what is not there.
  void pull(float* out, u32 frames) {
    std::lock_guard<std::mutex> lk(m_);
    const u32 give = playing_ ? std::min(frames, fill_) : 0;
    for (u32 i = 0; i < give; ++i) {
      const std::size_t at = static_cast<std::size_t>((head_ + i) % limit_) * 2;
      out[i * 2] = buf_[at];
      out[i * 2 + 1] = buf_[at + 1];
    }
    std::fill(out + static_cast<std::size_t>(give) * 2, out + static_cast<std::size_t>(frames) * 2, 0.0f);
    head_ = (head_ + give) % limit_;
    fill_ -= give;
    if (playing_ && give < frames) {  // ran dry: an audible gap; collect the cushion again
      ++gaps_;
      missing_ += frames - give;
      playing_ = false;
    }
  }

  struct Stats {
    u32 gaps = 0;            // times the buffer ran dry while playing
    u64 missing = 0, dropped = 0;  // frames of silence put into those gaps; frames thrown away over the limit
  };
  Stats stats() const {
    std::lock_guard<std::mutex> lk(m_);
    return {gaps_, missing_, dropped_};
  }

 private:
  mutable std::mutex m_;
  const u32 cushion_, limit_;
  std::vector<float> buf_;
  u32 head_ = 0, fill_ = 0, gaps_ = 0;
  u64 missing_ = 0, dropped_ = 0;
  bool playing_ = false;
};

}  // namespace ps3rt
