// SPU: instruction interpreter, MFC/channels, lv2 thread groups. Public interface of the library ps3rt_spu (runtime/spu/).
// Self contained (C++17, no run-time headers): the run-time plugs in guest memory and the event queue calls through SpuEnv /
// SpuSystemHost. See docs/SPU.md for the design and what has been verified.
#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ps3rt::spu {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using s8 = std::int8_t;
using s16 = std::int16_t;
using s32 = std::int32_t;
using s64 = std::int64_t;

constexpr u32 kLsSize = 0x40000;
constexpr u32 kLsMask = kLsSize - 1;

// ---- 128-bit register ------------------------------------------------------------------------------------------------
// Lane order: the register is kept as 16 bytes in ARCHITECTURAL order, byte 0 = leftmost = most significant byte of word 0
// (the same bytes a `stqd` leaves in local storage and a DMA puts in main memory, no swapping on the way). Word i is bytes
// [4i, 4i+4) read big-endian; the "preferred slot" of scalar instructions is word 0 (bytes 0..3), halfword 1 of word 0 is bytes 2..3,
// byte 3, doubleword 0 = bytes 0..7. Accessors swap on little-endian hosts.
#if defined(_MSC_VER) || (defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
#define PS3_SPU_HOST_LE 1
#else
#define PS3_SPU_HOST_LE 0
#endif

inline u16 bswap16(u16 v) { return static_cast<u16>((v >> 8) | (v << 8)); }
inline u32 bswap32(u32 v) { return (v >> 24) | ((v >> 8) & 0xFF00u) | ((v << 8) & 0xFF0000u) | (v << 24); }
inline u64 bswap64(u64 v) { return (static_cast<u64>(bswap32(static_cast<u32>(v))) << 32) | bswap32(static_cast<u32>(v >> 32)); }
inline u16 be16(u16 v) { return PS3_SPU_HOST_LE ? bswap16(v) : v; }
inline u32 be32(u32 v) { return PS3_SPU_HOST_LE ? bswap32(v) : v; }
inline u64 be64(u64 v) { return PS3_SPU_HOST_LE ? bswap64(v) : v; }

struct Quad {
  u8 b[16];
  u32 w(int i) const { u32 v; std::memcpy(&v, b + 4 * i, 4); return be32(v); }
  u16 h(int i) const { u16 v; std::memcpy(&v, b + 2 * i, 2); return be16(v); }
  u64 d(int i) const { u64 v; std::memcpy(&v, b + 8 * i, 8); return be64(v); }
  void set_w(int i, u32 v) { v = be32(v); std::memcpy(b + 4 * i, &v, 4); }
  void set_h(int i, u16 v) { v = be16(v); std::memcpy(b + 2 * i, &v, 2); }
  void set_d(int i, u64 v) { v = be64(v); std::memcpy(b + 8 * i, &v, 8); }
  static Quad zero() { Quad q; std::memset(q.b, 0, 16); return q; }
  static Quad from_words(u32 w0, u32 w1, u32 w2, u32 w3) { Quad q; q.set_w(0, w0); q.set_w(1, w1); q.set_w(2, w2); q.set_w(3, w3); return q; }
  static Quad splat_w(u32 v) { return from_words(v, v, v, v); }
  bool operator==(const Quad& o) const { return std::memcmp(b, o.b, 16) == 0; }
  bool operator!=(const Quad& o) const { return !(*this == o); }
};

