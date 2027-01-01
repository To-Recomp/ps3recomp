// ATRAC3+ decoder: header parser on hand-built RIFF headers, robustness on random frames, and (when the disc file is
// present) bit accuracy against FFmpeg's decoder over a whole stream.
//
// The decode test reads PS3RT_ATRAC3P_SAMPLE (default: the Tales of Xillia SND0.AT3 on this workstation) and skips itself when
// the file is missing. The reference is PS3RT_ATRAC3P_REF (s16le PCM of `ffmpeg -i <file> -f s16le -acodec pcm_s16le`), or, when
// that is unset and ffmpeg is installed, generated into the temp directory at test time. No game data is stored in the repository.
#include <chrono>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "../runtime/tests/check.hpp"
#include "atrac3plus/atrac3plus.hpp"

using namespace ps3rt::atrac3p;

namespace {

using Bytes = std::vector<uint8_t>;

void put16(Bytes& b, uint32_t v) {
  b.push_back(uint8_t(v));
  b.push_back(uint8_t(v >> 8));
}
void put32(Bytes& b, uint32_t v) {
  put16(b, v & 0xFFFF);
  put16(b, v >> 16);
}
void tag(Bytes& b, const char* t) { b.insert(b.end(), t, t + 4); }

// A chunk: id, size, body, pad byte for odd sizes.
Bytes chunk(const char* id, const Bytes& body) {
  Bytes c;
  tag(c, id);
  put32(c, uint32_t(body.size()));
  c.insert(c.end(), body.begin(), body.end());
  if (body.size() & 1) c.push_back(0);
  return c;
}
Bytes fmt_plain(uint16_t ch, uint32_t rate, uint16_t align, uint32_t param) {
  Bytes b;
  put16(b, 0x0270);
  put16(b, ch);
  put32(b, rate);
  put32(b, rate / 4);  // average bytes per second, unused
  put16(b, align);
  put16(b, 0);
  put16(b, 14);  // cbSize
  put32(b, param);
  for (int i = 0; i < 10; i++) b.push_back(0);
  return chunk("fmt ", b);
}
Bytes fmt_ext(uint16_t ch, uint32_t rate, uint16_t align, uint32_t param, bool good_guid = true) {
  static const uint8_t guid[16] = {0xBF, 0xAA, 0x23, 0xE9, 0x58, 0xCB, 0x71, 0x44, 0xA1, 0x19, 0xFF, 0xFA, 0x01, 0xE4, 0xCE, 0x62};
  Bytes b;
  put16(b, 0xFFFE);
  put16(b, ch);
  put32(b, rate);
  put32(b, rate / 4);
  put16(b, align);
  put16(b, 0);
  put16(b, 34);  // cbSize
  put16(b, 0x0800);
  put32(b, 3);  // channel mask
  for (int i = 0; i < 16; i++) b.push_back(good_guid ? guid[i] : uint8_t(i));
  put32(b, param);
  for (int i = 0; i < 8; i++) b.push_back(0);
  return chunk("fmt ", b);
}
Bytes fact(uint32_t samples) {
  Bytes b;
  put32(b, samples);
  put32(b, 0);
  put32(b, 0);
  return chunk("fact", b);
}
Bytes smpl(uint32_t start, uint32_t end) {
  Bytes b;
  for (int i = 0; i < 7; i++) put32(b, 0);
  put32(b, 1);  // number of loops
  put32(b, 0);  // sampler data size
  put32(b, 0);  // loop id
  put32(b, 0);  // type
  put32(b, start);
  put32(b, end);
  put32(b, 0);
  put32(b, 0);
  return chunk("smpl", b);
}
Bytes riff(const std::vector<Bytes>& chunks) {
  Bytes body;
  tag(body, "WAVE");
  for (const Bytes& c : chunks) body.insert(body.end(), c.begin(), c.end());
  Bytes r;
  tag(r, "RIFF");
  put32(r, uint32_t(body.size()));
  r.insert(r.end(), body.begin(), body.end());
  return r;
}
Bytes data_chunk(size_t n) { return chunk("data", Bytes(n, 0x5A)); }

void test_parse_header() {
  StreamInfo si;

  // plain 0x0270 fmt followed by data: the offset is the byte after the 8 byte data chunk header
  Bytes f = riff({fmt_plain(2, 44100, 0x178, 0x1234), data_chunk(0x400)});
  CHECK(parse_header(f.data(), f.size(), si));
  CHECK_EQ(si.sample_rate, 44100u);
  CHECK_EQ(si.channels, 2u);
  CHECK_EQ(si.block_align, 0x178u);
  CHECK_EQ(si.codec_param, 0x1234u);
  CHECK_EQ(si.data_size, 0x400u);
  CHECK_EQ(si.data_offset, f.size() - 0x400);
  CHECK_EQ(si.total_samples, 0u);
  CHECK(!si.has_loop);
  // only the header is needed: truncating inside the data chunk body still parses, with the same layout
  Bytes cut(f.begin(), f.begin() + (f.size() - 0x400) + 16);
  StreamInfo si2;
  CHECK(parse_header(cut.data(), cut.size(), si2));
  CHECK_EQ(si2.data_offset, si.data_offset);
  CHECK_EQ(si2.data_size, 0x400u);
  // cut inside the data chunk header: incomplete
  CHECK(!parse_header(cut.data(), f.size() - 0x400 - 3, si2));

  // WAVE_FORMAT_EXTENSIBLE with the ATRAC3+ GUID, fact and smpl (odd sized chunk in front to check the padding)
  Bytes odd = chunk("junk", Bytes(5, 1));
  f = riff({odd, fmt_ext(6, 48000, 0x2B0, 0x55480001), fact(4775936), smpl(1000, 4000000), data_chunk(0x1000)});
  CHECK(parse_header(f.data(), f.size(), si));
  CHECK_EQ(si.sample_rate, 48000u);
  CHECK_EQ(si.channels, 6u);
  CHECK_EQ(si.block_align, 0x2B0u);
  CHECK_EQ(si.codec_param, 0x55480001u);
  CHECK_EQ(si.total_samples, 4775936u);
  CHECK(si.has_loop);
  CHECK_EQ(si.loop_start, 1000u);
  CHECK_EQ(si.loop_end, 4000000u);
  CHECK_EQ(si.data_size, 0x1000u);
  CHECK_EQ(si.data_offset, f.size() - 0x1000);

  // extensible with another GUID is not ATRAC3+
  f = riff({fmt_ext(2, 48000, 0x2B0, 0, false), data_chunk(64)});
  CHECK(!parse_header(f.data(), f.size(), si));

  // no data chunk: not a complete header
  f = riff({fmt_plain(2, 44100, 0x178, 0), fact(1000)});
  CHECK(!parse_header(f.data(), f.size(), si));
  // no fmt chunk before the data
  f = riff({data_chunk(64)});
  CHECK(!parse_header(f.data(), f.size(), si));
  // not a RIFF/WAVE file, too short, wrong format tag, zero block_align
  Bytes bad = riff({fmt_plain(2, 44100, 0x178, 0), data_chunk(8)});
  bad[8] = 'X';
  CHECK(!parse_header(bad.data(), bad.size(), si));
  CHECK(!parse_header(bad.data(), 11, si));
  f = riff({fmt_plain(2, 44100, 0x178, 0), data_chunk(8)});
  f[20] = 0x01;  // format tag 0x0001 (PCM)
  CHECK(!parse_header(f.data(), f.size(), si));
  f = riff({fmt_plain(2, 44100, 0, 0), data_chunk(8)});
  CHECK(!parse_header(f.data(), f.size(), si));
  // smpl without loops leaves has_loop clear
  Bytes noloop = smpl(0, 0);
  noloop[8 + 28] = 0;
  f = riff({fmt_plain(1, 44100, 0x100, 0), noloop, data_chunk(8)});
  CHECK(parse_header(f.data(), f.size(), si));
  CHECK(!si.has_loop);
}

// Random bytes are (almost always) corrupt frames: the decoder must neither crash nor read outside the frame, and a failed frame is silence.
void test_random_frames() {
  uint32_t rng = 0x12345678;
  auto next = [&] {
    rng = rng * 1664525u + 1013904223u;
    return rng >> 24;
  };
  for (uint16_t ch : {1, 2, 3, 4, 6, 7, 8}) {
    StreamInfo si;
    si.channels = ch;
    si.sample_rate = 48000;
    si.block_align = 0x2B0;
    Decoder dec;
    CHECK(dec.init(si));
    std::vector<int16_t> out(size_t(kFrameSamples) * ch, 1);
    std::vector<uint8_t> frame(si.block_align);
    for (int n = 0; n < 400; n++) {
      for (auto& b : frame) b = uint8_t(next());
      frame[0] &= 0x7F;  // start bit zero so that more of the parser is reached
      const bool ok = dec.decode_frame(frame.data(), frame.size(), out.data());
      if (!ok)
        for (int16_t v : out) CHECK_EQ(v, 0);
    }
  }
  StreamInfo si;
  si.channels = 5;
  si.block_align = 100;
  Decoder dec;
  CHECK(!dec.init(si));  // no 5 channel layout
  si.channels = 2;
  si.block_align = 0;
  CHECK(!dec.init(si));
}

bool read_file(const std::string& path, Bytes& out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return true;
}

void test_decode_sample() {
  const char* env = std::getenv("PS3RT_ATRAC3P_SAMPLE");
  const std::string path = env ? env : "/mnt/library/games/Tales of/Xillia/PS3/EUR/BLES01815-[Tales of Xillia UNDUB]/PS3_GAME/SND0.AT3";
  Bytes file;
  if (!read_file(path, file)) {
    std::printf("atrac3p: decode test skipped (no %s)\n", path.c_str());
    return;
  }
  StreamInfo si;
  CHECK(parse_header(file.data(), file.size(), si));
  CHECK(si.channels >= 1);
  CHECK(si.block_align > 0);
  if (!si.block_align || si.data_offset >= file.size()) return;
  const size_t frames = std::min<size_t>(si.data_size, file.size() - si.data_offset) / si.block_align;
  std::printf("atrac3p: %s: %u Hz, %u ch, block_align %u, %zu frames, fact %llu samples, loop %d [%u,%u]\n", path.c_str(), si.sample_rate,
              si.channels, si.block_align, frames, static_cast<unsigned long long>(si.total_samples), si.has_loop ? 1 : 0, si.loop_start,
              si.loop_end);

  Decoder dec;
  CHECK(dec.init(si));
  const size_t per_frame = size_t(kFrameSamples) * si.channels;
  std::vector<int16_t> pcm(frames * per_frame);
  size_t bad = 0;
  const auto t0 = std::chrono::steady_clock::now();
  for (size_t i = 0; i < frames; i++)
    if (!dec.decode_frame(&file[si.data_offset + i * si.block_align], si.block_align, &pcm[i * per_frame])) ++bad;
  const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  std::printf("atrac3p: decoded %zu frames in %.3f s = %.0f frames/s (%.1fx real time), %zu corrupt\n", frames, secs, frames / secs,
              frames * 2048.0 / si.sample_rate / secs, bad);
  CHECK_EQ(bad, size_t(0));

  // reset() restores the initial state: the first frames decode identically again
  {
    dec.reset();
    std::vector<int16_t> again(per_frame * 4);
    for (size_t i = 0; i < 4; i++) CHECK(dec.decode_frame(&file[si.data_offset + i * si.block_align], si.block_align, &again[i * per_frame]));
    CHECK(std::memcmp(again.data(), pcm.data(), again.size() * sizeof(int16_t)) == 0);
  }
  // a frame with the start bit set is rejected and gives silence
  {
    Bytes frame(&file[si.data_offset], &file[si.data_offset] + si.block_align);
    frame[0] |= 0x80;
    std::vector<int16_t> out(per_frame, 7);
    CHECK(!dec.decode_frame(frame.data(), frame.size(), out.data()));
    for (int16_t v : out) CHECK_EQ(v, 0);
  }

  // reference from FFmpeg
  std::string ref_path;
  bool generated = false;
  if (const char* r = std::getenv("PS3RT_ATRAC3P_REF")) {
    ref_path = r;
  } else {
#ifndef _WIN32
    ref_path = (std::filesystem::temp_directory_path() / "ps3rt_atrac3p_ref.pcm").string();
    const std::string cmd = "ffmpeg -v error -y -i '" + path + "' -f s16le -acodec pcm_s16le '" + ref_path + "' 2>/dev/null";
    generated = std::system(cmd.c_str()) == 0;
    if (!generated) ref_path.clear();
#endif
  }
  Bytes refb;
  if (ref_path.empty() || !read_file(ref_path, refb)) {
    std::printf("atrac3p: reference comparison skipped (no ffmpeg, set PS3RT_ATRAC3P_REF)\n");
    return;
  }
  const size_t ref_n = refb.size() / 2;
  std::vector<int16_t> ref(ref_n);
  std::memcpy(ref.data(), refb.data(), ref_n * 2);
  if (generated) std::filesystem::remove(ref_path);

  // FFmpeg's output starts at the first decoded frame (no encoder delay is skipped for a .at3 file), so the streams are aligned at sample 0.
  const size_t n = std::min(ref_n, pcm.size());
  std::printf("atrac3p: reference %zu samples, ours %zu\n", ref_n, pcm.size());
  CHECK(ref_n + per_frame >= pcm.size() && pcm.size() + per_frame >= ref_n);
  int max_diff = 0;
  size_t over1 = 0, over2 = 0, first_bad = 0;
  uint64_t sumsq = 0;
  for (size_t i = 0; i < n; i++) {
    const int d = std::abs(int(pcm[i]) - int(ref[i]));
    if (d > max_diff) max_diff = d;
    if (d > 1) ++over1;
    if (d > 2) {
      if (!over2) first_bad = i;
      ++over2;
    }
    sumsq += uint64_t(d) * d;
  }
  std::printf("atrac3p: vs ffmpeg over %zu samples: max |diff| = %d LSB, samples off by >1: %zu, >2: %zu (first at %zu), rms diff %.4f\n", n, max_diff,
              over1, over2, first_bad, std::sqrt(double(sumsq) / double(n)));
  CHECK(max_diff <= 2);
}

}  // namespace

int main() {
  test_parse_header();
  test_random_frames();
  test_decode_sample();
  return TEST_RESULT();
}
