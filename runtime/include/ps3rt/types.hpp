// Basic types and lv2 error codes shared by the run-time.
#pragma once
#include <cstddef>
#include <cstdint>

namespace ps3rt {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using s8 = std::int8_t;
using s16 = std::int16_t;
using s32 = std::int32_t;
using s64 = std::int64_t;

// Guest effective addresses are 32 bit.
using ea_t = u32;

// lv2 / cell error codes (returned in r3 as signed 32 bit values; the bit pattern is what the guest sees).
enum : u32 {
  CELL_OK = 0,
  CELL_EAGAIN = 0x80010001,
  CELL_EINVAL = 0x80010002,
  CELL_ENOSYS = 0x80010003,
  CELL_ENOMEM = 0x80010004,
  CELL_ESRCH = 0x80010005,
  CELL_ENOENT = 0x80010006,
  CELL_ENOEXEC = 0x80010007,
  CELL_EDEADLK = 0x80010008,
  CELL_EPERM = 0x80010009,
  CELL_EBUSY = 0x8001000A,
  CELL_ETIMEDOUT = 0x8001000B,
  CELL_EABORT = 0x8001000C,
  CELL_EFAULT = 0x8001000D,
  CELL_ESTAT = 0x8001000F,
  CELL_EALIGN = 0x80010010,
  CELL_EKRESOURCE = 0x80010011,
  CELL_EISDIR = 0x80010012,
  CELL_ECANCELED = 0x80010013,
  CELL_EEXIST = 0x80010014,
  CELL_EISCONN = 0x80010015,
  CELL_ENOTCONN = 0x80010016,
  CELL_EAUTHFAIL = 0x80010017,
  CELL_ENOTMSELF = 0x80010018,
  CELL_ESYSVER = 0x80010019,
  CELL_EAUTHFATAL = 0x8001001A,
  CELL_EDOM = 0x8001001B,
  CELL_ERANGE = 0x8001001C,
  CELL_EILSEQ = 0x8001001D,
  CELL_EFPOS = 0x8001001E,
  CELL_EINTR = 0x8001001F,
  CELL_EFBIG = 0x80010020,
  CELL_EMLINK = 0x80010021,
  CELL_ENFILE = 0x80010022,
  CELL_ENOSPC = 0x80010023,
  CELL_ENOTTY = 0x80010024,
  CELL_EPIPE = 0x80010025,
  CELL_EROFS = 0x80010026,
  CELL_ESPIPE = 0x80010027,
  CELL_E2BIG = 0x80010028,
  CELL_EACCES = 0x80010029,
  CELL_EBADF = 0x8001002A,
  CELL_EIO = 0x8001002B,
  CELL_EMFILE = 0x8001002C,
  CELL_ENODEV = 0x8001002D,
  CELL_ENOTDIR = 0x8001002E,
  CELL_ENXIO = 0x8001002F,
  CELL_EBADMSG = 0x80010030,
  CELL_EINPROGRESS = 0x80010031,
  CELL_EMSGSIZE = 0x80010032,
  CELL_ENAMETOOLONG = 0x80010033,
  CELL_ENOLCK = 0x80010034,
  CELL_ENOTEMPTY = 0x80010035,
  CELL_ENOTSUP = 0x80010036,
  CELL_EFSSPECIFIC = 0x80010037,
  CELL_EOVERFLOW = 0x80010038,
  CELL_ENOTMOUNTED = 0x80010039,
  CELL_ENOTSDATA = 0x8001003A,
};

// Memory map of the guest address space (see Memory in memory.hpp).
namespace map {
constexpr ea_t kUserBase = 0x00010000;     // EBOOT and module images are placed by the translated program
constexpr ea_t kLibcHeap = 0x20000000;     // malloc family
constexpr u32 kLibcHeapSize = 0x10000000;
constexpr ea_t kUserMem = 0x30000000;      // sys_memory_allocate
constexpr u32 kUserMemSize = 0x0D500000;   // 213 MiB, what a game sees from sys_memory_get_user_memory_size
constexpr ea_t kMmapper = 0x40000000;      // sys_mmapper_*, sys_vm_*
constexpr u32 kMmapperSize = 0x40000000;
constexpr ea_t kRsxIo = 0x80000000;        // RSX io mappings (sys_rsx_context_iomap)
constexpr u32 kRsxIoSize = 0x10000000;
constexpr ea_t kRsxLocal = 0xC0000000;     // RSX local memory aperture (backed by the Gpu implementation)
constexpr u32 kRsxLocalSize = 0x10000000;
constexpr ea_t kStacks = 0xD0000000;       // thread stacks, the main thread first
constexpr u32 kStacksSize = 0x10000000;
constexpr ea_t kSpuRegs = 0xE0000000;      // SPU problem state (reserved, SPU agent)
constexpr u32 kSpuRegsSize = 0x10000000;
}  // namespace map

}  // namespace ps3rt
