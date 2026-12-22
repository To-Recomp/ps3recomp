// lv2 file system syscalls (sys_fs_*), also the implementation behind the cellFs* library functions.
#include <cstring>

#include "internal.hpp"

namespace ps3rt {

namespace {
Vfs& V() { return Runtime::get().vfs; }
inline u64 C(u32 code) { return R(code); }
constexpr u32 kStatSize = 52;
constexpr u32 kDirentSize = 258;

void put_stat(Memory& m, ea_t p, const FsStat& s) {
  m.w32(p + 0, s.mode);
  m.w32(p + 4, static_cast<u32>(s.uid));
  m.w32(p + 8, static_cast<u32>(s.gid));
  m.w64(p + 12, static_cast<u64>(s.atime));
  m.w64(p + 20, static_cast<u64>(s.mtime));
  m.w64(p + 28, static_cast<u64>(s.ctime));
  m.w64(p + 36, s.size);
  m.w64(p + 44, s.blksize);
}

bool path_ok(Args& a, int i, std::string* out) {
  if (!a.ptr(i) || !a.mem.is_mapped(a.ptr(i), 1)) return false;
  *out = a.mem.read_cstr(a.ptr(i), 1024);
  return true;
}
}  // namespace

u64 sc_fs_open(Args& a) {
  // (path, flags, u32* fd, mode, arg*, size)
  std::string path;
  if (!path_ok(a, 0, &path) || !a.mem.is_mapped(a.ptr(2), 4)) return C(CELL_EFAULT);
  u32 fd = 0;
  const u32 r = V().open(path, a.u32_(1), &fd);
  if (r == CELL_OK) a.mem.w32(a.ptr(2), fd);
  else if (Runtime::get().cfg.trace_syscalls) log(LogLevel::Info, "[fs] open(%s) failed 0x%08x", path.c_str(), r);
  return C(r);
}

u64 sc_fs_read(Args& a) {
  // (fd, buf, nbytes, u64* nread)
  const u64 n = a.u64_(2);
  if (n && !a.mem.is_mapped(a.ptr(1), n)) return C(CELL_EFAULT);
  u64 got = 0;
  const u32 r = V().read(a.u32_(0), a.mem.base() + a.ptr(1), n, &got);
  if (a.ptr(3)) a.mem.w64(a.ptr(3), got);
  return C(r);
}

u64 sc_fs_write(Args& a) {
  const u64 n = a.u64_(2);
  if (n && !a.mem.is_mapped(a.ptr(1), n)) return C(CELL_EFAULT);
  u64 put = 0;
  const u32 r = V().write(a.u32_(0), a.mem.base() + a.ptr(1), n, &put);
  if (a.ptr(3)) a.mem.w64(a.ptr(3), put);
  return C(r);
}

u64 sc_fs_close(Args& a) { return C(V().close(a.u32_(0))); }

u64 sc_fs_opendir(Args& a) {
  std::string path;
  if (!path_ok(a, 0, &path) || !a.mem.is_mapped(a.ptr(1), 4)) return C(CELL_EFAULT);
  u32 fd = 0;
  const u32 r = V().opendir(path, &fd);
  if (r == CELL_OK) a.mem.w32(a.ptr(1), fd);
  return C(r);
}

u64 sc_fs_readdir(Args& a) {
  // (fd, CellFsDirent*, u64* nread)
  if (!a.mem.is_mapped(a.ptr(1), kDirentSize) || !a.mem.is_mapped(a.ptr(2), 8)) return C(CELL_EFAULT);
  FsDirent e;
  bool have = false;
  const u32 r = V().readdir(a.u32_(0), &e, &have);
  if (r != CELL_OK) return C(r);
  if (!have) {
    a.mem.w64(a.ptr(2), 0);
    return C(CELL_OK);
  }
  a.mem.fill(a.ptr(1), 0, kDirentSize);
  a.mem.w8(a.ptr(1), e.type);
  const size_t n = std::min<size_t>(e.name.size(), 255);
  a.mem.w8(a.ptr(1) + 1, static_cast<u8>(n));
  a.mem.write(a.ptr(1) + 2, e.name.data(), n);
  a.mem.w64(a.ptr(2), kDirentSize);
  return C(CELL_OK);
}

u64 sc_fs_closedir(Args& a) { return C(V().closedir(a.u32_(0))); }

u64 sc_fs_stat(Args& a) {
  std::string path;
  if (!path_ok(a, 0, &path) || !a.mem.is_mapped(a.ptr(1), kStatSize)) return C(CELL_EFAULT);
  FsStat st;
  const u32 r = V().stat(path, &st);
  if (r == CELL_OK) put_stat(a.mem, a.ptr(1), st);
  else if (Runtime::get().cfg.trace_syscalls || Runtime::get().cfg.log_hle) log(LogLevel::Info, "[fs] stat(%s) failed 0x%08x", path.c_str(), r);
  return C(r);
}

u64 sc_fs_fstat(Args& a) {
  if (!a.mem.is_mapped(a.ptr(1), kStatSize)) return C(CELL_EFAULT);
  FsStat st;
  const u32 r = V().fstat(a.u32_(0), &st);
  if (r == CELL_OK) put_stat(a.mem, a.ptr(1), st);
  return C(r);
}

u64 sc_fs_mkdir(Args& a) {
  std::string path;
  if (!path_ok(a, 0, &path)) return C(CELL_EFAULT);
  return C(V().mkdir(path));
}
u64 sc_fs_rmdir(Args& a) {
  std::string path;
  if (!path_ok(a, 0, &path)) return C(CELL_EFAULT);
  return C(V().rmdir(path));
}
u64 sc_fs_unlink(Args& a) {
  std::string path;
  if (!path_ok(a, 0, &path)) return C(CELL_EFAULT);
  return C(V().unlink(path));
}
u64 sc_fs_rename(Args& a) {
  std::string from, to;
  if (!path_ok(a, 0, &from) || !path_ok(a, 1, &to)) return C(CELL_EFAULT);
  return C(V().rename(from, to));
}

u64 sc_fs_lseek(Args& a) {
  // (fd, s64 offset, s32 whence, u64* pos)
  if (!a.mem.is_mapped(a.ptr(3), 8)) return C(CELL_EFAULT);
  u64 pos = 0;
  const u32 r = V().lseek(a.u32_(0), a.s64_(1), a.u32_(2), &pos);
  if (r == CELL_OK) a.mem.w64(a.ptr(3), pos);
  return C(r);
}

u64 sc_fs_fsync(Args& a) { return C(V().fsync(a.u32_(0))); }
u64 sc_fs_ftruncate(Args& a) { return C(V().ftruncate(a.u32_(0), a.u64_(1))); }
u64 sc_fs_truncate(Args& a) {
  std::string path;
  if (!path_ok(a, 0, &path)) return C(CELL_EFAULT);
  return C(V().truncate(path, a.u64_(1)));
}

u64 sc_fs_access(Args& a) {
  std::string path;
  if (!path_ok(a, 0, &path)) return C(CELL_EFAULT);
  FsStat st;
  return C(V().stat(path, &st));
}

u64 sc_fs_disk_free(Args& a) {
  // (path, u64* total_free, u64* avail_free)
  std::string path;
  if (!path_ok(a, 0, &path) || !a.mem.is_mapped(a.ptr(1), 8) || !a.mem.is_mapped(a.ptr(2), 8)) return C(CELL_EFAULT);
  u64 f = 0, t = 0;
  const u32 r = V().disk_free(path, &f, &t);
  if (r == CELL_OK) {
    a.mem.w64(a.ptr(1), f);
    a.mem.w64(a.ptr(2), f);
  }
  return C(r);
}

u64 sc_fs_get_block_size(Args& a) {
  // (path, u64* sector_size, u64* block_size, u64* arg4, s32* out_flags)
  if (!a.mem.is_mapped(a.ptr(1), 8) || !a.mem.is_mapped(a.ptr(2), 8)) return C(CELL_EFAULT);
  a.mem.w64(a.ptr(1), 0x200);
  a.mem.w64(a.ptr(2), 0x1000);
  if (a.ptr(3) && a.mem.is_mapped(a.ptr(3), 8)) a.mem.w64(a.ptr(3), 0x1000);
  if (a.ptr(4) && a.mem.is_mapped(a.ptr(4), 4)) a.mem.w32(a.ptr(4), 0);
  return C(CELL_OK);
}
u64 sc_fs_fget_block_size(Args& a) { return sc_fs_get_block_size(a); }

void register_syscalls_fs(Runtime&) {
  add_syscall("sys_fs_open", sc_fs_open);
  add_syscall("sys_fs_read", sc_fs_read);
  add_syscall("sys_fs_write", sc_fs_write);
  add_syscall("sys_fs_close", sc_fs_close);
  add_syscall("sys_fs_opendir", sc_fs_opendir);
  add_syscall("sys_fs_readdir", sc_fs_readdir);
  add_syscall("sys_fs_closedir", sc_fs_closedir);
  add_syscall("sys_fs_stat", sc_fs_stat);
  add_syscall("sys_fs_fstat", sc_fs_fstat);
  add_syscall("sys_fs_mkdir", sc_fs_mkdir);
  add_syscall("sys_fs_rmdir", sc_fs_rmdir);
  add_syscall("sys_fs_unlink", sc_fs_unlink);
  add_syscall("sys_fs_rename", sc_fs_rename);
  add_syscall("sys_fs_lseek", sc_fs_lseek);
  add_syscall("sys_fs_fsync", sc_fs_fsync);
  add_syscall("sys_fs_fdatasync", sc_fs_fsync);
  add_syscall("sys_fs_ftruncate", sc_fs_ftruncate);
  add_syscall("sys_fs_truncate", sc_fs_truncate);
  add_syscall("sys_fs_access", sc_fs_access);
  add_syscall("sys_fs_disk_free", sc_fs_disk_free);
  add_syscall("sys_fs_get_block_size", sc_fs_get_block_size);
  add_syscall("sys_fs_fget_block_size", sc_fs_fget_block_size);
}

}  // namespace ps3rt
