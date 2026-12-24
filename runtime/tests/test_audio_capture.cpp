// AudioCapture: the WAV header and the statistics, with values computed by hand.
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <vector>

#include "check.hpp"
#include "ps3rt/audio_capture.hpp"

using namespace ps3rt;

static u32 rd32(const unsigned char* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<u32>(p[3]) << 24); }

int main() {
  const std::string path = (std::filesystem::temp_directory_path() / "ps3rt_audio_capture_test.wav").string();
  {
    AudioCapture cap;
    std::string err;
    CHECK(cap.open(path, err));
    // 256 frames of silence, then 256 frames alternating +0.5 / -0.5 on both channels: peak 0.5, rms over all 1024 samples
    // = sqrt(512 * 0.25 / 1024) = sqrt(0.125) = 0.353553.
    std::vector<float> silence(512, 0.0f), tone(512);
    for (size_t i = 0; i < tone.size(); ++i) tone[i] = (i / 2) % 2 ? -0.5f : 0.5f;
    cap.add(silence.data(), 256);
    cap.add(tone.data(), 256);
    CHECK_EQ(cap.frames(), 512ull);
    CHECK(cap.peak() == 0.5f);
    CHECK(std::fabs(cap.rms() - 0.353553) < 1e-5);
    CHECK_EQ(static_cast<u64>(cap.audible_seconds() * 48000 + 0.5), 256ull);  // only the second block is above -60 dBFS
    cap.close();
  }
  std::FILE* f = std::fopen(path.c_str(), "rb");
  CHECK(f != nullptr);
  if (f) {
    unsigned char h[44];
    CHECK_EQ(std::fread(h, 1, 44, f), 44u);
    CHECK(std::memcmp(h, "RIFF", 4) == 0 && std::memcmp(h + 8, "WAVEfmt ", 8) == 0 && std::memcmp(h + 36, "data", 4) == 0);
    CHECK_EQ(rd32(h + 4), 36u + 512 * 8);   // 512 frames x 2 channels x 4 bytes
    CHECK_EQ(rd32(h + 24), 48000u);
    CHECK_EQ(rd32(h + 28), 48000u * 8);
    CHECK_EQ(rd32(h + 40), 512u * 8);
    float first[2];
    std::fseek(f, 44 + 256 * 8, SEEK_SET);   // first frame of the tone block
    CHECK_EQ(std::fread(first, 4, 2, f), 2u);
    CHECK(first[0] == 0.5f && first[1] == 0.5f);
    std::fseek(f, 0, SEEK_END);
    CHECK_EQ(static_cast<u64>(std::ftell(f)), 44u + 512 * 8);
    std::fclose(f);
  }
  std::filesystem::remove(path);
  return TEST_RESULT();
}
