#include "rsx_gpu.hpp"
#include "vblank_order.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <cstring>
#include <future>
#include <map>
#include <mutex>
#include <set>
#include <thread>

#include "ps3rt/host.hpp"
#include "ps3rt/profile.hpp"
#include "ps3rt/timed_wait.hpp"
#include "ps3rt/memory.hpp"
#include "png_writer.hpp"
#include "rsx_fifo.hpp"
#include "rsx_formats.hpp"
#include "rsx_state.hpp"

namespace ps3rt {

using namespace rsx;

namespace {

constexpr u32 kFlipCommand = 0xFEAC;  // GCM_FLIP_COMMAND: libgcm's flip, argument = display buffer id
constexpr u32 kDmaSemaphoreRW = 0x66606660, kDmaSemaphoreR = 0x66616661, kDmaReportLocal = 0x66626660, kDmaReportMain = 0xBAD68000;
constexpr u32 kIoPages = 1024;  // 1 GiB of io address space in 1 MiB pages
constexpr u32 kUnmapped = 0xFFFFFFFFu;
constexpr u32 kReportOffsetInLabels = 0x1000;  // the report area follows the 256 semaphores (0x10 bytes each) of the label area
constexpr u32 kMaxVertices = 0x800000;

void* get_proc_trampoline(const char* name, void* user) { return static_cast<GlHost*>(user)->get_proc(name); }


}  // namespace

struct RsxGpu::Impl : FifoMemory, FifoSink, GuestMem {
  std::unique_ptr<GlHost> host;
  gl::Api gl;
  std::unique_ptr<GlBackend> backend;
  Memory* mem = nullptr;
  GpuAttach at{};
  std::unique_ptr<RegFile> rf{new RegFile};
  std::atomic<bool> stop{false}, ready{false}, attached{false};
  std::string init_error;
  std::thread gpu_thread, clock_thread, vblank_thread;
  std::mutex vb_m;
  std::condition_variable vb_cv;
  u64 vb_pending = 0;
  VblankOrder vb_order;  // the flip that completes at a vblank reports before the guest's vblank handler
  std::atomic<u32> io_ea[kIoPages];
  FifoParser parser{*this, *this};

  std::mutex task_m;
  std::vector<std::pair<std::function<void()>, std::promise<void>*>> tasks;
  std::atomic<bool> tasks_pending{false};
  std::thread::id gpu_tid;

  std::mutex clock_m;
  std::condition_variable clock_cv;
  u64 tick = 0;
  std::atomic<u32> vblank_period_us{16667};

  std::atomic<u64> frames{0}, draws{0};
  std::function<void(GlBackend&)> frame_cb;

  struct Display { u32 offset = 0, pitch = 0, width = 0, height = 0; bool set = false; } display[8];

  u32 vp_cursor = 0;
  u32 vp_generation = 1;
  bool in_begin_end = false;
  u32 prim = 0;
  struct Range { u32 first, count; };
  std::vector<Range> ranges;
  // One DRAW_ARRAYS/DRAW_INDEX_ARRAY word carries at most 256 elements; the words of a begin/end pair are one continuous element stream (a strip,
  // fan or triangle list runs across the words), so a word that starts where the previous one ended extends it.
  void add_range(u32 v) {
    const Range r{v & 0xFFFFFF, (v >> 24) + 1};
    if (!ranges.empty() && ranges.back().first + ranges.back().count == r.first) ranges.back().count += r.count;
    else ranges.push_back(r);
  }
  enum class Cmd { None, Array, Indexed, Inline } cmd = Cmd::None;
  std::vector<u8> inline_data;
  std::vector<u32> element_indices;
  float imm[16][4];
  struct ImmVertex { float v[16][4]; };
  std::vector<ImmVertex> imm_vertices;
  mutable std::mutex unimpl_m;
  std::vector<std::string> unimpl_list;
  std::set<u32> unimpl_seen;
  std::atomic<u32> invalid_count{0};
  std::set<std::string> noted;

  // transfer engines
  std::vector<u8> scratch;

  Impl() {
    reset_registers(*rf);
    for (auto& e : io_ea) e = kUnmapped;
    for (auto& s : imm) { s[0] = s[1] = s[2] = 0; s[3] = 1; }
  }

  void note(const std::string& msg) {
    if (noted.insert(msg).second) log(LogLevel::Warn, "[rsx] %s", msg.c_str());
  }

  // ------------------------------------------------------------ address resolution
  u32 io_to_ea(u32 io) const {
    if ((io >> 20) >= kIoPages) return kUnmapped;
    const u32 base = io_ea[io >> 20].load(std::memory_order_acquire);
    return base == kUnmapped ? kUnmapped : base + (io & 0xFFFFF);
  }
  bool resolve(u32 loc, u32 off, u32 size, ea_t& ea) const {
    if (loc == 0) {
      if (static_cast<u64>(off) + size > map::kRsxLocalSize) return false;
      ea = at.local_base + off;
      return true;
    }
    const u32 first = io_to_ea(off);
    if (first == kUnmapped) return false;
    const u32 last = off + (size ? size - 1 : 0);
    for (u32 p = (off >> 20) + 1; p <= (last >> 20); ++p) {
      if (p >= kIoPages) return false;
      const u32 b = io_ea[p].load(std::memory_order_acquire);
      if (b == kUnmapped || b != (first & ~0xFFFFFu) + ((p - (off >> 20)) << 20)) return false;
    }
    ea = first;
    return mem->is_mapped(first, size ? size : 1);
  }
  u8* ptr(u32 loc, u32 off, u32 size) override {
    ea_t ea;
    if (!resolve(loc, off, size, ea)) return nullptr;
    return mem->base() + ea;
  }
  bool copy_from(u32 loc, u32 off, void* dst, u32 size) override {
    u8* d = static_cast<u8*>(dst);
    while (size) {
      const u32 chunk = loc == 0 ? size : std::min(size, 0x100000 - (off & 0xFFFFF));
      ea_t ea;
      if (!resolve(loc, off, chunk, ea)) return false;
      mem->read(ea, d, chunk);
      d += chunk;
      off += chunk;
      size -= chunk;
    }
    return true;
  }
  bool copy_to(u32 loc, u32 off, const void* src, u32 size) override {
    const u8* s = static_cast<const u8*>(src);
    while (size) {
      const u32 chunk = loc == 0 ? size : std::min(size, 0x100000 - (off & 0xFFFFF));
      ea_t ea;
      if (!resolve(loc, off, chunk, ea)) return false;
      mem->write(ea, s, chunk);
      s += chunk;
      off += chunk;
      size -= chunk;
    }
    return true;
  }
  bool dma_address(u32 dma, u32 offset, ea_t& ea) const {
    switch (dma) {
      case kDmaSemaphoreRW: case kDmaSemaphoreR:
        if (offset >= kReportOffsetInLabels) return false;
        ea = at.report_ea + offset;
        return true;
      case kDmaReportLocal:
        ea = at.report_ea + kReportOffsetInLabels + offset;
        return true;
      case kDmaReportMain: {
        const u32 e = io_to_ea(0x0E000000u + offset);
        if (e == kUnmapped) return false;
        ea = e;
        return true;
      }
      case 0xFEED0000: return resolve(0, offset, 4, ea);
      case 0xFEED0001: return resolve(1, offset, 4, ea);
      default: return false;
    }
  }

  // ------------------------------------------------------------ FifoMemory / FifoSink
  bool read32(u32 off, u32& v) override {
    const u32 ea = io_to_ea(off);
    if (ea == kUnmapped) return false;
    v = mem->r32(ea);
    return true;
  }
  u32 put() override { return mem->r32(at.ctrl_ea); }
  void advanced(u32 get) override { mem->w32(at.ctrl_ea + 4, get); }
  bool stop_requested() override { return stop.load(std::memory_order_relaxed) || tasks_pending.load(std::memory_order_relaxed); }
  void invalid(u32 word, u32 where) override {
    const u32 n = ++invalid_count;
    if (n <= 16) log(LogLevel::Error, "[rsx] invalid FIFO word 0x%08x at io offset 0x%x (skipped)", word, where);
    if (n == 1000) fatal("RSX: 1000 invalid FIFO words, the command stream is corrupt");
  }
  void method(u32 m, u32 v) override;

  void note_unimpl(u32 m, u32 v) {
    std::lock_guard<std::mutex> lk(unimpl_m);
    if (!unimpl_seen.insert(m).second) return;
    const char* n = method_name(m);
    char buf[200];
    std::snprintf(buf, sizeof(buf), "0x%04X %s value 0x%08X", m, n ? n : "(not an RSX method)", v);
    unimpl_list.push_back(buf);
    log(LogLevel::Warn, "[rsx] method not implemented: %s", buf);
    if (!n) fatal("RSX: method 0x%04X (value 0x%08X) is not a known RSX method: the command stream is not understood", m, v);
  }

  // ------------------------------------------------------------ draws
  void vertex_register_write(u32 m, u32 v);
  void push_immediate_vertex();
  void begin_draw(u32 p);
  void end_draw();
  bool fill_attribs(DrawBatch& b, u32 first_vertex, u32 count);
  void submit(DrawBatch& b);
  void draw_ranges();
  void draw_inline();
  void draw_immediate();
  void draw_elements();
  void do_clear(u32 arg);
  // ------------------------------------------------------------ sync
  void get_report(u32 arg);
  void semaphore_release(u32 dma, u32 offset, u32 value);
  void semaphore_acquire(u32 value);
  void do_flip(u32 id);
  void stats_tick();
  void debug_flip(u32 id, const Display& d);
  void wait_vblank();
  // ------------------------------------------------------------ transfers
  void nv0039_notify();
  void nv3089_image_in(u32 arg);
  void nv308a_color(u32 m, u32 v);
  bool fetch_rows(u32 loc, u32 off, u32 pitch, u32 row_bytes, u32 rows, std::vector<u8>& out);

