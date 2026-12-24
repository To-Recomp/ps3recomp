// Records what the cellAudio mixer delivers: a WAV file (32-bit float stereo, 48 kHz) and the numbers that say whether it is sound or
// silence (peak, RMS, seconds above a noise floor). Works headless, so a run can prove the audio path delivers samples without a speaker.
#pragma once
#include <cstdint>
#include <cstdio>
#include <string>

#include "ps3rt/types.hpp"

namespace ps3rt {

class AudioCapture {
 public:
  ~AudioCapture();
  // Creates the file (empty path: statistics only). False and `err` when the file cannot be created.
  bool open(const std::string& path, std::string& err);
  // Interleaved stereo float frames, as the mixer delivers them (called from the mixer thread).
  void add(const float* stereo, u32 frames);
  // Writes the final WAV header and closes the file; safe to call twice. The header is also kept valid while recording (about once a second).
  void close();
  u64 frames() const { return frames_; }
  float peak() const { return peak_; }
  double rms() const;
  // Seconds of audio whose block peak exceeds 1/1000 (-60 dBFS): the part that is not silence.
  double audible_seconds() const { return static_cast<double>(audible_frames_) / 48000.0; }
  std::string summary() const;

 private:
  void write_header();
  std::FILE* f_ = nullptr;
  u64 frames_ = 0, audible_frames_ = 0;
  double sumsq_ = 0;
  float peak_ = 0;
  u64 header_at_ = 0;
};

}  // namespace ps3rt
