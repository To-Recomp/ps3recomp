// cellAtrac stream bookkeeping through the HLE call path: what the game is told to write and where it reads from, with and without a loop.
// The file is a hand-built ATRAC3+ RIFF header followed by frames that are not valid audio (the decoder answers silence and flags an internal
// error): the buffer, position and error semantics do not depend on the audio. Expected values are computed by hand from the header.
#include <cstring>
#include <vector>

#include "fixture.hpp"
#include "libs.hpp"

using namespace ps3rt;

namespace {

using Bytes = std::vector<uint8_t>;
void put16(Bytes& b, uint32_t v) { b.push_back(uint8_t(v)); b.push_back(uint8_t(v >> 8)); }
void put32(Bytes& b, uint32_t v) { put16(b, v & 0xFFFF); put16(b, v >> 16); }
void tag(Bytes& b, const char* t) { b.insert(b.end(), t, t + 4); }
Bytes chunk(const char* id, const Bytes& body) {
  Bytes c;
  tag(c, id);
  put32(c, uint32_t(body.size()));
  c.insert(c.end(), body.begin(), body.end());
  if (body.size() & 1) c.push_back(0);
  return c;
}

constexpr u32 kAlign = 0x178;  // bytes per frame of a stereo 44.1 kHz stream

// RIFF/WAVE: fmt (0x0270, stereo, 44100 Hz), optional smpl loop (sample positions), data of `frames` frames; frame n is filled with the byte n.
Bytes make_at3(u32 frames, bool loop, u32 loop_start, u32 loop_end, u32* header_size) {
  Bytes fmt;
  put16(fmt, 0x0270); put16(fmt, 2); put32(fmt, 44100); put32(fmt, 11025); put16(fmt, kAlign); put16(fmt, 0); put16(fmt, 14);
  put32(fmt, 0); for (int i = 0; i < 10; i++) fmt.push_back(0);
  Bytes smpl;
  if (loop) {
    for (int i = 0; i < 7; i++) put32(smpl, 0);
    put32(smpl, 1); put32(smpl, 0); put32(smpl, 0); put32(smpl, 0); put32(smpl, loop_start); put32(smpl, loop_end); put32(smpl, 0); put32(smpl, 0);
  }
  Bytes body;
  tag(body, "WAVE");
  Bytes c = chunk("fmt ", fmt);
  body.insert(body.end(), c.begin(), c.end());
  if (loop) { c = chunk("smpl", smpl); body.insert(body.end(), c.begin(), c.end()); }
  tag(body, "data"); put32(body, frames * kAlign);
  Bytes r;
  tag(r, "RIFF"); put32(r, uint32_t(body.size() + frames * kAlign));
  r.insert(r.end(), body.begin(), body.end());
  *header_size = uint32_t(r.size());
  for (u32 n = 0; n < frames; n++) r.insert(r.end(), kAlign, uint8_t(n));
  return r;
}

}  // namespace