  void gpu_main();
  void clock_main();
  void vblank_main();
};

// ================================================================ vertex registers

void RsxGpu::Impl::vertex_register_write(u32 m, u32 v) {
  auto n16 = [](u32 x) { return std::max(-1.0f, static_cast<float>(static_cast<s16>(x)) / 32767.0f); };
  auto s16f = [](u32 x) { return static_cast<float>(static_cast<s16>(x)); };
  u32 slot;
  float* d;
  bool last = false;
  const u32 off = [&] {
    if (m >= NV4097_SET_VERTEX_DATA4F_M && m < NV4097_SET_VERTEX_DATA4F_M + 0x100) return m - NV4097_SET_VERTEX_DATA4F_M;
    return 0u;
  }();
  (void)off;
  if (m >= NV4097_SET_VERTEX_DATA4F_M && m < NV4097_SET_VERTEX_DATA4F_M + 0x100) {
    slot = (m - NV4097_SET_VERTEX_DATA4F_M) / 16;
    const u32 w = ((m - NV4097_SET_VERTEX_DATA4F_M) / 4) % 4;
    d = imm[slot];
    if (w == 0) { d[1] = d[2] = 0; d[3] = 1; }
    d[w] = bits_to_float(v);
    last = w == 3;
  } else if (m >= NV4097_SET_VERTEX_DATA3F_M && m < NV4097_SET_VERTEX_DATA3F_M + 0x100) {
    slot = (m - NV4097_SET_VERTEX_DATA3F_M) / 16;
    const u32 w = ((m - NV4097_SET_VERTEX_DATA3F_M) / 4) % 4;
    d = imm[slot];
    if (w == 0) { d[1] = d[2] = 0; d[3] = 1; }
    if (w < 3) d[w] = bits_to_float(v);
    last = w == 2;
  } else if (m >= NV4097_SET_VERTEX_DATA2F_M && m < NV4097_SET_VERTEX_DATA2F_M + 0x80) {
    slot = (m - NV4097_SET_VERTEX_DATA2F_M) / 8;
    const u32 w = ((m - NV4097_SET_VERTEX_DATA2F_M) / 4) % 2;
    d = imm[slot];
    if (w == 0) { d[1] = d[2] = 0; d[3] = 1; }
    d[w] = bits_to_float(v);
    last = w == 1;
  } else if (m >= NV4097_SET_VERTEX_DATA1F_M && m < NV4097_SET_VERTEX_DATA1F_M + 0x40) {
    slot = (m - NV4097_SET_VERTEX_DATA1F_M) / 4;
    d = imm[slot];
    d[0] = bits_to_float(v); d[1] = d[2] = 0; d[3] = 1;
    last = true;
  } else if (m >= NV4097_SET_VERTEX_DATA2S_M && m < NV4097_SET_VERTEX_DATA2S_M + 0x40) {
    slot = (m - NV4097_SET_VERTEX_DATA2S_M) / 4;
    d = imm[slot];
    d[0] = n16(v >> 16); d[1] = n16(v & 0xFFFF); d[2] = 0; d[3] = 1;
    last = true;
  } else if (m >= NV4097_SET_VERTEX_DATA4S_M && m < NV4097_SET_VERTEX_DATA4S_M + 0x80) {
    slot = (m - NV4097_SET_VERTEX_DATA4S_M) / 8;
    const u32 w = ((m - NV4097_SET_VERTEX_DATA4S_M) / 4) % 2;
    d = imm[slot];
    d[2 * w] = n16(v >> 16); d[2 * w + 1] = n16(v & 0xFFFF);
    last = w == 1;
  } else if (m >= NV4097_SET_VERTEX_DATA_SCALED4S_M && m < NV4097_SET_VERTEX_DATA_SCALED4S_M + 0x80) {
    slot = (m - NV4097_SET_VERTEX_DATA_SCALED4S_M) / 8;
    const u32 w = ((m - NV4097_SET_VERTEX_DATA_SCALED4S_M) / 4) % 2;
    d = imm[slot];
    d[2 * w] = s16f(v >> 16); d[2 * w + 1] = s16f(v & 0xFFFF);
    last = w == 1;
  } else {  // 4UB
    slot = (m - NV4097_SET_VERTEX_DATA4UB_M) / 4;
    d = imm[slot];
    d[0] = (v >> 24) / 255.0f; d[1] = ((v >> 16) & 0xFF) / 255.0f; d[2] = ((v >> 8) & 0xFF) / 255.0f; d[3] = (v & 0xFF) / 255.0f;
    last = true;
  }
  if (last && in_begin_end && slot == 0) push_immediate_vertex();
}

void RsxGpu::Impl::push_immediate_vertex() {
  ImmVertex iv;
  std::memcpy(iv.v, imm, sizeof(imm));
  imm_vertices.push_back(iv);
}

// ================================================================ draw assembly

void RsxGpu::Impl::begin_draw(u32 p) {
  in_begin_end = true;
  prim = p;
  ranges.clear();
  cmd = Cmd::None;
  inline_data.clear();
  element_indices.clear();
  imm_vertices.clear();
}

// Decodes `count` vertices starting at (absolute) vertex `first` of every enabled array into the batch.
bool RsxGpu::Impl::fill_attribs(DrawBatch& b, u32 first, u32 count) {
  struct Timer {
    std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
    ~Timer() { g_rsx_stats.vertex_us += std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count(); }
  } timer;
  const u32 base = rf->get(NV4097_SET_VERTEX_DATA_BASE_OFFSET);
  b.vertex_count = count;
  std::vector<u8> tmp;
  for (u32 s = 0; s < 16; ++s) {
    DrawBatch::Attr& a = b.attr[s];
    std::memcpy(a.value, imm[s], 16);
    const VertexArrayDesc d = decode_vertex_array(*rf, s);
    if (!d.enabled()) continue;
    const u32 esz = vertex_attrib_bytes(d.type, d.size);
    if (!esz) fatal("RSX: vertex attribute %u has an invalid format (type %u, size %u)", s, d.type, d.size);
    if (d.frequency > 1) note("vertex array frequency divider " + std::to_string(d.frequency) + " (instancing) is drawn per vertex");
    const u32 stride = d.stride;
    const u32 addr = base + d.offset;
    const u64 start = static_cast<u64>(first) * stride;
    const u64 span = (count ? static_cast<u64>(count - 1) * stride : 0) + esz;
    const u8* p = ptr(d.location, addr + static_cast<u32>(start), static_cast<u32>(span));
    if (!p) {
      tmp.resize(span);
      if (!copy_from(d.location, addr + static_cast<u32>(start), tmp.data(), static_cast<u32>(span)))
        fatal("RSX: vertex array %u at location %u offset 0x%X (+0x%X, %u vertices, stride %u) is not readable", s, d.location, addr, static_cast<u32>(start), count, stride);
      p = tmp.data();
    }
    a.array = true;
    a.data.resize(static_cast<size_t>(count) * 4);
    for (u32 k = 0; k < count; ++k) decode_vertex_attrib(d.type, d.size, p + static_cast<size_t>(k) * stride, &a.data[static_cast<size_t>(k) * 4]);
  }
  return true;
}

void RsxGpu::Impl::submit(DrawBatch& b) {
  const SurfaceConfig sc = decode_surface_config(*rf);
  if (sc.color_mask == 0 && sc.depth_format == 0) {
    note("draw skipped: no colour target and no depth surface are bound");
    return;
  }
  std::string err;
  const auto t0 = std::chrono::steady_clock::now();
  if (!backend->draw(*rf, b, vp_generation, err)) fatal("RSX draw: %s", err.c_str());
  g_rsx_stats.draw_us += std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count();
  g_rsx_stats.vertices += b.vertex_count;
  ++draws;
  ++g_rsx_stats.draws;
}

void RsxGpu::Impl::draw_ranges() {
  const u32 base_index = rf->get(NV4097_SET_VERTEX_DATA_BASE_INDEX);
  const bool indexed = cmd == Cmd::Indexed;
  const u32 dma = rf->get(NV4097_SET_INDEX_ARRAY_DMA);
  const u32 iloc = dma & 0xF, itype = (dma >> 4) & 0xFF;
  const u32 isz = itype == 1 ? 2 : 4;
  if (indexed && itype > 1) fatal("RSX: SET_INDEX_ARRAY_DMA 0x%X has an invalid index type %u", dma, itype);
  const bool restart_on = rf->get(NV4097_SET_RESTART_INDEX_ENABLE) & 1;
  const u32 restart_idx = rf->get(NV4097_SET_RESTART_INDEX);
  for (const Range& r : ranges) {
    DrawBatch b;
    b.prim = prim;
    if (!indexed) {
      b.vertex_count = r.count;
      fill_attribs(b, r.first + base_index, r.count);
      submit(b);
      continue;
    }
    const u32 addr = rf->get(NV4097_SET_INDEX_ARRAY_ADDRESS) + r.first * isz;
    std::vector<u8> raw(static_cast<size_t>(r.count) * isz);
    if (!copy_from(iloc, addr, raw.data(), static_cast<u32>(raw.size())))
      fatal("RSX: index array at location %u offset 0x%X (%u indices of %u bytes) is not readable", iloc, addr, r.count, isz);
    b.indexed = true;
    b.restart = restart_on;
    b.indices.resize(r.count);
    u32 vmin = 0xFFFFFFFFu, vmax = 0;
    for (u32 i = 0; i < r.count; ++i) {
      const u32 idx = isz == 2 ? be16(&raw[i * 2]) : be32(&raw[i * 4]);
      if (restart_on && idx == (isz == 2 ? (restart_idx & 0xFFFF) : restart_idx)) {
        b.indices[i] = DrawBatch::kRestart;
        continue;
      }
      b.indices[i] = idx + base_index;
      vmin = std::min(vmin, idx + base_index);
      vmax = std::max(vmax, idx + base_index);
    }
    if (vmin == 0xFFFFFFFFu) continue;  // only restart markers
    const u32 n = vmax - vmin + 1;
    if (n > kMaxVertices) fatal("RSX: indexed draw spans %u vertices (indices %u..%u), refusing", n, vmin, vmax);
    for (auto& i : b.indices)
      if (i != DrawBatch::kRestart) i -= vmin;
    fill_attribs(b, vmin, n);
    submit(b);
  }
}

void RsxGpu::Impl::draw_elements() {
  DrawBatch b;
  b.prim = prim;
  b.indexed = true;
  const u32 base_index = rf->get(NV4097_SET_VERTEX_DATA_BASE_INDEX);
  u32 vmin = 0xFFFFFFFFu, vmax = 0;
  for (u32 i : element_indices) {
    vmin = std::min(vmin, i + base_index);
    vmax = std::max(vmax, i + base_index);
  }
  if (vmin == 0xFFFFFFFFu) return;
  b.indices.reserve(element_indices.size());
  for (u32 i : element_indices) b.indices.push_back(i + base_index - vmin);
  fill_attribs(b, vmin, vmax - vmin + 1);
  submit(b);
}

void RsxGpu::Impl::draw_inline() {
  DrawBatch b;
  b.prim = prim;
  // Vertices are packed in the FIFO: the enabled arrays in slot order, every attribute padded to a word.
  u32 stride = 0, sz[16] = {}, off[16] = {};
  VertexArrayDesc d[16];
  for (u32 s = 0; s < 16; ++s) {
    d[s] = decode_vertex_array(*rf, s);
    if (!d[s].enabled()) continue;
    sz[s] = (vertex_attrib_bytes(d[s].type, d[s].size) + 3) & ~3u;
    if (!sz[s]) fatal("RSX: inline array attribute %u has an invalid format (type %u, size %u)", s, d[s].type, d[s].size);
    off[s] = stride;
    stride += sz[s];
  }
  if (!stride) fatal("RSX: INLINE_ARRAY draw without any enabled vertex array");
  const u32 n = static_cast<u32>(inline_data.size()) / stride;
  b.vertex_count = n;
  for (u32 s = 0; s < 16; ++s) {
    std::memcpy(b.attr[s].value, imm[s], 16);
    if (!sz[s]) continue;
    b.attr[s].array = true;
    b.attr[s].data.resize(static_cast<size_t>(n) * 4);
    for (u32 k = 0; k < n; ++k) decode_vertex_attrib(d[s].type, d[s].size, &inline_data[static_cast<size_t>(k) * stride + off[s]], &b.attr[s].data[static_cast<size_t>(k) * 4]);
  }
  if (n) submit(b);
}

void RsxGpu::Impl::draw_immediate() {
  DrawBatch b;
  b.prim = prim;
  const u32 n = static_cast<u32>(imm_vertices.size());
  b.vertex_count = n;
  for (u32 s = 0; s < 16; ++s) {
    b.attr[s].array = true;
    b.attr[s].data.resize(static_cast<size_t>(n) * 4);
    for (u32 k = 0; k < n; ++k) std::memcpy(&b.attr[s].data[static_cast<size_t>(k) * 4], imm_vertices[k].v[s], 16);
  }
  submit(b);
}

void RsxGpu::Impl::end_draw() {
  in_begin_end = false;
  if (!ranges.empty() && (cmd == Cmd::Array || cmd == Cmd::Indexed)) draw_ranges();
  else if (cmd == Cmd::Inline && !inline_data.empty()) draw_inline();
  else if (!element_indices.empty()) draw_elements();
  else if (!imm_vertices.empty()) draw_immediate();
  ranges.clear();
  inline_data.clear();
  element_indices.clear();
  imm_vertices.clear();
  cmd = Cmd::None;
}

void RsxGpu::Impl::do_clear(u32 arg) { backend->clear(*rf, arg); }

// ================================================================ sync

void RsxGpu::Impl::get_report(u32 arg) {
  const u32 type = arg >> 24, offset = arg & 0xFFFFFF;
  ea_t ea;
  if (!dma_address(rf->get(NV4097_SET_CONTEXT_DMA_REPORT), offset, ea) || !mem->is_mapped(ea, 16)) {
    log(LogLevel::Error, "[rsx] GET_REPORT 0x%08X: report address (dma 0x%X offset 0x%X) is not mapped", arg, rf->get(NV4097_SET_CONTEXT_DMA_REPORT), offset);
    return;
  }
  u32 value = 0;
  switch (type) {
    case 1:  // ZPASS_PIXEL_CNT: no occlusion counter is kept; every query reports "samples passed" so that the guest never culls
      value = 1;
      note("occlusion queries (ZPASS_PIXEL_CNT reports) always return 1 passed pixel");
      break;
    case 2: case 3: case 4: case 5:  // ZCULL_STATS*: no depth-cull hardware to read
      value = 0;
      note("zcull statistic reports (type " + std::to_string(type) + ") return 0");
      break;
    default:
      log(LogLevel::Error, "[rsx] GET_REPORT with unknown report type %u (0x%08X)", type, arg);
  }
  mem->w64(ea, system_time_us() * 1000);  // timestamp in ns
  mem->w32(ea + 8, value);
  mem->w32(ea + 12, 0);
}

void RsxGpu::Impl::semaphore_release(u32 dma, u32 offset, u32 value) {
  ea_t ea;
  if ((offset & 3) || !dma_address(dma, offset, ea)) {
    log(LogLevel::Error, "[rsx] semaphore release to dma 0x%X offset 0x%X is not addressable (value 0x%08X)", dma, offset, value);
    return;
  }
  mem->w32(ea, value);
  std::atomic_thread_fence(std::memory_order_seq_cst);
  profile_event("rsx semaphore release", ea, value);
}

// One step of waiting for the guest (more commands, a label): the first 100 us after `since` only yield the core (a sleep lasts a millisecond or
// more on Windows, however short it is asked to be, and the guest usually answers within microseconds), later steps sleep so an idle game costs nothing.
static void poll_pause(std::chrono::steady_clock::time_point since) {
  const auto waited = std::chrono::steady_clock::now() - since;
  if (waited < std::chrono::microseconds(100)) {
    std::this_thread::yield();
    return;
  }
  host_sleep(std::chrono::microseconds(waited < std::chrono::milliseconds(2) ? 50 : 400));
}

void RsxGpu::Impl::semaphore_acquire(u32 value) {
  const u32 dma = rf->get(NV406E_SET_CONTEXT_DMA_SEMAPHORE), offset = rf->get(NV406E_SEMAPHORE_OFFSET);
  ea_t ea;
  if (!dma_address(dma, offset, ea)) fatal("RSX: semaphore acquire on dma 0x%X offset 0x%X is not addressable", dma, offset);
  const auto t0 = std::chrono::steady_clock::now();
  bool warned = false;
  struct Reported {  // the wait, if there was one, goes to the profile (a GPU thread that waits for the guest shows up in the timeline here)
    std::chrono::steady_clock::time_point t0;
    ea_t ea;
    u32 value;
    ~Reported() {
      const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
      if (profile_enabled() && ns > 20000) profile_call("rsx semaphore acquire", 0, ns, ea, value);
    }
  } reported{t0, ea, value};
  while (mem->r32(ea) != value) {
    if (stop) return;
    poll_pause(t0);
    if (!warned && std::chrono::steady_clock::now() - t0 > std::chrono::seconds(5)) {
      warned = true;
      log(LogLevel::Warn, "[rsx] still waiting for semaphore at 0x%08X to become 0x%08X (now 0x%08X)", ea, value, mem->r32(ea));
    }
  }
}

void RsxGpu::Impl::wait_vblank() {
  static const bool novsync = std::getenv("PS3RT_RSX_NOVSYNC") != nullptr;  // measurement aid: flips complete without waiting for the 60 Hz clock
  if (novsync) return;
  std::unique_lock<std::mutex> lk(clock_m);
  const u64 t = tick;
  clock_cv.wait_for(lk, std::chrono::milliseconds(100), [&] { return tick != t || stop.load(); });
}

// PS3RT_RSX_LOG=flip logs each flip; PS3RT_RSX_DUMP=<dir> writes the presented frame and every colour surface as PNG (first
// PS3RT_RSX_DUMP_MAX flips, default 40). Debugging aids, never active by default.
void RsxGpu::Impl::debug_flip(u32 id, const Display& d) {
  static const char* log_env = std::getenv("PS3RT_RSX_LOG");
  static const char* dump_dir = std::getenv("PS3RT_RSX_DUMP");
  static const long dump_max = std::getenv("PS3RT_RSX_DUMP_MAX") ? std::atol(std::getenv("PS3RT_RSX_DUMP_MAX")) : 40;
  // PS3RT_RSX_DUMP_AFTER=<s>: dump every colour surface after each draw of the first whole frame presented after s seconds.
  static const double after = std::getenv("PS3RT_RSX_DUMP_AFTER") ? std::atof(std::getenv("PS3RT_RSX_DUMP_AFTER")) : -1.0;
  if (after >= 0 && dump_dir) {
    static const auto t0 = std::chrono::steady_clock::now();
    static int phase = 0;  // 0 waiting, 1 armed (this frame being drawn), 2 done
    if (phase == 1) { backend->arm_draw_dump(false); phase = 2; }
    else if (phase == 0 && std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() >= after) { backend->arm_draw_dump(true); phase = 1; }
  }
  if (log_env && std::strstr(log_env, "flip"))
    std::fprintf(stderr, "[rsx flip #%llu] buffer %u offset 0x%X pitch %u %ux%u, draws so far %llu\n", static_cast<unsigned long long>(frames), id, d.offset, d.pitch, d.width,
                 d.height, static_cast<unsigned long long>(draws.load()));
  static const long dump_every = std::getenv("PS3RT_RSX_DUMP_EVERY") ? std::atol(std::getenv("PS3RT_RSX_DUMP_EVERY")) : 0;
  if (dump_dir && (static_cast<long>(frames) < dump_max || (dump_every > 0 && static_cast<long>(frames) % dump_every == 0))) {
    char tag[64];
    std::snprintf(tag, sizeof tag, "flip%04llu_buf%u", static_cast<unsigned long long>(frames), id);
    FramePixels f;
    if (backend->read_last_frame(f)) {
      std::string err;
      write_png(std::string(dump_dir) + "/" + tag + "_display.png", f.width, f.height, f.rgba.data(), err);
    }
    backend->dump_surfaces(dump_dir, tag);
  }
}

// PS3RT_RSX_STATS=1: one summary line per second (per-second deltas; times are GPU-thread milliseconds per second).
void RsxGpu::Impl::stats_tick() {
  static const bool on = std::getenv("PS3RT_RSX_STATS") != nullptr || std::getenv("PS3RT_PROFILE") != nullptr;
  if (!on) return;
  static auto last = std::chrono::steady_clock::now();
  static RsxStats prev;
  const auto now = std::chrono::steady_clock::now();
  const double dt = std::chrono::duration<double>(now - last).count();
  if (dt < 1.0) return;
  const RsxStats& c = g_rsx_stats;
  // One write for the whole report, made by another thread: a write to a redirected stderr can take milliseconds on Windows (a log file under a virus
  // scanner) and the GPU thread would lose whole frames to it once a second.
  std::string report;
  auto append = [&report](const char* fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    report += line;
  };
  static u64 vb_prev = 0;
  const u64 vb_now = g_rsx_vblanks.load(std::memory_order_relaxed);
#if defined(__linux__)
  static double cpu_prev = 0;
  timespec ts;
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
  const double cpu_now = ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
  append("[rsx stats] GPU thread CPU time %.0f ms/s; ", (cpu_now - cpu_prev) / dt);
  cpu_prev = cpu_now;
#endif
  append("[rsx stats] %.0f flips/s, %llu draws/s (%llu vertices), draw %.0f ms (vertex decode %.0f ms), vblank wait %.0f ms, texture uploads %llu, shader compiles %llu\n",
               (c.flips - prev.flips) / dt, static_cast<unsigned long long>((c.draws - prev.draws) / dt), static_cast<unsigned long long>((c.vertices - prev.vertices) / dt),
               (c.draw_us - prev.draw_us) / 1000.0 / dt, (c.vertex_us - prev.vertex_us) / 1000.0 / dt, (c.flip_wait_us - prev.flip_wait_us) / 1000.0 / dt,
               static_cast<unsigned long long>(c.tex_uploads - prev.tex_uploads), static_cast<unsigned long long>(c.shader_compiles - prev.shader_compiles));
  append("[rsx stats] %.0f vblanks/s, texture lookup+upload %.0f ms (surface write-back %.0f ms of it), %llu GPU copies of render target rows, present+swap %.0f ms, FIFO empty (waiting for the guest) %.0f ms\n", static_cast<double>(vb_now - vb_prev) / dt,
               (c.tex_us - prev.tex_us) / 1000.0 / dt, (c.flush_us - prev.flush_us) / 1000.0 / dt, static_cast<unsigned long long>((c.tex_gpu_copies - prev.tex_gpu_copies) / dt), (c.present_us - prev.present_us) / 1000.0 / dt, (c.fifo_idle_us - prev.fifo_idle_us) / 1000.0 / dt);
  append("[rsx stats] draw() sections ms/s: targets %.0f, fragment program %.0f, vertex program %.0f, uniforms %.0f, state+textures %.0f, geometry %.0f; surface creations %llu, write-backs %llu\n",
               (c.sec_us[0] - prev.sec_us[0]) / 1000.0 / dt, (c.sec_us[1] - prev.sec_us[1]) / 1000.0 / dt, (c.sec_us[2] - prev.sec_us[2]) / 1000.0 / dt,
               (c.sec_us[3] - prev.sec_us[3]) / 1000.0 / dt, (c.sec_us[4] - prev.sec_us[4]) / 1000.0 / dt, (c.sec_us[5] - prev.sec_us[5]) / 1000.0 / dt, static_cast<unsigned long long>(c.sec_us[6] - prev.sec_us[6]), static_cast<unsigned long long>(c.sec_us[7] - prev.sec_us[7]));
  append("[rsx stats] flips by vblanks since the previous one: 1 %llu, 2 %llu, 3 %llu, 4+ %llu\n", static_cast<unsigned long long>(c.flip_gap[0] - prev.flip_gap[0]),
               static_cast<unsigned long long>(c.flip_gap[1] - prev.flip_gap[1]), static_cast<unsigned long long>(c.flip_gap[2] - prev.flip_gap[2]), static_cast<unsigned long long>(c.flip_gap[3] - prev.flip_gap[3]));
  vb_prev = vb_now;
  prev = c;
  last = now;
  std::thread([report = std::move(report)] { std::fwrite(report.data(), 1, report.size(), stderr); }).detach();
}

void RsxGpu::Impl::do_flip(u32 id) {
  if (id > 7 || !display[id].set) fatal("RSX: flip of display buffer %u that was never set with cellGcmSetDisplayBuffer", id);
  const auto fw0 = std::chrono::steady_clock::now();
  profile_event("flip executed", id);
  vb_order.flip_waiting();
  wait_vblank();
  g_rsx_stats.flip_wait_us += std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - fw0).count();
  ++g_rsx_stats.flips;
  {
    static u64 last_vb = 0;
    const u64 vb = g_rsx_vblanks.load(std::memory_order_relaxed);
    const u64 gap = vb - last_vb;
    last_vb = vb;
    ++g_rsx_stats.flip_gap[gap <= 1 ? 0 : gap >= 4 ? 3 : gap - 1];
  }
  stats_tick();
  const Display& d = display[id];
  int ww = 0, wh = 0;
  host->drawable_size(ww, wh);
  {
    ScopedStatUs present_timer(g_rsx_stats.present_us);
    backend->present(0, d.offset, d.pitch, d.width, d.height, ww, wh);
    debug_flip(id, d);
    host->swap();
  }
  backend->frame_end();
  ++frames;
  if (frame_cb) frame_cb(*backend);
  gpu_report_flip_done();
  vb_order.flip_reported();
}