// ---- channels / MFC constants (as in spu_mfcio.h) ---------------------------------------------------------------------
enum : u32 {
  SPU_RdEventStat = 0, SPU_WrEventMask = 1, SPU_WrEventAck = 2, SPU_RdSigNotify1 = 3, SPU_RdSigNotify2 = 4, SPU_WrDec = 7, SPU_RdDec = 8,
  MFC_WrMSSyncReq = 9, SPU_RdEventMask = 11, MFC_RdTagMask = 12, SPU_RdMachStat = 13, SPU_WrSRR0 = 14, SPU_RdSRR0 = 15, MFC_LSA = 16,
  MFC_EAH = 17, MFC_EAL = 18, MFC_Size = 19, MFC_TagID = 20, MFC_Cmd = 21, MFC_WrTagMask = 22, MFC_WrTagUpdate = 23, MFC_RdTagStat = 24,
  MFC_RdListStallStat = 25, MFC_WrListStallAck = 26, MFC_RdAtomicStat = 27, SPU_WrOutMbox = 28, SPU_RdInMbox = 29, SPU_WrOutIntrMbox = 30,
  kNumChannels = 32
};

enum : u32 {
  MFC_PUT = 0x20, MFC_PUTB = 0x21, MFC_PUTF = 0x22, MFC_PUTL = 0x24, MFC_PUTLB = 0x25, MFC_PUTLF = 0x26,
  MFC_GET = 0x40, MFC_GETB = 0x41, MFC_GETF = 0x42, MFC_GETL = 0x44, MFC_GETLB = 0x45, MFC_GETLF = 0x46,
  MFC_SNDSIG = 0xA0, MFC_SNDSIGB = 0xA1, MFC_SNDSIGF = 0xA2,
  MFC_PUTLLUC = 0xB0, MFC_PUTLLC = 0xB4, MFC_PUTQLLUC = 0xB8, MFC_GETLLAR = 0xD0,
  MFC_BARRIER = 0xC0, MFC_EIEIO = 0xC8, MFC_SYNC = 0xCC,
  MFC_CMD_R_FORM = 0x10,   // "R" (RC) variants of PUT/GET/list/sndsig, accepted and treated like the plain command
  MFC_CMD_S_FORM = 0x08,   // "S" variants
};

enum : u32 {  // MFC_RdAtomicStat
  MFC_PUTLLC_SUCCESS = 0, MFC_PUTLLC_FAILURE = 1, MFC_PUTLLUC_SUCCESS = 2, MFC_GETLLAR_SUCCESS = 4,
};

enum : u32 {  // SPU_RdEventStat bits
  MFC_TAG_STATUS_UPDATE_EVENT = 0x0001, MFC_LIST_STALL_NOTIFY_EVENT = 0x0002, MFC_COMMAND_QUEUE_AVAILABLE_EVENT = 0x0008,
  SPU_IN_MBOX_AVAILABLE_EVENT = 0x0010, SPU_DECREMENTER_EVENT = 0x0020, SPU_OUT_INTR_MBOX_AVAILABLE_EVENT = 0x0040,
  SPU_OUT_MBOX_AVAILABLE_EVENT = 0x0080, SPU_SIGNAL_NOTIFY_2_AVAILABLE_EVENT = 0x0100, SPU_SIGNAL_NOTIFY_1_AVAILABLE_EVENT = 0x0200,
  MFC_LLR_LOST_EVENT = 0x0400, MFC_PRIV_ATTN_EVENT = 0x0800, MFC_MULTI_SRC_SYNC_EVENT = 0x1000,
};

// lv2 stop-and-signal codes handled by the kernel (SpuThread in lv2 mode)
enum : u32 {
  SYS_SPU_THREAD_STOP_YIELD = 0x0100, SYS_SPU_THREAD_STOP_GROUP_EXIT = 0x0101, SYS_SPU_THREAD_STOP_THREAD_EXIT = 0x0102,
  SYS_SPU_THREAD_STOP_RECEIVE_EVENT = 0x0110, SYS_SPU_THREAD_STOP_TRY_RECEIVE_EVENT = 0x0111, SYS_SPU_THREAD_STOP_SWITCH_SYSTEM_MODULE = 0x0120,
};

constexpr u32 kTimebaseHz = 79800000;

