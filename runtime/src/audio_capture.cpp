#include "ps3rt/audio_capture.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace ps3rt {

namespace {
void put32(unsigned char* p, u32 v) {
  for (int i = 0; i < 4; ++i) p[i] = static_cast<unsigned char>(v >> (8 * i));
}
void put16(unsigned char* p, u32 v) {
  p[0] = static_cast<unsigned char>(v);
  p[1] = static_cast<unsigned char>(v >> 8);
}
constexpr u32 kRate = 48000, kChannels = 2, kBytesPerFrame = kChannels * 4;
}  // namespace

AudioCapture::~AudioCapture() { close(); }

bool AudioCapture::open(const std::string& path, std::string& err) {
  if (path.empty()) return true;
  f_ = std::fopen(path.c_str(), "wb");
  if (!f_) {
    err = "cannot create " + path;
    return false;
  }
  write_header();
  return true;
}

// RIFF/WAVE with a WAVE_FORMAT_IEEE_FLOAT (3) fmt chunk and the data chunk, sizes from the frames written so far.
void AudioCapture::write_header() {
  unsigned char h[44] = {};
  std::memcpy(h, "RIFF", 4);
  std::memcpy(h + 8, "WAVEfmt ", 8);
  put32(h + 16, 16);  // fmt chunk size
  put16(h + 20, 3);   // WAVE_FORMAT_IEEE_FLOAT
  std::memcpy(h + 36, "data", 4);
  const u32 data = static_cast<u32>(std::min<u64>(frames_ * kBytesPerFrame, 0xFFFFFFFFu - 36));
  put32(h + 4, 36 + data);
  put16(h + 22, kChannels);
  put32(h + 24, kRate);
  put32(h + 28, kRate * kBytesPerFrame);
  put16(h + 32, kBytesPerFrame);
  put16(h + 34, 32);
  put32(h + 40, data);
  const long here = std::ftell(f_);
  std::fseek(f_, 0, SEEK_SET);
  std::fwrite(h, 1, sizeof h, f_);
  std::fseek(f_, here < 44 ? 44 : here, SEEK_SET);
  std::fflush(f_);
}

void AudioCapture::add(const float* s, u32 frames) {
  float block_peak = 0;
  for (u32 i = 0; i < frames * kChannels; ++i) {
    const float a = std::fabs(s[i]);
    block_peak = std::max(block_peak, a);
    sumsq_ += static_cast<double>(s[i]) * s[i];
  }
  peak_ = std::max(peak_, block_peak);
  if (block_peak > 0.001f) audible_frames_ += frames;
  frames_ += frames;
  if (!f_) return;
  std::fwrite(s, kBytesPerFrame, frames, f_);
  if (frames_ - header_at_ >= kRate) {
    header_at_ = frames_;
    write_header();
  }
}

void AudioCapture::close() {
  if (!f_) return;
  write_header();
  std::fclose(f_);
  f_ = nullptr;
}

double AudioCapture::rms() const { return frames_ ? std::sqrt(sumsq_ / static_cast<double>(frames_ * kChannels)) : 0.0; }

std::string AudioCapture::summary() const {
  char b[200];
  std::snprintf(b, sizeof b, "audio: %.1f s delivered, %.1f s above -60 dBFS, peak %.4f, rms %.5f", static_cast<double>(frames_) / kRate,
                audible_seconds(), static_cast<double>(peak_), rms());
  return b;
}

}  // namespace ps3rt