// ================================================================ transfers

bool RsxGpu::Impl::fetch_rows(u32 loc, u32 off, u32 pitch, u32 row_bytes, u32 rows, std::vector<u8>& out) {
  backend->flush_range(loc, off, pitch * (rows ? rows - 1 : 0) + row_bytes);
  out.resize(static_cast<size_t>(row_bytes) * rows);
  std::vector<u8> row(row_bytes);
  for (u32 y = 0; y < rows; ++y) {
    if (!copy_from(loc, off + y * pitch, row.data(), row_bytes)) return false;
    std::memcpy(&out[static_cast<size_t>(y) * row_bytes], row.data(), row_bytes);
  }
  return true;
}

void RsxGpu::Impl::nv0039_notify() {
  const u32 in_off = rf->get(NV0039_OFFSET_IN), out_off = rf->get(NV0039_OFFSET_OUT);
  const s32 in_pitch = static_cast<s32>(rf->get(NV0039_PITCH_IN)), out_pitch = static_cast<s32>(rf->get(NV0039_PITCH_OUT));
  const u32 line_len = rf->get(NV0039_LINE_LENGTH_IN), line_cnt = rf->get(NV0039_LINE_COUNT);
  const u32 fmt = rf->get(NV0039_FORMAT);
  const u32 in_fmt = fmt & 0xFF, out_fmt = (fmt >> 8) & 0xFF;
  const u32 in_loc = dma_location(rf->get(NV0039_SET_CONTEXT_DMA_BUFFER_IN)), out_loc = dma_location(rf->get(NV0039_SET_CONTEXT_DMA_BUFFER_OUT));
  if (!line_len || !line_cnt) return;
  if (in_fmt < 1 || in_fmt > 4 || out_fmt < 1 || out_fmt > 4) {
    log(LogLevel::Error, "[rsx] NV0039 transfer with element sizes in=%u out=%u ignored", in_fmt, out_fmt);
    return;
  }
  const u32 in_row = line_len * in_fmt, out_row = line_len * out_fmt;
  std::vector<u8> src;
  if (!fetch_rows(in_loc, in_off, static_cast<u32>(in_pitch), in_row, line_cnt, src)) {
    log(LogLevel::Error, "[rsx] NV0039 source (location %u offset 0x%X) is not readable", in_loc, in_off);
    return;
  }
  backend->flush_range(out_loc, out_off, out_pitch * (line_cnt - 1) + out_row);
  std::vector<u8> row(out_row);
  for (u32 y = 0; y < line_cnt; ++y) {
    const u8* s = &src[static_cast<size_t>(y) * in_row];
    if (in_fmt == 1 && out_fmt == 1) {
      std::memcpy(row.data(), s, out_row);
    } else {  // the formats are element strides: gather the first byte of every element
      for (u32 x = 0; x < line_len; ++x) row[static_cast<size_t>(x) * out_fmt] = s[static_cast<size_t>(x) * in_fmt];
    }
    if (!copy_to(out_loc, out_off + y * static_cast<u32>(out_pitch), row.data(), out_row)) {
      log(LogLevel::Error, "[rsx] NV0039 destination (location %u offset 0x%X) is not writable", out_loc, out_off);
      return;
    }
  }
  backend->invalidate_range(out_loc, out_off, static_cast<u32>(out_pitch) * (line_cnt - 1) + out_row);
}