enum class StopReason : u32 {
  None = 0,       // still running (run() returned because the instruction budget was used up)
  Stop,           // `stop`/`stopd`: code in `code`
  Halt,           // heq/hgt/hlgt condition true: code = 0
  Terminated,     // request_stop() while running or blocked on a channel
  Fault,          // unrecoverable (DMA error, unknown channel...): message in fault_message()
};

class Spu;

// What the surrounding system provides to one SPU.
class SpuEnv {
 public:
  virtual ~SpuEnv() = default;
  // Host pointer for [ea, ea+size) of the guest's main storage (or of another SPU's local storage), null when not accessible.
  virtual u8* map_ea(u64 ea, u32 size) = 0;
  // `stop` with 14-bit signal type `code`: return true to keep running (the SPU continues after the stop), false to stop it.
  virtual bool on_stop(Spu&, u32 code) { (void)code; return false; }
  // Value written to SPU_WrOutIntrMbox (after any value pending in the out mailbox); return true when consumed (lv2 syscall emulation).
  virtual bool on_out_intr_mbox(Spu&, u32 value) { (void)value; return false; }
  // Signal notification register of another SPU (MFC_SNDSIG to a problem-state address): true when ea belongs to one.
  virtual bool sndsig(u64 ea, u32 value) { (void)ea; (void)value; return false; }
};

// One SPU: 128 registers, 256 KiB local store, channels, MFC. Runs on the calling thread (run) or on its own host thread
// (SpuThread). PPU-side interaction (mailboxes, signals) is thread safe.
class Spu {
 public:
  explicit Spu(SpuEnv* env = nullptr);
  ~Spu();
  Spu(const Spu&) = delete;
  Spu& operator=(const Spu&) = delete;

  // ---- state (only touch while the SPU is not running, except through the thread safe API below) ----
  Quad r[128];
  u32 pc = 0;
  u8* ls() { return ls_.data(); }
  const u8* ls() const { return ls_.data(); }
  void reset();  // registers, channels, MFC and local store cleared, pc 0
  void set_env(SpuEnv* e) { env_ = e; }
  SpuEnv* env() const { return env_; }
  u32 id = 0;  // used in log messages

  // Local store helpers (big-endian, quadword wrap rules do not apply: plain byte access, address masked to 18 bits).
  u32 ls_r32(u32 a) const { u32 v; std::memcpy(&v, ls_.data() + (a & kLsMask), 4); return be32(v); }
  void ls_w32(u32 a, u32 v) { v = be32(v); std::memcpy(ls_.data() + (a & kLsMask), &v, 4); }
  Quad ls_rq(u32 a) const { Quad q; std::memcpy(q.b, ls_.data() + (a & 0x3FFF0), 16); return q; }
  void ls_wq(u32 a, const Quad& q) { std::memcpy(ls_.data() + (a & 0x3FFF0), q.b, 16); }

  // Executes until a stop condition or `max_insns` instructions (0 = unlimited).
  StopReason run(u64 max_insns = 0);
  // Asks a running/blocked SPU to return from run() with StopReason::Terminated (thread safe, sticky until clear_stop_request).
  void request_stop();
  void set_ls_watch(u32 lo, u32 hi) { lsw_lo_ = lo; lsw_hi_ = hi; }
  void dump_pc_ring() const;
  void clear_stop_request() { stop_req_.store(false); }
  bool stop_requested() const { return stop_req_.load(std::memory_order_relaxed); }
  u32 stop_code() const { return stop_code_; }
  const std::string& fault_message() const { return fault_msg_; }
  u64 instructions() const { return icount_; }

