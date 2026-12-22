// Virtual file system: guest paths (/dev_bdvd, /app_home, /dev_hdd0 ...) mapped onto host directories, an fd table and the file
// operations behind sys_fs_* and cellFs*. All methods return CELL_* error codes (as u32, 0 = OK) and are thread safe.
#pragma once
#include <cstdio>
#include <functional>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "ps3rt/types.hpp"

namespace ps3rt {

enum : u32 {
  CELL_FS_O_RDONLY = 0x000000,
  CELL_FS_O_WRONLY = 0x000001,
  CELL_FS_O_RDWR = 0x000002,
  CELL_FS_O_ACCMODE = 0x000003,
  CELL_FS_O_APPEND = 0x000008,
  CELL_FS_O_CREAT = 0x000200,
  CELL_FS_O_TRUNC = 0x000400,
  CELL_FS_O_EXCL = 0x000800,
};
enum : u32 { CELL_FS_S_IFDIR = 0040000, CELL_FS_S_IFREG = 0100000 };
enum : u8 { CELL_FS_TYPE_DIRECTORY = 1, CELL_FS_TYPE_REGULAR = 2 };

struct FsStat {
  u32 mode = 0;
  s32 uid = 0, gid = 0;
  s64 atime = 0, mtime = 0, ctime = 0;
  u64 size = 0;
  u64 blksize = 4096;
};

struct FsDirent {
  u8 type = 0;
  std::string name;
};

class Vfs {
 public:
  // Mounts `host` under the guest prefix (e.g. "/dev_bdvd"). `read_only` makes every modification fail with EROFS.
  void mount(const std::string& guest_prefix, const std::filesystem::path& host, bool read_only);
  void unmount(const std::string& guest_prefix);
  bool is_mounted(const std::string& guest_prefix) const;
  // Host path for a guest path, honouring "." / ".." and (on case sensitive hosts) falling back to a case-insensitive match of
  // existing components. Empty optional when no mount covers the path. `read_only` is set from the mount.
  bool resolve(const std::string& guest, std::filesystem::path& host, bool* read_only = nullptr) const;

  // Consulted when a resolved path does not exist: may name another host file (used to present a decrypted X.prx where the game
  // looks for the encrypted X.SPRX). Return false for no alias.
  using Fallback = std::function<bool(const std::string& guest, std::filesystem::path& host)>;
  void set_fallback(Fallback f);
  // When set, every operation below is reported (path/arguments and result) for --trace-fs.
  std::function<void(const std::string&)> trace;

  u32 open(const std::string& path, u32 flags, u32* fd);
  u32 close(u32 fd);
  u32 read(u32 fd, void* buf, u64 n, u64* nread);
  u32 write(u32 fd, const void* buf, u64 n, u64* nwritten);
  u32 lseek(u32 fd, s64 offset, u32 whence, u64* pos);
  u32 fstat(u32 fd, FsStat* st);
  u32 stat(const std::string& path, FsStat* st);
  u32 ftruncate(u32 fd, u64 size);
  u32 truncate(const std::string& path, u64 size);
  u32 fsync(u32 fd);
  u32 mkdir(const std::string& path);
  u32 rmdir(const std::string& path);
  u32 unlink(const std::string& path);
  u32 rename(const std::string& from, const std::string& to);
  u32 opendir(const std::string& path, u32* fd);
  // Next entry ("." and ".." first); `have` false at the end.
  u32 readdir(u32 fd, FsDirent* ent, bool* have);
  u32 closedir(u32 fd);
  // Free space of the mount holding `path`.
  u32 disk_free(const std::string& path, u64* free_bytes, u64* total_bytes);

 private:
  struct Mount {
    std::string prefix;
    std::filesystem::path host;
    bool ro;
  };
  struct File {
    FILE* f = nullptr;
    bool append = false;
    bool writable = false;
    std::filesystem::path path;
  };
  struct Dir {
    std::vector<FsDirent> entries;
    size_t next = 0;
  };
  u32 open_(const std::string& path, u32 flags, u32* fd);
  u32 close_(u32 fd);
  u32 read_(u32 fd, void* buf, u64 n, u64* nread);
  u32 write_(u32 fd, const void* buf, u64 n, u64* nwritten);
  u32 lseek_(u32 fd, s64 offset, u32 whence, u64* pos);
  u32 fstat_(u32 fd, FsStat* st);
  u32 stat_(const std::string& path, FsStat* st);
  u32 ftruncate_(u32 fd, u64 size);
  u32 truncate_(const std::string& path, u64 size);
  u32 mkdir_(const std::string& path);
  u32 rmdir_(const std::string& path);
  u32 unlink_(const std::string& path);
  u32 rename_(const std::string& from, const std::string& to);
  u32 opendir_(const std::string& path, u32* fd);
  u32 readdir_(u32 fd, FsDirent* ent, bool* have);
  u32 closedir_(u32 fd);
  static std::string normalize(const std::string& guest);
  const Mount* find_mount(const std::string& norm) const;

  mutable std::mutex m_;
  Fallback fallback_;
  std::vector<Mount> mounts_;
  std::map<u32, std::shared_ptr<File>> files_;
  std::map<u32, std::shared_ptr<Dir>> dirs_;
  u32 next_fd_ = 3;
  // A file object is used outside the table lock so slow I/O does not block other fds; this guards its FILE* position.
  std::mutex io_;
};

}  // namespace ps3rt