namespace {
// Pixel formats of the 2D engine sources / destinations.
u32 transfer_src_bytes(u32 f) { return f == 7 ? 2 : (f == 1 || f == 2) ? 2 : (f == 3 || f == 4 || f == 12 || f == 13) ? 4 : 0; }
void transfer_src_rgba(u32 f, const u8* p, u8 out[4]) {
  switch (f) {
    case 3: case 4: out[0] = p[1]; out[1] = p[2]; out[2] = p[3]; out[3] = f == 3 ? p[0] : 255; break;
    case 12: case 13: out[0] = p[3]; out[1] = p[2]; out[2] = p[1]; out[3] = f == 12 ? p[0] : 255; break;
    case 7: surface_unpack_pixel(SURF_R5G6B5, p, out); break;
    default: surface_unpack_pixel(SURF_X1R5G5B5_O1R5G5B5, p, out); if (f == 1) out[3] = (p[0] & 0x80) ? 255 : 0; break;
  }
}
}  // namespace

void RsxGpu::Impl::nv3089_image_in(u32 arg) {
  const u32 in_size = rf->get(NV3089_IMAGE_IN_SIZE), in_fmt = rf->get(NV3089_IMAGE_IN_FORMAT);
  const u32 in_w = in_size & 0xFFFF, in_h = in_size >> 16, in_pitch_reg = in_fmt & 0xFFFF;
  const u32 src_format = rf->get(NV3089_SET_COLOR_FORMAT);
  const u32 sbpp = transfer_src_bytes(src_format);
  const u32 op = rf->get(NV3089_SET_OPERATION);
  if (op != 3 /*SRCCOPY*/ && op != 0 && op != 4) fatal("RSX: NV3089 transfer operation %u is not implemented (only SRCCOPY)", op);
  if (!sbpp) fatal("RSX: NV3089 source colour format %u is not implemented", src_format);
  if (!in_w || !in_h) fatal("RSX: NV3089 image of %ux%u", in_w, in_h);
  const u32 in_pitch = in_pitch_reg ? in_pitch_reg : in_w * sbpp;
  const u32 src_loc = dma_location(rf->get(NV3089_SET_CONTEXT_DMA_IMAGE)), src_off = rf->get(NV3089_IMAGE_IN_OFFSET);
  const u32 clip_pt = rf->get(NV3089_CLIP_POINT), clip_sz = rf->get(NV3089_CLIP_SIZE), out_pt = rf->get(NV3089_IMAGE_OUT_POINT),
            out_sz = rf->get(NV3089_IMAGE_OUT_SIZE);
  auto scale_of = [&](u32 reg) {
    const s32 v = static_cast<s32>(rf->get(reg));
    return v == 0 ? 1.0f : 1.0f / (static_cast<float>(v) / 1048576.0f);
  };
  const float sx = scale_of(NV3089_DS_DX), sy = scale_of(NV3089_DT_DY);
  const float in_x = static_cast<float>(arg & 0xFFFF) / 16.0f, in_y = static_cast<float>(arg >> 16) / 16.0f;
  const u32 center = ((in_fmt >> 16) & 0xFF) == 1 ? 1 : 0;
  const bool bilinear = ((in_fmt >> 24) & 0xFF) == 1;

  // destination
  const bool swizzle_dst = rf->get(NV3089_SET_CONTEXT_SURFACE) == 0x31337A73;
  u32 dst_loc, dst_off, dst_pitch = 0, dst_fmt, swz_w = 0, swz_h = 0;
  if (!swizzle_dst) {
    dst_loc = dma_location(rf->get(NV3062_SET_CONTEXT_DMA_IMAGE_DESTIN));
    dst_off = rf->get(NV3062_SET_OFFSET_DESTIN);
    dst_pitch = rf->get(NV3062_SET_PITCH) >> 16;
    dst_fmt = rf->get(NV3062_SET_COLOR_FORMAT);
  } else {
    dst_loc = dma_location(rf->get(NV309E_SET_CONTEXT_DMA_IMAGE));
    dst_off = rf->get(NV309E_SET_OFFSET);
    const u32 f = rf->get(NV309E_SET_FORMAT);
    dst_fmt = f & 0xFF;
    swz_w = 1u << ((f >> 16) & 0xFF);
    swz_h = 1u << ((f >> 24) & 0xFF);
  }
  u32 dbpp;
  u32 sfmt;
  if (dst_fmt == 10) { dbpp = 4; sfmt = SURF_A8R8G8B8; }
  else if (dst_fmt == 4) { dbpp = 2; sfmt = SURF_R5G6B5; }
  else fatal("RSX: NV3089 destination colour format %u is not implemented", dst_fmt);
  const u32 out_x = out_pt & 0xFFFF, out_y = out_pt >> 16, out_w = out_sz & 0xFFFF, out_h = out_sz >> 16;
  const u32 cx = clip_pt & 0xFFFF, cy = clip_pt >> 16, cw = clip_sz & 0xFFFF, ch = clip_sz >> 16;
  if (!out_w || !out_h) return;
  if (!swizzle_dst && !dst_pitch) dst_pitch = dbpp * (out_x + out_w);

  std::vector<u8> src;
  if (!fetch_rows(src_loc, src_off, in_pitch, in_w * sbpp, in_h, src)) fatal("RSX: NV3089 source (location %u offset 0x%X, %ux%u) is not readable", src_loc, src_off, in_w, in_h);
  const u32 rows_needed_pitch = swizzle_dst ? swz_w * dbpp : dst_pitch;
  const u32 dst_bytes = swizzle_dst ? swz_w * swz_h * dbpp : rows_needed_pitch * (out_y + out_h);
  std::vector<u8> dst(dst_bytes);
  backend->flush_range(dst_loc, dst_off, dst_bytes);
  if (!copy_from(dst_loc, dst_off, dst.data(), dst_bytes)) fatal("RSX: NV3089 destination (location %u offset 0x%X, %u bytes) is not readable", dst_loc, dst_off, dst_bytes);
  auto fetch = [&](int x, int y, u8 px[4]) {
    x = std::min<int>(std::max(x, 0), in_w - 1);
    y = std::min<int>(std::max(y, 0), in_h - 1);
    transfer_src_rgba(src_format, &src[(static_cast<size_t>(y) * in_w + x) * sbpp], px);
  };
  const u32 x1 = std::min(out_x + out_w, cw ? std::max(cx + cw, out_x) : out_x + out_w), y1 = std::min(out_y + out_h, ch ? std::max(cy + ch, out_y) : out_y + out_h);
  const u32 x0 = std::max(out_x, cw ? cx : out_x), y0 = std::max(out_y, ch ? cy : out_y);
  for (u32 y = y0; y < y1; ++y) {
    for (u32 x = x0; x < x1; ++x) {
      const float u = in_x + (static_cast<float>(x - out_x) + 0.5f) / sx - 0.5f + (center ? 0.0f : 0.0f);
      const float v = in_y + (static_cast<float>(y - out_y) + 0.5f) / sy - 0.5f;
      u8 px[4];
      if (!bilinear || (sx == 1.0f && sy == 1.0f)) {
        fetch(static_cast<int>(std::floor(u + 0.5f)), static_cast<int>(std::floor(v + 0.5f)), px);
      } else {
        const int ix = static_cast<int>(std::floor(u)), iy = static_cast<int>(std::floor(v));
        const float fx = u - ix, fy = v - iy;
        u8 p00[4], p10[4], p01[4], p11[4];
        fetch(ix, iy, p00); fetch(ix + 1, iy, p10); fetch(ix, iy + 1, p01); fetch(ix + 1, iy + 1, p11);
        for (int k = 0; k < 4; ++k)
          px[k] = static_cast<u8>((p00[k] * (1 - fx) + p10[k] * fx) * (1 - fy) + (p01[k] * (1 - fx) + p11[k] * fx) * fy + 0.5f);
      }
      const u32 o = surface_pixel_offset(swizzle_dst, x, y, swz_w, swz_h, rows_needed_pitch, dbpp);
      if (o + dbpp <= dst.size()) surface_pack_pixel(sfmt, px, &dst[o]);
    }
  }
  if (!copy_to(dst_loc, dst_off, dst.data(), dst_bytes)) fatal("RSX: NV3089 destination is not writable");
  backend->invalidate_range(dst_loc, dst_off, dst_bytes);
}