  // ---- PPU side (thread safe) ----
  // Inbound mailbox (4 entries). False when full, unless `overwrite`: then the newest entry is replaced (what a PPE mailbox write does).
  bool push_in_mbox(u32 v, bool overwrite = false);
  // The SPU stops executing at the next check (a few hundred instructions) until set_paused(false); blocking channel waits are not interrupted.
  void set_paused(bool p);
  // Outbound mailbox / outbound interrupt mailbox. False when empty.
  bool pop_out_mbox(u32& v);
  bool pop_out_intr_mbox(u32& v);
  // Blocks (up to timeout_us, 0 = forever) until a value is available.
  bool wait_out_mbox(u32& v, u64 timeout_us);
  u32 in_mbox_count();
  u32 out_mbox_count();
  // Signal notification 1/2: overwrite or OR mode (set_snr_mode: bit0 -> SNR1 OR mode, bit1 -> SNR2 OR mode).
  void write_snr(int n, u32 v);
  void set_snr_mode(u32 bits);
  // Wake up any channel wait (used when external state changed, e.g. a stop request or an event).
  void notify();
  // Raises SPU_EVENT bits from outside (e.g. LLR lost is detected lazily, this is for tests and the system).
  void raise_events(u32 bits);

  // Channel access by the interpreter (public for tests of the channel semantics). rdch returns false when the SPU was told to stop.
  bool rdch(u32 ch, u32& v);
  bool wrch(u32 ch, u32 v);
  u32 rchcnt(u32 ch);
  u32 rchcnt_locked(u32 ch);
  void idle_poll();

  // Reservation: true when the line reserved by the last getllar still holds the data read.
  bool reservation_intact();

  u32 fpscr[4] = {0, 0, 0, 0};

 private:
  friend class SpuInterp;
  bool mfc_command(u32 cmd);
  bool mfc_transfer(u32 cmd);
  bool mfc_list(u32 cmd, u32 list_ls, u32 list_size, u32 lsa, u32 eah, u32 tag, u32 first_elem_offset);
  bool mfc_atomic(u32 cmd);
  bool dma_copy(bool put, u32 lsa, u64 ea, u32 size);
  void fault(const std::string& msg);
  u32 event_status_locked();
  bool wait_locked(std::unique_lock<std::mutex>& lk, const std::function<bool()>& pred);

  SpuEnv* env_;
  std::vector<u8> ls_;
  std::atomic<bool> stop_req_{false};
  u32 stop_code_ = 0;
  std::string fault_msg_;
  u64 icount_ = 0;
  u32 lsw_lo_ = 0, lsw_hi_ = 0;  // debugging: trace quadword loads/stores in [lo, hi) (set_ls_watch)
  void lswatch(bool write, u32 addr, u32 pc);
  u32 ring_[256] = {};  // debugging: the last executed pcs while a LS watch is set
  u32 ring_i_ = 0;

  std::mutex m_;
  std::condition_variable cv_;
  // channels
  u32 in_mbox_[4] = {0, 0, 0, 0};
  u32 in_cnt_ = 0;
  u32 out_mbox_ = 0;
  bool out_valid_ = false;
  u32 out_intr_ = 0;
  bool out_intr_valid_ = false;
  u32 snr_[2] = {0, 0};
  bool snr_valid_[2] = {false, false};
  u32 snr_or_ = 0;
  u32 ev_mask_ = 0;
  u32 ev_latched_ = 0;
  u32 srr0_ = 0;
  // decrementer
  u32 dec_start_ = 0;
  u64 dec_tb0_ = 0;
  bool dec_expired_seen_ = false;
  bool dec_armed_ = false;
  u64 last_get_ea_ = ~0ull;
  u32 last_get_lsa_ = 0, last_get_size_ = 0;
  u32 idle_polls_ = 0;  // consecutive channel count reads that found nothing: a polling SPU program is slowed down so it does not spin a host core
  std::atomic<bool> pause_req_{false};
  // MFC command parameters
  u32 mfc_lsa_ = 0, mfc_eah_ = 0, mfc_eal_ = 0, mfc_size_ = 0, mfc_tag_ = 0;
  u32 tag_mask_ = 0;
  u32 tag_stat_ = 0;
  bool tag_stat_valid_ = false;
  u32 tag_update_ = 0;
  // stalled list DMA per tag
  struct ListState {
    bool active = false;
    u32 cmd = 0, list_ls = 0, list_size = 0, offset = 0, lsa = 0, eah = 0;
  };
  ListState lists_[32];
  u32 stall_tags_ = 0;       // tags whose list is stalled (waiting for the acknowledge)
  u32 stall_status_ = 0;     // MFC_RdListStallStat pending
  bool stall_status_valid_ = false;
  // reservation
  bool res_valid_ = false;
  u64 res_ea_ = 0;
  u8 res_data_[128];
  u8* res_ptr_ = nullptr;
  u32 atomic_stat_ = 0;
  bool atomic_stat_valid_ = false;
};

