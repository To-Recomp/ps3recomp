// ATRAC3+ decoder: RIFF/WAVE header parser and a frame decoder (port of FFmpeg's libavcodec/atrac3plus*).
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

namespace ps3rt::atrac3p {

constexpr int kFrameSamples = 2048;  // samples per channel in one decoded frame

struct StreamInfo {
  uint32_t sample_rate = 0;
  uint16_t channels = 0;
  uint16_t block_align = 0;  // bytes per coded frame
  uint32_t data_offset = 0;  // file offset of the first frame
  uint32_t data_size = 0;    // bytes of the data chunk as declared in the header
  uint64_t total_samples = 0;  // per channel, from the fact chunk, 0 if absent
  uint32_t loop_start = 0, loop_end = 0;  // sample positions from the first smpl loop, loop_end inclusive as stored
  bool has_loop = false;
  uint32_t codec_param = 0;  // first 32 bits of the codec specific data of the fmt chunk (after the GUID for WAVE_FORMAT_EXTENSIBLE); not needed by the decoder
};

// Parses a RIFF/WAVE ATRAC3+ header: fmt chunk with format tag 0x0270 or WAVE_FORMAT_EXTENSIBLE carrying the ATRAC3+ GUID,
// optional fact and smpl chunks, and the data chunk. `size` is the number of file bytes available; returns false when the
// header (up to and including the data chunk header) is not complete in that range or is not ATRAC3+.
bool parse_header(const uint8_t* data, size_t size, StreamInfo& out);

class Decoder {
 public:
  Decoder();
  ~Decoder();
  Decoder(const Decoder&) = delete;
  Decoder& operator=(const Decoder&) = delete;

  // channels 1..8 except 5 (the layouts of FFmpeg's decoder); block_align must be non-zero.
  bool init(const StreamInfo& info);
  // seek / loop restart: clears the overlap state
  void reset();
  // Decodes one frame (`size` bytes, normally block_align). Writes kFrameSamples samples per channel, interleaved,
  // signed 16 bit rounded and clipped, into out (kFrameSamples * channels). Returns false on a corrupt frame; out is then silence.
  bool decode_frame(const uint8_t* frame, size_t size, int16_t* out);
  // Same, interleaved float in [-1, 1] (not clipped).
  bool decode_frame_float(const uint8_t* frame, size_t size, float* out);

  int channels() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace ps3rt::atrac3p