void RsxGpu::Impl::nv308a_color(u32 m, u32 v) {
  const u32 index = (m - NV308A_COLOR) / 4;
  const u32 out_w = rf->get(NV308A_SIZE_OUT) & 0xFFFF;
  if (index >= out_w || index >= 0x700) return;
  const u32 pt = rf->get(NV308A_POINT);
  const u32 x = (pt & 0xFFFF) + index, y = pt >> 16;
  const bool swizzle_dst = rf->get(NV3089_SET_CONTEXT_SURFACE) == 0x31337A73 || rf->get(NV308A_SET_CONTEXT_SURFACE) == 0x31337A73;
  if (swizzle_dst) fatal("RSX: NV308A image-from-CPU into a swizzled surface is not implemented");
  const u32 loc = dma_location(rf->get(NV3062_SET_CONTEXT_DMA_IMAGE_DESTIN)), off = rf->get(NV3062_SET_OFFSET_DESTIN), pitch = rf->get(NV3062_SET_PITCH) >> 16;
  const u32 fmt = rf->get(NV3062_SET_COLOR_FORMAT);
  u8 b[4];
  u32 bytes;
  if (fmt == 10 || fmt == 11) {
    put_be32(b, v);
    bytes = 4;
  } else if (fmt == 4) {
    const u32 r = (((v >> 16) & 0xFF) * 32) / 255, g = (((v >> 8) & 0xFF) * 64) / 255, bl = ((v & 0xFF) * 32) / 255;
    put_be16(b, (r << 11) | (g << 5) | bl);
    bytes = 2;
  } else {
    fatal("RSX: NV308A destination colour format %u is not implemented", fmt);
  }
  const u32 dst = off + y * pitch + x * bytes;
  backend->flush_range(loc, dst, bytes);
  if (!copy_to(loc, dst, b, bytes)) {
    log(LogLevel::Error, "[rsx] NV308A destination (location %u offset 0x%X) is not writable", loc, dst);
    return;
  }
  backend->invalidate_range(loc, dst, bytes);
}

// ================================================================ method dispatch

// PS3RT_RSX_TRACE=<n>: print the first n executed methods (name, value) to stderr; a debugging aid for guests that misbehave.
static long trace_budget() {
  static const long n = [] {
    const char* e = std::getenv("PS3RT_RSX_TRACE");
    return e ? std::atol(e) : 0L;
  }();
  return n;
}