// The mutex that makes getllar/putllc/putllc-unconditional atomic. Host code that updates a line an SPU may hold a reservation on (PPU side of
// SPURS queues) takes it around its read-modify-write, so the SPU's putllc fails (or happens entirely before/after).
std::mutex& reservation_mutex();

// ---- disassembler and tools -----------------------------------------------------------------------------------------------
// Text of one instruction word at `pc` (branch targets resolved).
std::string disassemble(u32 word, u32 pc);
// Name of the instruction or "" when the word does not decode.
const char* mnemonic(u32 word);

// ---- SPU ELF images ---------------------------------------------------------------------------------------------------
enum : s32 { SYS_SPU_SEGMENT_TYPE_COPY = 1, SYS_SPU_SEGMENT_TYPE_FILL = 2, SYS_SPU_SEGMENT_TYPE_INFO = 4 };

struct Segment {  // as sys_spu_segment: copy from main storage `addr`, fill with `addr`, or info (ignored)
  s32 type = 0;
  u32 ls = 0;
  u32 size = 0;
  u32 addr = 0;
};

struct Image {
  u32 entry = 0;
  std::vector<Segment> segs;
};

// Parses a big-endian ELF32 (EM_SPU = 0x17) held in `data`; segment `addr` fields are offsets into `data` plus `src_base`.
// Returns the empty string on success, else the reason.
std::string parse_spu_elf(const u8* data, size_t size, u32 src_base, Image& out);

// ---- lv2 level: thread groups ---------------------------------------------------------------------------------------------
enum : s32 {
  LV2_OK = 0,
  LV2_EAGAIN = static_cast<s32>(0x80010001), LV2_EINVAL = static_cast<s32>(0x80010002), LV2_ENOMEM = static_cast<s32>(0x80010004),
  LV2_ESRCH = static_cast<s32>(0x80010005), LV2_ENOENT = static_cast<s32>(0x80010006), LV2_EBUSY = static_cast<s32>(0x8001000A),
  LV2_EFAULT = static_cast<s32>(0x8001000D), LV2_ESTAT = static_cast<s32>(0x8001000F), LV2_EALIGN = static_cast<s32>(0x80010010),
  LV2_ENOTCONN = static_cast<s32>(0x80010016), LV2_EISCONN = static_cast<s32>(0x80010015), LV2_EEXIST = static_cast<s32>(0x80010014), LV2_ETIMEDOUT = static_cast<s32>(0x8001000B),
};

