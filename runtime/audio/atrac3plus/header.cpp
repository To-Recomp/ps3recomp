// RIFF/WAVE header parser for ATRAC3+ streams (.at3 / .wav).
#include <cstring>

#include "atrac3plus.hpp"

namespace ps3rt::atrac3p {

namespace {

constexpr uint16_t kTagAtrac = 0x0270;
constexpr uint16_t kTagExtensible = 0xFFFE;
// E923AABF-CB58-4471-A119-FFFA01E4CE62 in WAVEFORMATEXTENSIBLE (little endian fields) byte order.
constexpr uint8_t kAtrac3pGuid[16] = {0xBF, 0xAA, 0x23, 0xE9, 0x58, 0xCB, 0x71, 0x44, 0xA1, 0x19, 0xFF, 0xFA, 0x01, 0xE4, 0xCE, 0x62};

uint16_t rd16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t rd32(const uint8_t* p) { return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24); }

}  // namespace

bool parse_header(const uint8_t* data, size_t size, StreamInfo& out) {
  if (!data || size < 12 || std::memcmp(data, "RIFF", 4) || std::memcmp(data + 8, "WAVE", 4)) return false;

  StreamInfo info;
  bool have_fmt = false, have_data = false;
  uint64_t pos = 12;
  while (pos + 8 <= size) {
    const uint8_t* ck = data + pos;
    const uint64_t len = rd32(ck + 4);
    const uint8_t* body = ck + 8;
    const uint64_t body_pos = pos + 8;
    const uint64_t avail = body_pos <= size ? size - body_pos : 0;  // bytes of the body present in the buffer

    if (!std::memcmp(ck, "fmt ", 4)) {
      // the format fields have to be complete in the buffer
      if (len < 16 || avail < len) return false;
      const uint16_t tag = rd16(body);
      info.channels = rd16(body + 2);
      info.sample_rate = rd32(body + 4);
      info.block_align = rd16(body + 12);
      const uint8_t* extra = nullptr;  // codec specific bytes
      size_t extra_len = 0;
      if (tag == kTagAtrac) {
        if (len >= 18) {
          const size_t cb = rd16(body + 16);
          extra = body + 18;
          extra_len = cb < len - 18 ? cb : len - 18;
        }
      } else if (tag == kTagExtensible) {
        if (len < 40 || rd16(body + 16) < 22 || std::memcmp(body + 24, kAtrac3pGuid, 16)) return false;
        const size_t cb = rd16(body + 16);
        const size_t room = len - 40;
        extra = body + 40;
        extra_len = cb - 22 < room ? cb - 22 : room;
      } else {
        return false;
      }
      info.codec_param = extra_len >= 4 ? rd32(extra) : 0;
      if (info.channels < 1 || info.channels > 8 || !info.sample_rate || !info.block_align) return false;
      have_fmt = true;
    } else if (!std::memcmp(ck, "fact", 4)) {
      if (len >= 4 && avail >= 4) info.total_samples = rd32(body);
    } else if (!std::memcmp(ck, "smpl", 4)) {
      // 36 byte sampler header (the loop count is its 8th word), then 24 byte loop records: id, type, start, end, fraction, play count
      if (len >= 60 && avail >= 60 && rd32(body + 28) > 0) {
        info.has_loop = true;
        info.loop_start = rd32(body + 36 + 8);
        info.loop_end = rd32(body + 36 + 12);
      }
    } else if (!std::memcmp(ck, "data", 4)) {
      if (!have_fmt) return false;
      info.data_offset = static_cast<uint32_t>(body_pos);
      info.data_size = static_cast<uint32_t>(len);
      have_data = true;
    }

    if (have_data && std::memcmp(ck, "data", 4) == 0) {
      // chunks after the audio (fact/smpl are sometimes stored there) are only read when they are in the buffer
      if (body_pos + len > size) break;
    }
    pos = body_pos + len + (len & 1);
  }

  if (!have_fmt || !have_data) return false;
  out = info;
  return true;
}

}  // namespace ps3rt::atrac3p