void RsxGpu::Impl::method(u32 m, u32 v) {
  if (m >= 0x10000) return;
  if (trace_budget() > 0 && m != NV4097_SET_TRANSFORM_PROGRAM && (m < NV4097_SET_TRANSFORM_PROGRAM || m >= NV4097_SET_TRANSFORM_PROGRAM + 0x80)) {
    static std::atomic<long> traced{0};
    if (traced++ < trace_budget()) std::fprintf(stderr, "[rsx trace] %04X %s = 0x%08X\n", m, method_name(m) ? method_name(m) : "?", v);
  }
  // ---- ranged methods that are not plain registers ----
  if (m >= NV4097_SET_TRANSFORM_PROGRAM && m < NV4097_SET_TRANSFORM_PROGRAM + 0x80) {
    if (vp_cursor < kVertexProgramMax * 4) {
      rf->vp[vp_cursor++] = v;
      rf->vp_load = vp_cursor / 4;
      ++vp_generation;
    }
    return;
  }
  if (m >= NV4097_SET_TRANSFORM_CONSTANT && m < NV4097_SET_TRANSFORM_CONSTANT + 0x80) {
    const u32 w = rf->get(NV4097_SET_TRANSFORM_CONSTANT_LOAD) * 4 + (m - NV4097_SET_TRANSFORM_CONSTANT) / 4;
    if (w < kVertexConstCount * 4) rf->vc[w] = v;
    return;
  }
  if (m >= NV308A_COLOR && m < NV308A_COLOR + 0x1C00) {
    nv308a_color(m, v);
    return;
  }
  rf->r[m >> 2] = v;
  switch (m) {
    // ---- NV406E channel control ----
    case NV406E_SET_REFERENCE: mem->w32(at.ctrl_ea + 8, v); return;
    case NV406E_SET_CONTEXT_DMA_SEMAPHORE: case NV406E_SEMAPHORE_OFFSET: return;
    case NV406E_SEMAPHORE_ACQUIRE: semaphore_acquire(v); return;
    case NV406E_SEMAPHORE_RELEASE: semaphore_release(rf->get(NV406E_SET_CONTEXT_DMA_SEMAPHORE), rf->get(NV406E_SEMAPHORE_OFFSET), v); return;
    // ---- semaphores of the 3D engine ----
    case NV4097_SET_SEMAPHORE_OFFSET: case NV4097_SET_CONTEXT_DMA_SEMAPHORE: return;
    case NV4097_TEXTURE_READ_SEMAPHORE_RELEASE:
      semaphore_release(rf->get(NV4097_SET_CONTEXT_DMA_SEMAPHORE), rf->get(NV4097_SET_SEMAPHORE_OFFSET), v);
      return;
    case NV4097_BACK_END_WRITE_SEMAPHORE_RELEASE:  // the value is stored with the red and blue bytes exchanged (ARGB -> ABGR)
      semaphore_release(rf->get(NV4097_SET_CONTEXT_DMA_SEMAPHORE), rf->get(NV4097_SET_SEMAPHORE_OFFSET), (v & 0xFF00FF00) | ((v & 0xFF) << 16) | ((v >> 16) & 0xFF));
      return;
    case NV4097_GET_REPORT: get_report(v); return;
    case NV4097_CLEAR_REPORT_VALUE: return;  // no report counters are kept (see get_report)
    // ---- draws ----
    case NV4097_SET_BEGIN_END:
      if (v & 0xFF) begin_draw(v & 0xFF); else end_draw();
      return;
    case NV4097_DRAW_ARRAYS:
      cmd = Cmd::Array;
      add_range(v);
      return;
    case NV4097_DRAW_INDEX_ARRAY:
      cmd = Cmd::Indexed;
      add_range(v);
      return;
    case NV4097_INLINE_ARRAY: {
      cmd = Cmd::Inline;
      u8 b[4];
      put_be32(b, v);
      inline_data.insert(inline_data.end(), b, b + 4);
      return;
    }
    case NV4097_ARRAY_ELEMENT16: element_indices.push_back(v & 0xFFFF); element_indices.push_back(v >> 16); return;
    case NV4097_ARRAY_ELEMENT32: element_indices.push_back(v); return;
    case NV4097_CLEAR_SURFACE: do_clear(v); return;
    // ---- program state ----
    case NV4097_SET_TRANSFORM_PROGRAM_LOAD: vp_cursor = v * 4; rf->vp_load = v; return;
    case NV4097_SET_TRANSFORM_PROGRAM_START: ++vp_generation; return;
    case NV4097_SET_TRANSFORM_CONSTANT_LOAD: return;
    // ---- flip ----
    case kFlipCommand: do_flip(v); return;
    // ---- transfer engines ----
    case NV0039_BUFFER_NOTIFY: nv0039_notify(); return;
    case NV3089_IMAGE_IN: nv3089_image_in(v); return;
    default: break;
  }
  // vertex data registers
  if ((m >= NV4097_SET_VERTEX_DATA4F_M && m < NV4097_SET_VERTEX_DATA4F_M + 0x100) || (m >= NV4097_SET_VERTEX_DATA3F_M && m < NV4097_SET_VERTEX_DATA3F_M + 0x100) ||
      (m >= NV4097_SET_VERTEX_DATA2F_M && m < NV4097_SET_VERTEX_DATA2F_M + 0x80) || (m >= NV4097_SET_VERTEX_DATA1F_M && m < NV4097_SET_VERTEX_DATA1F_M + 0x40) ||
      (m >= NV4097_SET_VERTEX_DATA2S_M && m < NV4097_SET_VERTEX_DATA2S_M + 0x40) || (m >= NV4097_SET_VERTEX_DATA4S_M && m < NV4097_SET_VERTEX_DATA4S_M + 0x80) ||
      (m >= NV4097_SET_VERTEX_DATA4UB_M && m < NV4097_SET_VERTEX_DATA4UB_M + 0x40) || (m >= NV4097_SET_VERTEX_DATA_SCALED4S_M && m < NV4097_SET_VERTEX_DATA_SCALED4S_M + 0x80)) {
    vertex_register_write(m, v);
    return;
  }
  // texture units: registers only, read at draw time
  if ((m >= NV4097_SET_TEXTURE_OFFSET && m < NV4097_SET_TEXTURE_OFFSET + 0x200) || (m >= NV4097_SET_VERTEX_TEXTURE_OFFSET && m < NV4097_SET_VERTEX_TEXTURE_OFFSET + 0x80) ||
      (m >= NV4097_SET_TEXTURE_CONTROL2 && m < NV4097_SET_TEXTURE_CONTROL2 + 0x40) || (m >= NV4097_SET_TEX_COORD_CONTROL && m < NV4097_SET_TEX_COORD_CONTROL + 0x28) ||
      (m >= NV4097_SET_TEXTURE_CONTROL3 && m < NV4097_SET_TEXTURE_CONTROL3 + 0x40) || (m >= NV4097_SET_VERTEX_DATA_ARRAY_OFFSET && m < NV4097_SET_VERTEX_DATA_ARRAY_OFFSET + 0x40) ||
      (m >= NV4097_SET_VERTEX_DATA_ARRAY_FORMAT && m < NV4097_SET_VERTEX_DATA_ARRAY_FORMAT + 0x40) || (m >= NV4097_SET_VIEWPORT_OFFSET && m < NV4097_SET_VIEWPORT_OFFSET + 0x20))
    return;
  switch (m) {
    // ---- state read by the backend when it draws or clears ----
    case NV4097_SET_CONTEXT_DMA_COLOR_A: case NV4097_SET_CONTEXT_DMA_COLOR_B: case NV4097_SET_CONTEXT_DMA_COLOR_C: case NV4097_SET_CONTEXT_DMA_COLOR_D:
    case NV4097_SET_CONTEXT_DMA_ZETA: case NV4097_SET_CONTEXT_DMA_REPORT:
    case NV4097_SET_SURFACE_CLIP_HORIZONTAL: case NV4097_SET_SURFACE_CLIP_VERTICAL: case NV4097_SET_SURFACE_FORMAT: case NV4097_SET_SURFACE_PITCH_A:
    case NV4097_SET_SURFACE_COLOR_AOFFSET: case NV4097_SET_SURFACE_ZETA_OFFSET: case NV4097_SET_SURFACE_COLOR_BOFFSET: case NV4097_SET_SURFACE_PITCH_B:
    case NV4097_SET_SURFACE_COLOR_TARGET: case NV4097_SET_SURFACE_PITCH_Z: case NV4097_SET_SURFACE_PITCH_C: case NV4097_SET_SURFACE_PITCH_D:
    case NV4097_SET_SURFACE_COLOR_COFFSET: case NV4097_SET_SURFACE_COLOR_DOFFSET: case NV4097_SET_WINDOW_OFFSET:
    case NV4097_SET_ALPHA_TEST_ENABLE: case NV4097_SET_ALPHA_FUNC: case NV4097_SET_ALPHA_REF: case NV4097_SET_BLEND_ENABLE: case NV4097_SET_BLEND_FUNC_SFACTOR:
    case NV4097_SET_BLEND_FUNC_DFACTOR: case NV4097_SET_BLEND_COLOR: case NV4097_SET_BLEND_EQUATION: case NV4097_SET_COLOR_MASK:
    case NV4097_SET_STENCIL_TEST_ENABLE: case NV4097_SET_STENCIL_MASK: case NV4097_SET_STENCIL_FUNC: case NV4097_SET_STENCIL_FUNC_REF:
    case NV4097_SET_STENCIL_FUNC_MASK: case NV4097_SET_STENCIL_OP_FAIL: case NV4097_SET_STENCIL_OP_ZFAIL: case NV4097_SET_STENCIL_OP_ZPASS:
    case NV4097_SET_TWO_SIDED_STENCIL_TEST_ENABLE: case NV4097_SET_BACK_STENCIL_MASK: case NV4097_SET_BACK_STENCIL_FUNC: case NV4097_SET_BACK_STENCIL_FUNC_REF:
    case NV4097_SET_BACK_STENCIL_FUNC_MASK: case NV4097_SET_BACK_STENCIL_OP_FAIL: case NV4097_SET_BACK_STENCIL_OP_ZFAIL: case NV4097_SET_BACK_STENCIL_OP_ZPASS:
    case NV4097_SET_SHADE_MODE: case NV4097_SET_BLEND_ENABLE_MRT: case NV4097_SET_COLOR_MASK_MRT: case NV4097_SET_LOGIC_OP_ENABLE: case NV4097_SET_LOGIC_OP:
    case NV4097_SET_SCISSOR_HORIZONTAL: case NV4097_SET_SCISSOR_VERTICAL: case NV4097_SET_FOG_MODE: case NV4097_SET_FOG_PARAMS: case NV4097_SET_FOG_PARAMS + 4:
    case NV4097_SET_SHADER_PROGRAM: case NV4097_SET_POLY_OFFSET_POINT_ENABLE: case NV4097_SET_POLY_OFFSET_LINE_ENABLE: case NV4097_SET_POLY_OFFSET_FILL_ENABLE:
    case NV4097_SET_DEPTH_FUNC: case NV4097_SET_DEPTH_MASK: case NV4097_SET_DEPTH_TEST_ENABLE: case NV4097_SET_POLYGON_OFFSET_SCALE_FACTOR:
    case NV4097_SET_POLYGON_OFFSET_BIAS: case NV4097_SET_TWO_SIDE_LIGHT_EN: case NV4097_SET_USER_CLIP_PLANE_CONTROL:
    case NV4097_SET_VERTEX_DATA_BASE_OFFSET: case NV4097_SET_VERTEX_DATA_BASE_INDEX: case NV4097_SET_INDEX_ARRAY_ADDRESS: case NV4097_SET_INDEX_ARRAY_DMA:
    case NV4097_SET_FRONT_POLYGON_MODE: case NV4097_SET_BACK_POLYGON_MODE: case NV4097_SET_CULL_FACE: case NV4097_SET_FRONT_FACE: case NV4097_SET_CULL_FACE_ENABLE:
    case NV4097_SET_SHADER_CONTROL: case NV4097_SET_ZMIN_MAX_CONTROL: case NV4097_SET_SHADER_WINDOW: case NV4097_SET_ZSTENCIL_CLEAR_VALUE:
    case NV4097_SET_COLOR_CLEAR_VALUE: case NV4097_SET_CLEAR_RECT_HORIZONTAL: case NV4097_SET_CLEAR_RECT_VERTICAL: case NV4097_SET_RESTART_INDEX_ENABLE:
    case NV4097_SET_RESTART_INDEX: case NV4097_SET_POINT_SIZE: case NV4097_SET_POINT_SPRITE_CONTROL: case NV4097_SET_VERTEX_ATTRIB_INPUT_MASK: case NV4097_SET_VERTEX_ATTRIB_OUTPUT_MASK:
    case NV4097_SET_TRANSFORM_BRANCH_BITS: case NV4097_SET_CLIP_MIN: case NV4097_SET_CLIP_MAX:
    // ---- transfer engine setup registers (read when the transfer is triggered) ----
    case NV0039_SET_CONTEXT_DMA_BUFFER_IN: case NV0039_SET_CONTEXT_DMA_BUFFER_OUT: case NV0039_OFFSET_IN: case NV0039_OFFSET_OUT: case NV0039_PITCH_IN:
    case NV0039_PITCH_OUT: case NV0039_LINE_LENGTH_IN: case NV0039_LINE_COUNT: case NV0039_FORMAT:
    case NV3062_SET_CONTEXT_DMA_IMAGE_SOURCE: case NV3062_SET_CONTEXT_DMA_IMAGE_DESTIN: case NV3062_SET_COLOR_FORMAT: case NV3062_SET_PITCH:
    case NV3062_SET_OFFSET_SOURCE: case NV3062_SET_OFFSET_DESTIN: case NV309E_SET_CONTEXT_DMA_IMAGE: case NV309E_SET_FORMAT: case NV309E_SET_OFFSET:
    case NV308A_POINT: case NV308A_SIZE_OUT: case NV308A_SIZE_IN: case NV308A_SET_COLOR_FORMAT: case NV308A_SET_CONTEXT_SURFACE:
    case NV3089_SET_CONTEXT_DMA_IMAGE: case NV3089_SET_CONTEXT_SURFACE: case NV3089_SET_COLOR_FORMAT: case NV3089_SET_OPERATION: case NV3089_CLIP_POINT:
    case NV3089_CLIP_SIZE: case NV3089_IMAGE_OUT_POINT: case NV3089_IMAGE_OUT_SIZE: case NV3089_DS_DX: case NV3089_DT_DY: case NV3089_IMAGE_IN_SIZE:
    case NV3089_IMAGE_IN_FORMAT: case NV3089_IMAGE_IN_OFFSET:
      return;
    // ---- methods without an observable effect on a host renderer that executes commands in order ----
    case NV4097_NO_OPERATION: case NV4097_WAIT_FOR_IDLE: case NV4097_PM_TRIGGER:          // ordering / profiling only
    case NV4097_SET_CONTEXT_DMA_NOTIFIES: case NV4097_SET_CONTEXT_DMA_A: case NV4097_SET_CONTEXT_DMA_B: case NV4097_SET_CONTEXT_DMA_STATE:
    case NV4097_SET_CONTEXT_DMA_VERTEX_A: case NV4097_SET_CONTEXT_DMA_VERTEX_B: case NV4097_SET_CONTEXT_DMA_CLIP_ID: case NV4097_SET_CONTEXT_DMA_CULL_DATA:
    case NV4097_SET_OBJECT: case NV0039_SET_OBJECT: case NV3062_SET_OBJECT: case NV309E_SET_OBJECT: case NV308A_SET_OBJECT: case NV3089_SET_OBJECT:
    case NV0039_SET_CONTEXT_DMA_NOTIFIES: case NV3062_SET_CONTEXT_DMA_NOTIFIES: case NV309E_SET_CONTEXT_DMA_NOTIFIES: case NV308A_SET_CONTEXT_DMA_NOTIFIES:
    case NV3089_SET_CONTEXT_DMA_NOTIFIES:                                                   // object binding / notifier contexts
    case NV4097_NOTIFY: case NV4097_INVALIDATE_ZCULL: case NV4097_CLEAR_ZCULL_SURFACE: case NV4097_ZCULL_SYNC:  // zcull / notifier writes are not observable
    case NV4097_SET_ZCULL_EN: case NV4097_SET_ZCULL_STATS_ENABLE: case NV4097_SET_ZCULL_CONTROL0: case NV4097_SET_ZCULL_CONTROL1:
    case NV4097_SET_SCULL_CONTROL: case NV4097_SET_ZPASS_PIXEL_COUNT_ENABLE: case NV4097_SET_SURFACE_COMPRESSION:  // depth-cull hardware features
    case NV4097_INVALIDATE_VERTEX_CACHE_FILE: case NV4097_INVALIDATE_VERTEX_FILE: case NV4097_PIPE_NOP: case NV4097_INVALIDATE_L2:  // cache maintenance
    case NV4097_SET_PERFORMANCE_PARAMS: case NV4097_SET_TRANSFORM_TIMEOUT: case NV4097_SET_TRANSFORM_EXECUTION_MODE:
    case NV4097_SET_NO_PARANOID_TEXTURE_FETCHES: case NV4097_SET_REDUCE_DST_COLOR: case NV4097_SET_SHADER_PACKER:  // driver tuning
    case NV4097_SET_INDEXED_CONSTANT_READ_LIMITS: case NV4097_SET_FREQUENCY_DIVIDER_OPERATION: case NV4097_SET_ATTRIB_COLOR:
    case NV4097_SET_ATTRIB_TEX_COORD: case NV4097_SET_ATTRIB_TEX_COORD_EX: case NV4097_SET_ATTRIB_UCLIP0: case NV4097_SET_ATTRIB_UCLIP1:  // attribute routing set by libgcm
    case NV4097_SET_VIEWPORT_HORIZONTAL: case NV4097_SET_VIEWPORT_VERTICAL:               // the scissor rectangle bounds rasterisation
    case NV4097_SET_DITHER_ENABLE: case NV4097_SET_CONTROL0: case NV4097_SET_LINE_SMOOTH_ENABLE: case NV4097_SET_POLY_SMOOTH_ENABLE:
    case NV4097_SET_ANISO_SPREAD: case NV4097_SET_POINT_CENTER_MODE: case NV4097_SET_EDGE_FLAG: case NV4097_SET_SPECULAR_ENABLE:
    case NV4097_SET_COLOR_KEY_COLOR: case NV4097_SET_FLAT_SHADE_OP:                          // quality / fixed-function leftovers without shader effect
    case NV4097_SET_TEXTURE_CONTROL2: case NV4097_SET_TEX_COORD_CONTROL:
      return;
    // ---- implemented partially: the default value is harmless, anything else is reported ----
    case NV4097_SET_LINE_WIDTH: case NV4097_SET_RENDER_ENABLE: case NV4097_SET_POINT_PARAMS_ENABLE:
    case NV4097_SET_POLYGON_STIPPLE: case NV4097_SET_LINE_STIPPLE: case NV4097_SET_CLIP_ID_TEST_ENABLE: case NV4097_SET_DEPTH_BOUNDS_TEST_ENABLE:
    case NV4097_SET_DEPTH_BOUNDS_MIN: case NV4097_SET_DEPTH_BOUNDS_MAX: case NV4097_SET_WINDOW_CLIP_TYPE: case NV4097_SET_WINDOW_CLIP_HORIZONTAL:
    case NV4097_SET_WINDOW_CLIP_VERTICAL: case NV4097_SET_CYLINDRICAL_WRAP: case NV4097_SET_CYLINDRICAL_WRAP1: case NV4097_SET_BLEND_COLOR2:
      if (m == NV4097_SET_LINE_WIDTH ? v != 8 : m == NV4097_SET_RENDER_ENABLE ? (v >> 24) != 1 && v != 0 : v != 0) note_unimpl(m, v);
      return;
    // ---- command stream driver methods ----
    case GCM_SET_DRIVER_OBJECT: case GCM_SET_USER_COMMAND: return;
    default: break;
  }
  if (m >= GCM_FLIP_HEAD && m < GCM_FLIP_HEAD + 8) return;    // flip head registers written by the system driver
  if (m >= GCM_DRIVER_QUEUE && m < GCM_DRIVER_QUEUE + 0x20) return;
  if (m >= NV4097_SET_POLYGON_STIPPLE_PATTERN && m < NV4097_SET_POLYGON_STIPPLE_PATTERN + 0x80) { if (v) note_unimpl(NV4097_SET_POLYGON_STIPPLE_PATTERN, v); return; }
  note_unimpl(m, v);
}