enum : s32 {
  SYS_SPU_THREAD_GROUP_TYPE_NORMAL = 0x00, SYS_SPU_THREAD_GROUP_TYPE_SYSTEM = 0x02, SYS_SPU_THREAD_GROUP_TYPE_MEMORY_FROM_CONTAINER = 0x04,
  SYS_SPU_THREAD_GROUP_TYPE_NON_CONTEXT = 0x08, SYS_SPU_THREAD_GROUP_TYPE_EXCLUSIVE_NON_CONTEXT = 0x18,
  SYS_SPU_THREAD_GROUP_TYPE_COOPERATE_WITH_SYSTEM = 0x20,
};
enum : u32 { SYS_SPU_THREAD_GROUP_JOIN_GROUP_EXIT = 1, SYS_SPU_THREAD_GROUP_JOIN_ALL_THREADS_EXIT = 2, SYS_SPU_THREAD_GROUP_JOIN_TERMINATED = 4 };
enum : u32 { SYS_SPU_THREAD_GROUP_EVENT_RUN = 1, SYS_SPU_THREAD_GROUP_EVENT_EXCEPTION = 2, SYS_SPU_THREAD_GROUP_EVENT_SYSTEM_MODULE = 4 };
enum : u64 {
  SYS_SPU_THREAD_GROUP_EVENT_RUN_KEY = 0xFFFFFFFF53505500ull, SYS_SPU_THREAD_GROUP_EVENT_EXCEPTION_KEY = 0xFFFFFFFF53505503ull,
  SYS_SPU_THREAD_GROUP_EVENT_SYSTEM_MODULE_KEY = 0xFFFFFFFF53505504ull, SYS_SPU_THREAD_EVENT_USER_KEY = 0xFFFFFFFF53505501ull,
  SYS_SPU_THREAD_EVENT_DMA_KEY = 0xFFFFFFFF53505502ull,
};
enum : u32 { SYS_SPU_THREAD_EVENT_USER = 1, SYS_SPU_THREAD_EVENT_DMA = 2, SYS_SPU_THREAD_EVENT_USER_MASK_ALL = 3 };
enum class GroupState : u32 { NotInitialized, Initialized, Ready, Waiting, Suspended, WaitingAndSuspended, Running, Stopped, Destroyed };

constexpr u32 kSpuThreadBase = 0xF0000000;  // EA window of the local storage of the thread in slot n: base + n * 0x100000
constexpr u32 kSpuThreadStride = 0x100000;
constexpr u32 kSpuSnr1Offset = 0x5400C, kSpuSnr2Offset = 0x5C00C;
constexpr u32 kMaxSpus = 6;  // SPUs usable by a game

// Host services the lv2 layer needs.
struct SystemHost {
  u8* mem = nullptr;                     // base of the 4 GiB guest reservation (guest ea -> mem + ea)
  u64 mem_size = 0x100000000ull;
  std::function<bool(u32 ea, u32 size)> is_mapped;  // optional: false -> DMA fault instead of touching unmapped memory
  // Event queue / port plumbing (queue ids are the ids of the PPU kernel's queues).
  std::function<s32(u32 queue, u64 source, u64 d1, u64 d2, u64 d3)> send_event;
  // Blocking receive for sys_spu_thread_receive_event: true when an event was taken; false on timeout (poll again) or dead queue (err set).
  std::function<bool(u32 queue, u64 out[4], u64 timeout_us, s32& err)> receive_event;
  std::function<s32(u32 queue)> queue_exists;      // optional: 0 when the queue exists
  std::function<s32(u32 flag, u64 bit, bool impatient)> event_flag_set_bit;  // optional: SPU->event flag (outbound interrupt mailbox code 128/192)
  std::function<void(const std::string&)> log;    // optional diagnostics
  std::function<void(const std::string&)> fatal;  // optional; default: print and abort
};

class SpuSystem;

struct SpuThreadInit {
  Image image;
  u64 args[4] = {0, 0, 0, 0};
  std::string name;
  u32 option = 0;
};

class SpuThread : public SpuEnv {
 public:
  SpuThread(SpuSystem& sys, u32 id, u32 group_id, u32 index);
  ~SpuThread() override;
  u32 id() const { return id_; }
  u32 group_id() const { return group_id_; }
  u32 index() const { return index_; }  // slot in the group
  Spu& spu() { return spu_; }
  const std::string& name() const { return init_.name; }
  // SpuEnv
  u8* map_ea(u64 ea, u32 size) override;
  bool on_stop(Spu&, u32 code) override;
  bool on_out_intr_mbox(Spu&, u32 value) override;
  bool sndsig(u64 ea, u32 value) override;