int main() {
  TestRuntime t("atrac");
  Memory& m = t.mem();
  auto x = t.make_ctx();

  constexpr u32 kOkErr = 0;
  const u32 NODATA = 0x80610332, ALLDECODED = 0x80610331, TOOBIG = 0x80610342, UNSET_LOOP = 0x80610361, NONEED2 = 0x80610351;

  // ---- no loop: 6 frames in a buffer that holds the header and 3 frames; 2 frames given at first ----
  {
    u32 hdr = 0;
    const Bytes f = make_at3(6, false, 0, 0, &hdr);
    const u32 buf_size = hdr + 3 * kAlign;
    const ea_t handle = t.alloc(512), buf = t.alloc(buf_size), work = t.alloc(16), out = t.alloc(2048 * 2 * 4);
    const ea_t wptr = t.alloc(4), wbyte = t.alloc(4), rpos = t.alloc(4), nsamp = t.alloc(4), fin = t.alloc(4), remain = t.alloc(4), val = t.alloc(4);
    m.write(buf, f.data(), hdr + 2 * kAlign);

    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAtracSetDataAndGetMemSize", handle, buf, hdr + 2 * kAlign, buf_size, work)), kOkErr);
    CHECK(m.r32(work) != 0);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAtracCreateDecoderExt", handle, t.alloc(0x2000), 0, 0)), kOkErr);

    // the buffer is the header and 3 frames big and holds the header and 2 frames: the next file byte is right after the given bytes and the
    // contiguous room up to the end of the buffer is one frame
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAtracGetStreamDataInfo", handle, wptr, wbyte, rpos)), kOkErr);
    CHECK_EQ(m.r32(wptr), buf + hdr + 2 * kAlign);
    CHECK_EQ(m.r32(wbyte), kAlign);
    CHECK_EQ(m.r32(rpos), hdr + 2 * kAlign);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAtracGetVacantSize", handle, val)), kOkErr);
    CHECK_EQ(m.r32(val), hdr + kAlign);  // the header is not stream data: room for it and the one free frame
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAtracAddStreamData", handle, kAlign + 1)), TOOBIG);

    // two frames decode, the third is not there yet
    for (int n = 0; n < 2; n++) {
      CHECK_EQ(static_cast<u32>(t.hle(x, "cellAtracDecode", handle, out, nsamp, fin, remain)), kOkErr);
      CHECK_EQ(m.r32(nsamp), 2048u);
      CHECK_EQ(m.r32(fin), 0u);
    }
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAtracDecode", handle, out, nsamp, fin, remain)), NODATA);

    // the game writes the third frame, which ends exactly at the end of the buffer: the stream continues at the file offset after it and the
    // write pointer wraps to the start of the buffer; the room is what the two decoded frames and the header left (hdr + 2 frames)
    m.write(m.r32(wptr), f.data() + hdr + 2 * kAlign, kAlign);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAtracAddStreamData", handle, kAlign)), kOkErr);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAtracGetStreamDataInfo", handle, wptr, wbyte, rpos)), kOkErr);
    CHECK_EQ(m.r32(rpos), hdr + 3 * kAlign);
    CHECK_EQ(m.r32(wptr), buf);
    CHECK_EQ(m.r32(wbyte), hdr + 2 * kAlign);
    // the third frame (it ends at the end of the buffer) decodes; nothing unread is left, all the buffer is free, up to the end of the data
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAtracDecode", handle, out, nsamp, fin, remain)), kOkErr);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAtracGetStreamDataInfo", handle, wptr, wbyte, rpos)), kOkErr);
    CHECK_EQ(m.r32(rpos), hdr + 3 * kAlign);
    CHECK_EQ(m.r32(wbyte), 3 * kAlign);  // 3 frames of the file are left

    // no loop in the file
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAtracGetLoopInfo", handle, val, nsamp)), UNSET_LOOP);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAtracSetLoopNum", handle, 1)), UNSET_LOOP);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAtracGetSecondBufferInfo", handle, val, nsamp)), NONEED2);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAtracGetChannel", handle, val)), kOkErr);
    CHECK_EQ(m.r32(val), 2u);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAtracGetMaxSample", handle, val)), kOkErr);
    CHECK_EQ(m.r32(val), 2048u);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAtracDeleteDecoder", handle)), kOkErr);
  }

  // ---- all of a 3 frame file in memory: the last frame sets the finish flag, then nothing is left ----
  {
    u32 hdr = 0;
    const Bytes f = make_at3(3, false, 0, 0, &hdr);
    const ea_t handle = t.alloc(512), buf = t.alloc(static_cast<u32>(f.size())), work = t.alloc(16), out = t.alloc(2048 * 2 * 4);
    const ea_t nsamp = t.alloc(4), fin = t.alloc(4), remain = t.alloc(4);
    m.write(buf, f.data(), f.size());
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAtracSetDataAndGetMemSize", handle, buf, static_cast<u32>(f.size()), static_cast<u32>(f.size()), work)), kOkErr);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAtracCreateDecoderExt", handle, t.alloc(0x2000), 0, 0)), kOkErr);
    for (int n = 0; n < 3; n++) {
      CHECK_EQ(static_cast<u32>(t.hle(x, "cellAtracDecode", handle, out, nsamp, fin, remain)), kOkErr);
      CHECK_EQ(m.r32(fin), n == 2 ? 1u : 0u);
      CHECK_EQ(static_cast<s32>(m.r32(remain)), -2);  // the whole stream data is in memory, no loop
    }
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAtracDecode", handle, out, nsamp, fin, remain)), ALLDECODED);
  }

  // ---- a loop over frames 1..2 of a 5 frame file (samples 2048 .. 3 * 2048 - 1): after the supply reaches the end of frame 2 the file
  //      position goes back to the start of frame 1 for as many times as loops remain ----
  {
    u32 hdr = 0;
    const Bytes f = make_at3(5, true, 2048, 3 * 2048 - 1, &hdr);
    const u32 buf_size = hdr + 5 * kAlign;
    const ea_t handle = t.alloc(512), buf = t.alloc(buf_size), work = t.alloc(16);
    const ea_t wptr = t.alloc(4), wbyte = t.alloc(4), rpos = t.alloc(4), val = t.alloc(4), status = t.alloc(4);
    m.write(buf, f.data(), hdr);  // the header only
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAtracSetDataAndGetMemSize", handle, buf, hdr, buf_size, work)), kOkErr);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAtracCreateDecoderExt", handle, t.alloc(0x2000), 0, 0)), kOkErr);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAtracGetLoopInfo", handle, val, status)), kOkErr);
    CHECK_EQ(m.r32(val), 0u);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAtracSetLoopNum", handle, 1)), kOkErr);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAtracGetLoopInfo", handle, val, status)), kOkErr);
    CHECK_EQ(m.r32(val), 1u);
    CHECK_EQ(m.r32(status), 1u);

    // frames 0..2 are the first pass: the supply stops after frame 2 (the end of the loop region), 3 frames at most
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAtracGetStreamDataInfo", handle, wptr, wbyte, rpos)), kOkErr);
    CHECK_EQ(m.r32(rpos), hdr);
    CHECK_EQ(m.r32(wbyte), 3 * kAlign);
    m.write(m.r32(wptr), f.data() + hdr, 3 * kAlign);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAtracAddStreamData", handle, 3 * kAlign)), kOkErr);
    // one loop remains: the next byte is the start of frame 1, and the loop count went to 0
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAtracGetStreamDataInfo", handle, wptr, wbyte, rpos)), kOkErr);
    CHECK_EQ(m.r32(rpos), hdr + kAlign);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAtracGetLoopInfo", handle, val, status)), kOkErr);
    CHECK_EQ(m.r32(val), 0u);
    CHECK_EQ(m.r32(status), 0u);
    CHECK_EQ(m.r32(wbyte), 2 * kAlign);  // buffer room: 5 frames of room, 3 unread
    m.write(m.r32(wptr), f.data() + hdr + kAlign, 2 * kAlign);
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAtracAddStreamData", handle, 2 * kAlign)), kOkErr);
    // after the second pass of the loop region the rest of the file follows: frames 3 and 4, in the room the 5 unread frames left (the header's)
    CHECK_EQ(static_cast<u32>(t.hle(x, "cellAtracGetStreamDataInfo", handle, wptr, wbyte, rpos)), kOkErr);
    CHECK_EQ(m.r32(rpos), hdr + 3 * kAlign);
    CHECK_EQ(m.r32(wbyte), hdr);
  }

  return TEST_RESULT();
}