// ================================================================ threads

void RsxGpu::Impl::gpu_main() {
  set_thread_name("rsx");
  gpu_tid = std::this_thread::get_id();
  std::string err;
  if (!host->make_current(err)) {
    init_error = "cannot make the OpenGL context current: " + err;
    ready = true;
    return;
  }
  const char* missing = nullptr;
  if (!gl.load(get_proc_trampoline, host.get(), &missing)) {
    init_error = std::string("OpenGL 4.3 entry point missing: ") + (missing ? missing : "?");
    host->release_current();
    ready = true;
    return;
  }
  backend = std::make_unique<GlBackend>(gl, *this);
  if (!backend->init(err)) {
    init_error = err;
    backend.reset();
    host->release_current();
    ready = true;
    return;
  }
  parser.get = mem->r32(at.ctrl_ea + 4);
  ready = true;
  auto idle_since = std::chrono::steady_clock::now();
  bool idle = false;
  while (!stop) {
    if (tasks_pending) {
      std::vector<std::pair<std::function<void()>, std::promise<void>*>> t;
      {
        std::lock_guard<std::mutex> lk(task_m);
        t.swap(tasks);
        tasks_pending = false;
      }
      for (auto& x : t) {
        x.first();
        x.second->set_value();
      }
    }
    const u32 before = parser.get;
    std::string e;
    if (!parser.run(e)) fatal("RSX: %s", e.c_str());
    if (parser.get != before) profile_event("rsx fifo ran", before, parser.get);
    if (parser.get == before && !tasks_pending) {
      if (!idle) {
        idle_since = std::chrono::steady_clock::now();
        profile_event("rsx fifo empty", parser.get, mem->r32(at.ctrl_ea));
      }
      idle = true;
      ScopedStatUs idle_timer(g_rsx_stats.fifo_idle_us);
      poll_pause(idle_since);
    } else {
      idle = false;
    }
  }
  backend.reset();
  host->release_current();
}