 private:
  friend class SpuSystem;
  void body();
  SpuSystem& sys_;
  u32 id_, group_id_, index_;
  Spu spu_;
  SpuThreadInit init_;
  std::thread th_;
  bool finished_ = false;
  bool exited_normally_ = false;   // sys_spu_thread_exit
  s32 exit_status_ = 0;
  u32 slot_ = ~0u;                 // physical SPU slot while running
  struct Bound { u32 queue = 0; bool used = false; };
  Bound spuq_[64];                 // sys_spu_thread_bind_queue
  u32 spup_queue_[64] = {};        // sys_spu_thread_connect_event: spup -> event queue
  bool spup_used_[64] = {};
  u64 cfg_ = 0;
};

struct JoinResult {
  u32 cause = 0;
  s32 status = 0;
};

class SpuSystem {
 public:
  explicit SpuSystem(SystemHost host);
  ~SpuSystem();
  SpuSystem(const SpuSystem&) = delete;
  SpuSystem& operator=(const SpuSystem&) = delete;
  const SystemHost& host() const { return host_; }

  // ---- groups ----
  s32 group_create(u32 num, s32 prio, s32 type, const std::string& name, u32* id);
  s32 group_destroy(u32 id);
  s32 group_start(u32 id);
  s32 group_join(u32 id, JoinResult* out, u64 timeout_us = 0);   // blocks until every thread stopped
  s32 group_terminate(u32 id, s32 value);
  s32 group_suspend(u32 id);
  s32 group_resume(u32 id);
  s32 group_yield(u32 id);
  s32 group_set_priority(u32 id, s32 prio);
  s32 group_get_priority(u32 id, s32* prio);
  s32 group_connect_event(u32 id, u32 queue, u32 et);
  s32 group_disconnect_event(u32 id, u32 et);
  s32 group_connect_event_all_threads(u32 id, u32 queue, u64 req, u8* spup_out);
  s32 group_disconnect_event_all_threads(u32 id, u32 spup);
  GroupState group_state(u32 id);

  // ---- threads ----
  s32 thread_initialize(u32 group_id, u32 spu_num, const SpuThreadInit& init, u32* thread_id);
  s32 thread_set_argument(u32 thread_id, const u64 args[4]);
  s32 thread_get_exit_status(u32 thread_id, s32* status);
  s32 thread_write_ls(u32 thread_id, u32 lsa, u64 value, u32 size);
  s32 thread_read_ls(u32 thread_id, u32 lsa, u64* value, u32 size);
  s32 thread_write_snr(u32 thread_id, u32 number, u32 value);
  s32 thread_write_spu_mb(u32 thread_id, u32 value);
  s32 thread_set_spu_cfg(u32 thread_id, u64 value);
  s32 thread_get_spu_cfg(u32 thread_id, u64* value);
  s32 thread_connect_event(u32 thread_id, u32 queue, u32 et, u32 spup);
  s32 thread_disconnect_event(u32 thread_id, u32 et, u32 spup);
  s32 thread_bind_queue(u32 thread_id, u32 queue, u32 spuq_num);
  s32 thread_unbind_queue(u32 thread_id, u32 spuq_num);
  SpuThread* find_thread(u32 thread_id);  // valid until its group is destroyed

  // Stops every running thread (used on process exit).
  void shutdown();

 private:
  friend class SpuThread;
  struct Group;
  Group* find_group_locked(u32 id);
  void thread_stopped(SpuThread& t);
  void schedule_locked();
  void finish_group_locked(Group& g, u32 cause_if_all_exit);
  void fatal(const std::string& msg);
  u8* resolve(u64 ea, u32 size);
  SystemHost host_;
  std::mutex m_;
  std::condition_variable cv_;
  std::map<u32, std::unique_ptr<Group>> groups_;
  u32 next_group_ = 0x04000100;
  u32 next_thread_ = 0x06000000;
  u32 free_slots_;
  bool slot_used_[kMaxSpus] = {};
  SpuThread* slot_thread_[kMaxSpus] = {};
};

}  // namespace ps3rt::spu
