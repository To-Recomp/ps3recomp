// cellAtrac: the ATRAC3+ library (libatrac3plus) on top of the built-in decoder (runtime/audio/atrac3plus).
//
// The game owns a buffer (CellAtracHandle is only a key here: the 512 bytes of the guest handle are not used) that starts with the first bytes of
// an AT3 file and is refilled as frames are consumed. The bytes the game has put into the buffer form a *virtual stream*: byte v of it sits at
// buffer offset v % size. The file offset the game has to read next (`readPosition`) follows the file, and jumps back to the loop start when the
// loop region has been supplied and loops remain. The decoder takes one frame at a time from the front of that stream.
#include <algorithm>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>

#include "atrac3plus/atrac3plus.hpp"
#include "libs.hpp"

namespace ps3rt {
namespace {

constexpr u32 CELL_ATRAC_ERROR_READSIZE_OVER_BUFFER = 0x80610311, CELL_ATRAC_ERROR_UNKNOWN_FORMAT = 0x80610312,
              CELL_ATRAC_ERROR_READSIZE_IS_TOO_SMALL = 0x80610313, CELL_ATRAC_ERROR_NO_DECODER = 0x80610321, CELL_ATRAC_ERROR_UNSET_DATA = 0x80610322,
              CELL_ATRAC_ERROR_DECODER_WAS_CREATED = 0x80610323, CELL_ATRAC_ERROR_ALLDATA_WAS_DECODED = 0x80610331,
              CELL_ATRAC_ERROR_NODATA_IN_BUFFER = 0x80610332, CELL_ATRAC_ERROR_NONEED_SECOND_BUFFER = 0x80610351,
              CELL_ATRAC_ERROR_UNSET_LOOP_NUM = 0x80610361, CELL_ATRAC_ERROR_ADD_DATA_IS_TOO_BIG = 0x80610342;
constexpr s32 CELL_ATRAC_NONLOOP_STREAM_DATA_IS_ON_MEMORY = -2, CELL_ATRAC_LOOP_STREAM_DATA_IS_ON_MEMORY = -3;
constexpr u32 kWorkMemBytes = 0x2000;  // what SetDataAndGetMemSize asks the game to provide: this library keeps its state on the host

struct AtracObj {
  atrac3p::StreamInfo info;
  atrac3p::Decoder dec;
  bool created = false;
  ea_t buf = 0;
  u32 buf_size = 0;
  u64 supplied = 0, consumed = 0;  // virtual stream bytes written into / taken out of the buffer
  u64 file_next = 0;               // file offset of the next byte the game has to supply
  u64 data_end = 0;                // file offset of the end of the data
  u64 loop_start_off = 0;          // file offset of the first frame of the loop
  u64 loop_end_off = 0;            // file offset of the end of the last frame of the loop
  s32 loop_num = 0;                // loops still to play (negative: forever)
  bool has_loop = false;
  bool finished = false;           // the last frame has been decoded
  s32 internal_error = 0;
};

std::mutex g_m;
std::map<ea_t, std::shared_ptr<AtracObj>> g_objs;

std::shared_ptr<AtracObj> find(ea_t h) {
  std::lock_guard<std::mutex> lk(g_m);
  auto it = g_objs.find(h);
  return it == g_objs.end() ? nullptr : it->second;
}

u64 vacant(const AtracObj& o) { return o.buf_size - (o.supplied - o.consumed); }
bool looping(const AtracObj& o) { return o.has_loop && o.loop_num != 0; }
// Where the supply of the file ends at the moment: at the end of the loop region while loops remain, else at the end of the data.
u64 supply_end(const AtracObj& o) { return looping(o) ? o.loop_end_off : o.data_end; }
// The stream plays the file from the start to the end of the loop region, then (while loops remain) the loop region again, then the rest.
void normalise_next(AtracObj& o) {
  if (looping(o) && o.file_next == o.loop_end_off) {
    o.file_next = o.loop_start_off;
    if (o.loop_num > 0) o.loop_num--;
  }
}
// What the game may write now: the room in the buffer, up to its end (the ring wraps there) and up to the next jump of the file position.
u64 writable(const AtracObj& o) {
  const u64 end = supply_end(o), to_end_of_data = o.file_next < end ? end - o.file_next : 0;
  return std::min({vacant(o), static_cast<u64>(o.buf_size - o.supplied % o.buf_size), to_end_of_data});
}

u64 cellAtracSetDataAndGetMemSize(Args& a) {
  // (handle, buffer, readByte, bufferByte, u32* workMemByte)
  const ea_t h = a.ptr(0), buf = a.ptr(1);
  const u32 read_byte = a.u32_(2), buffer_byte = a.u32_(3);
  if (!h || !buf || !a.ptr(4) || !a.mem.is_mapped(a.ptr(4), 4)) return R(CELL_EFAULT);
  if (read_byte > buffer_byte) return R(CELL_ATRAC_ERROR_READSIZE_OVER_BUFFER);
  if (!a.mem.is_mapped(buf, read_byte)) return R(CELL_EFAULT);
  auto o = std::make_shared<AtracObj>();
  if (!atrac3p::parse_header(a.mem.base() + buf, read_byte, o->info)) {
    // a RIFF file whose header is not complete in the bytes given is a read size problem; anything else is not an ATRAC3+ file
    const bool riff = read_byte >= 4 && std::memcmp(a.mem.base() + buf, "RIFF", 4) == 0;
    return R(riff ? CELL_ATRAC_ERROR_READSIZE_IS_TOO_SMALL : CELL_ATRAC_ERROR_UNKNOWN_FORMAT);
  }
  const atrac3p::StreamInfo& si = o->info;
  if (!si.block_align || !o->dec.init(si)) return R(CELL_ATRAC_ERROR_UNKNOWN_FORMAT);
  o->buf = buf;
  o->buf_size = buffer_byte;
  o->supplied = read_byte;
  o->consumed = si.data_offset;  // the header is not stream data
  o->data_end = static_cast<u64>(si.data_offset) + si.data_size;
  o->has_loop = si.has_loop;
  if (si.has_loop) {
    const u64 fs = atrac3p::kFrameSamples, bytes = si.block_align;
    o->loop_start_off = si.data_offset + (si.loop_start / fs) * bytes;
    o->loop_end_off = std::min(o->data_end, si.data_offset + (static_cast<u64>(si.loop_end) / fs + 1) * bytes);
  }
  o->file_next = read_byte;
  normalise_next(*o);
  {
    std::lock_guard<std::mutex> lk(g_m);
    g_objs[h] = o;
  }
  a.mem.w32(a.ptr(4), kWorkMemBytes);
  return R(CELL_OK);
}

u64 cellAtracCreateDecoderExt(Args& a) {
  // (handle, workMem, ppuThreadPriority, CellAtracExtRes*)
  auto o = find(a.ptr(0));
  if (!o) return R(CELL_ATRAC_ERROR_UNSET_DATA);
  if (o->created) return R(CELL_ATRAC_ERROR_DECODER_WAS_CREATED);
  o->created = true;
  return R(CELL_OK);
}

u64 cellAtracDeleteDecoder(Args& a) {
  std::lock_guard<std::mutex> lk(g_m);
  return R(g_objs.erase(a.ptr(0)) ? CELL_OK : CELL_ATRAC_ERROR_NO_DECODER);
}

u64 cellAtracGetStreamDataInfo(Args& a) {
  // (handle, u8** writePointer, u32* writableByte, u32* readPosition)
  auto o = find(a.ptr(0));
  if (!o || !o->created) return R(CELL_ATRAC_ERROR_NO_DECODER);
  if (!a.mem.is_mapped(a.ptr(1), 4) || !a.mem.is_mapped(a.ptr(2), 4) || !a.mem.is_mapped(a.ptr(3), 4)) return R(CELL_EFAULT);
  normalise_next(*o);
  a.mem.w32(a.ptr(1), o->buf + static_cast<u32>(o->supplied % o->buf_size));
  a.mem.w32(a.ptr(2), static_cast<u32>(writable(*o)));
  a.mem.w32(a.ptr(3), static_cast<u32>(o->file_next));
  return R(CELL_OK);
}

u64 cellAtracAddStreamData(Args& a) {
  // (handle, addByte)
  auto o = find(a.ptr(0));
  if (!o || !o->created) return R(CELL_ATRAC_ERROR_NO_DECODER);
  normalise_next(*o);
  const u64 add = a.u32_(1);
  if (add > writable(*o)) return R(CELL_ATRAC_ERROR_ADD_DATA_IS_TOO_BIG);
  o->supplied += add;
  o->file_next += add;
  normalise_next(*o);
  return R(CELL_OK);
}

u64 cellAtracGetVacantSize(Args& a) {
  auto o = find(a.ptr(0));
  if (!o || !o->created) return R(CELL_ATRAC_ERROR_NO_DECODER);
  if (!a.mem.is_mapped(a.ptr(1), 4)) return R(CELL_EFAULT);
  a.mem.w32(a.ptr(1), static_cast<u32>(vacant(*o)));
  return R(CELL_OK);
}

u64 cellAtracDecode(Args& a) {
  // (handle, float* out, u32* samples, u32* finishFlag, s32* remainFrame)
  auto o = find(a.ptr(0));
  if (!o || !o->created) return R(CELL_ATRAC_ERROR_NO_DECODER);
  const u32 ch = o->info.channels, frame_bytes = o->info.block_align;
  if (!a.mem.is_mapped(a.ptr(1), atrac3p::kFrameSamples * ch * 4) || !a.mem.is_mapped(a.ptr(2), 4) || !a.mem.is_mapped(a.ptr(3), 4) ||
      !a.mem.is_mapped(a.ptr(4), 4))
    return R(CELL_EFAULT);
  if (o->finished) return R(CELL_ATRAC_ERROR_ALLDATA_WAS_DECODED);
  if (o->supplied - o->consumed < frame_bytes) return R(CELL_ATRAC_ERROR_NODATA_IN_BUFFER);
  std::vector<u8> frame(frame_bytes);
  for (u32 i = 0; i < frame_bytes; ++i) frame[i] = a.mem.r8(o->buf + static_cast<u32>((o->consumed + i) % o->buf_size));
  o->consumed += frame_bytes;
  std::vector<float> pcm(static_cast<size_t>(atrac3p::kFrameSamples) * ch);
  if (!o->dec.decode_frame_float(frame.data(), frame.size(), pcm.data())) {
    o->internal_error = -1;
    std::fill(pcm.begin(), pcm.end(), 0.0f);  // a corrupt frame is silence
  }
  for (size_t i = 0; i < pcm.size(); ++i) {
    u32 bits;
    std::memcpy(&bits, &pcm[i], 4);
    a.mem.w32(a.ptr(1) + static_cast<u32>(i * 4), bits);
  }
  const u64 left = o->supplied - o->consumed;
  const bool all_supplied = o->file_next >= o->data_end && !looping(*o);
  const bool last = all_supplied && left < frame_bytes;
  if (last) o->finished = true;
  a.mem.w32(a.ptr(2), atrac3p::kFrameSamples);
  a.mem.w32(a.ptr(3), last ? 1 : 0);
  s32 remain = static_cast<s32>(left / frame_bytes);
  if (all_supplied) remain = CELL_ATRAC_NONLOOP_STREAM_DATA_IS_ON_MEMORY;
  else if (o->file_next >= supply_end(*o)) remain = CELL_ATRAC_LOOP_STREAM_DATA_IS_ON_MEMORY;
  a.mem.w32(a.ptr(4), static_cast<u32>(remain));
  return R(CELL_OK);
}

u64 cellAtracIsSecondBufferNeeded(Args& a) { return find(a.ptr(0)) ? R(0) : R(CELL_ATRAC_ERROR_NO_DECODER); }  // 0: not needed
u64 cellAtracGetSecondBufferInfo(Args& a) { return R(find(a.ptr(0)) ? CELL_ATRAC_ERROR_NONEED_SECOND_BUFFER : CELL_ATRAC_ERROR_NO_DECODER); }
u64 cellAtracSetSecondBuffer(Args& a) { return R(find(a.ptr(0)) ? CELL_ATRAC_ERROR_NONEED_SECOND_BUFFER : CELL_ATRAC_ERROR_NO_DECODER); }

u64 cellAtracGetChannel(Args& a) {
  auto o = find(a.ptr(0));
  if (!o) return R(CELL_ATRAC_ERROR_UNSET_DATA);
  if (!a.mem.is_mapped(a.ptr(1), 4)) return R(CELL_EFAULT);
  a.mem.w32(a.ptr(1), o->info.channels);
  return R(CELL_OK);
}

u64 cellAtracGetMaxSample(Args& a) {
  auto o = find(a.ptr(0));
  if (!o) return R(CELL_ATRAC_ERROR_UNSET_DATA);
  if (!a.mem.is_mapped(a.ptr(1), 4)) return R(CELL_EFAULT);
  a.mem.w32(a.ptr(1), atrac3p::kFrameSamples);
  return R(CELL_OK);
}

u64 cellAtracGetLoopInfo(Args& a) {
  // (handle, s32* loopNum, u32* loopStatus)
  auto o = find(a.ptr(0));
  if (!o || !o->created) return R(CELL_ATRAC_ERROR_NO_DECODER);
  if (!o->has_loop) return R(CELL_ATRAC_ERROR_UNSET_LOOP_NUM);
  if (!a.mem.is_mapped(a.ptr(1), 4) || !a.mem.is_mapped(a.ptr(2), 4)) return R(CELL_EFAULT);
  a.mem.w32(a.ptr(1), static_cast<u32>(o->loop_num));
  a.mem.w32(a.ptr(2), o->loop_num != 0 ? 1 : 0);
  return R(CELL_OK);
}

u64 cellAtracSetLoopNum(Args& a) {
  auto o = find(a.ptr(0));
  if (!o || !o->created) return R(CELL_ATRAC_ERROR_NO_DECODER);
  if (!o->has_loop) return R(CELL_ATRAC_ERROR_UNSET_LOOP_NUM);
  o->loop_num = a.s32_(1);
  normalise_next(*o);
  return R(CELL_OK);
}

u64 cellAtracGetInternalErrorInfo(Args& a) {
  auto o = find(a.ptr(0));
  if (!o || !o->created) return R(CELL_ATRAC_ERROR_NO_DECODER);
  if (!a.mem.is_mapped(a.ptr(1), 4)) return R(CELL_EFAULT);
  a.mem.w32(a.ptr(1), static_cast<u32>(o->internal_error));
  return R(CELL_OK);
}

}  // namespace

void register_lib_atrac(Runtime& r) {
  Hle& h = r.hle;
  const char* A = "cellAtrac";
  HLE_ADD(h, A, cellAtracSetDataAndGetMemSize);
  HLE_ADD(h, A, cellAtracCreateDecoderExt);
  HLE_ADD(h, A, cellAtracDeleteDecoder);
  HLE_ADD(h, A, cellAtracGetStreamDataInfo);
  HLE_ADD(h, A, cellAtracAddStreamData);
  HLE_ADD(h, A, cellAtracGetVacantSize);
  HLE_ADD(h, A, cellAtracDecode);
  HLE_ADD(h, A, cellAtracIsSecondBufferNeeded);
  HLE_ADD(h, A, cellAtracGetSecondBufferInfo);
  HLE_ADD(h, A, cellAtracSetSecondBuffer);
  HLE_ADD(h, A, cellAtracGetChannel);
  HLE_ADD(h, A, cellAtracGetMaxSample);
  HLE_ADD(h, A, cellAtracGetLoopInfo);
  HLE_ADD(h, A, cellAtracSetLoopNum);
  HLE_ADD(h, A, cellAtracGetInternalErrorInfo);
}

}  // namespace ps3rt