void RsxGpu::Impl::clock_main() {
  set_thread_name("rsx-clock");
  using clock = std::chrono::steady_clock;
  auto next = clock::now();
  while (!stop) {
    next += std::chrono::microseconds(scaled_host_us(vblank_period_us.load()));
    std::this_thread::sleep_until(next);
    {
      std::lock_guard<std::mutex> lk(clock_m);
      ++tick;
      g_rsx_vblanks.fetch_add(1, std::memory_order_relaxed);
      profile_event("vblank");
    }
    clock_cv.notify_all();
    {
      std::lock_guard<std::mutex> lk(vb_m);
      ++vb_pending;
    }
    vb_cv.notify_one();
    if (clock::now() - next > std::chrono::milliseconds(200)) next = clock::now();
  }
}

// The guest's vblank handler runs here: a slow handler delays only itself, never the 60 Hz clock the flips wait on.
void RsxGpu::Impl::vblank_main() {
  set_thread_name("rsx-vblank");
  for (;;) {
    {
      std::unique_lock<std::mutex> lk(vb_m);
      vb_cv.wait(lk, [&] { return vb_pending != 0 || stop.load(); });
      if (stop) return;
      vb_pending = 0;  // missed blanks while the handler ran are coalesced
      lk.unlock();
      vb_order.gate(std::chrono::milliseconds(2));  // the flip that completes at this vblank reports first (bounded)
    }
    gpu_report_vblank();
  }
}

// ================================================================ public interface

RsxGpu::RsxGpu(std::unique_ptr<GlHost> host) : d_(new Impl) { d_->host = std::move(host); }

RsxGpu::~RsxGpu() { shutdown(); }

void RsxGpu::attach(Memory& mem, const GpuAttach& a) {
  Impl& d = *d_;
  if (d.attached.exchange(true)) return;
  d.mem = &mem;
  d.at = a;
  d.gpu_thread = std::thread([&d] { d.gpu_main(); });
  while (!d.ready) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  if (!d.init_error.empty()) {
    d.gpu_thread.join();
    fatal("RSX: %s (host: %s)", d.init_error.c_str(), d.host->name());
  }
  d.vblank_thread = std::thread([&d] { d.vblank_main(); });
  d.clock_thread = std::thread([&d] { d.clock_main(); });
  log(LogLevel::Info, "[rsx] started on %s", d.host->name());
}

// The flip itself runs when the FIFO reaches libgcm's flip command (GCM_FLIP_COMMAND), in order with the drawing before it.
void RsxGpu::flip(u32, u32) {}

void RsxGpu::set_vblank_hz(double hz) {
  if (hz > 0) d_->vblank_period_us.store(static_cast<u32>(1000000.0 / hz));
}

void RsxGpu::wait_for_fifo(u32 put) {
  Impl& d = *d_;
  if (!d.attached) return;
  for (int i = 0; i < 20; ++i) {
    if (d.mem->r32(d.at.ctrl_ea + 4) == put) return;
    std::this_thread::sleep_for(std::chrono::microseconds(100));
  }
}

void RsxGpu::set_display_buffer(u32 id, u32 offset, u32 pitch, u32 width, u32 height) {
  if (id > 7) return;
  d_->display[id] = {offset, pitch, width, height, true};
}

void RsxGpu::map_io(u32 io, ea_t ea, u32 size) {
  for (u32 p = 0; p < (size >> 20); ++p)
    if (((io >> 20) + p) < kIoPages) d_->io_ea[(io >> 20) + p].store(ea + (p << 20), std::memory_order_release);
}

void RsxGpu::unmap_io(u32 io, u32 size) {
  for (u32 p = 0; p < (size >> 20); ++p)
    if (((io >> 20) + p) < kIoPages) d_->io_ea[(io >> 20) + p].store(kUnmapped, std::memory_order_release);
}

void RsxGpu::set_tile(u32, const GpuTile&) {}    // tiling only changes the memory layout of the video memory, which the host keeps linear
void RsxGpu::set_region(u32, const GpuRegion&) {}  // depth culling regions are an optimisation of the hardware

void RsxGpu::shutdown() {
  Impl& d = *d_;
  if (!d.attached.exchange(false)) {
    d.stop = true;
    return;
  }
  d.stop = true;
  d.clock_cv.notify_all();
  d.vb_cv.notify_all();
  log(LogLevel::Info, "[rsx] shutdown: %llu draw calls, %llu frames presented, FIFO put=0x%X get=0x%X ref=0x%X", static_cast<unsigned long long>(draw_calls()),
           static_cast<unsigned long long>(frames_presented()), d.mem->r32(d.at.ctrl_ea), d.mem->r32(d.at.ctrl_ea + 4), d.mem->r32(d.at.ctrl_ea + 8));
  if (d.gpu_thread.joinable()) d.gpu_thread.join();
  if (d.clock_thread.joinable()) d.clock_thread.join();
  if (d.vblank_thread.joinable()) d.vblank_thread.join();
}

bool RsxGpu::wait_idle(unsigned timeout_ms) {
  Impl& d = *d_;
  const auto t0 = std::chrono::steady_clock::now();
  for (;;) {
    if (d.mem->r32(d.at.ctrl_ea) == d.mem->r32(d.at.ctrl_ea + 4)) {
      // an empty tick of the GPU thread: tasks run after the last command
      run_on_gpu_thread([] {});
      if (d.mem->r32(d.at.ctrl_ea) == d.mem->r32(d.at.ctrl_ea + 4)) return true;
    }
    if (std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(timeout_ms)) return false;
    std::this_thread::sleep_for(std::chrono::microseconds(200));
  }
}

void RsxGpu::run_on_gpu_thread(const std::function<void()>& fn) {
  Impl& d = *d_;
  if (std::this_thread::get_id() == d.gpu_tid) {
    fn();
    return;
  }
  std::promise<void> done;
  auto fut = done.get_future();
  {
    std::lock_guard<std::mutex> lk(d.task_m);
    d.tasks.emplace_back(fn, &done);
    d.tasks_pending = true;
  }
  fut.wait();
}

bool RsxGpu::read_last_frame(FramePixels& out) {
  bool ok = false;
  run_on_gpu_thread([&] { ok = d_->backend->read_last_frame(out); });
  return ok;
}

bool RsxGpu::read_color_surface(u32 location, u32 offset, FramePixels& out) {
  bool ok = false;
  run_on_gpu_thread([&] { ok = d_->backend->read_color_surface(location, offset, out); });
  return ok;
}

u64 RsxGpu::frames_presented() const { return d_->frames; }
u64 RsxGpu::draw_calls() const { return d_->draws; }

std::vector<std::string> RsxGpu::unimplemented_methods() const {
  std::lock_guard<std::mutex> lk(d_->unimpl_m);
  return d_->unimpl_list;
}

void RsxGpu::set_frame_callback(std::function<void(GlBackend&)> cb) { d_->frame_cb = std::move(cb); }

}  // namespace ps3rt
