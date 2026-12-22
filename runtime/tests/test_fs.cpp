// sys_fs_* through the syscall path: guest path mapping, file operations, directory listing, error codes. The structures read back
// follow the CellFsStat (52 bytes) / CellFsDirent (258 bytes) layouts of the SDK.
#include <fstream>

#include "fixture.hpp"

using namespace ps3rt;
namespace fs = std::filesystem;

int main() {
  TestRuntime t("fs");
  Memory& m = t.mem();
  auto x = t.make_ctx();
  const fs::path hdd0 = t.root / "user" / "hdd0";

  // path mapping
  {
    fs::path hp;
    CHECK(t.rt->vfs.resolve("/dev_hdd0/game/ABC", hp));
    CHECK(hp == hdd0 / "game" / "ABC");
    CHECK(t.rt->vfs.resolve("/dev_hdd0//game/./ABC/../ABC/", hp));  // normalised
    CHECK(hp == hdd0 / "game" / "ABC");
    CHECK(t.rt->vfs.resolve("/dev_bdvd/PS3_GAME/USRDIR", hp));
    CHECK(hp == t.root / "bdvd" / "PS3_GAME" / "USRDIR");
    CHECK(t.rt->vfs.resolve("/app_home/x", hp));
    CHECK(hp == t.root / "bdvd" / "PS3_GAME" / "USRDIR" / "x");
    CHECK(!t.rt->vfs.resolve("/etc/passwd", hp));            // no mount
    CHECK(!t.rt->vfs.resolve("/dev_hdd0/../../etc/passwd", hp));  // ".." cannot leave the mount
    CHECK(!t.rt->vfs.resolve("/dev_hdd00/x", hp));           // prefix match is per component
  }

  const ea_t fdp = t.alloc(4), nrw = t.alloc(8), stat = t.alloc(64), dirent = t.alloc(264), buf = t.alloc(256);

  // create, write, seek, read, fstat
  const ea_t path = t.str("/dev_hdd0/tmp/data.bin");
  CHECK_EQ(static_cast<u32>(t.sc(x, "sys_fs_open", path, CELL_FS_O_RDWR | CELL_FS_O_CREAT, fdp, 0666, 0, 0)), 0u);
  const u32 fd = m.r32(fdp);
  CHECK(fd >= 3);
  m.write(buf, "HELLO WORLD", 11);
  CHECK_EQ(static_cast<u32>(t.sc(x, "sys_fs_write", fd, buf, 11, nrw)), 0u);
  CHECK_EQ(m.r64(nrw), 11ull);
  const ea_t pos = t.alloc(8);
  CHECK_EQ(static_cast<u32>(t.sc(x, "sys_fs_lseek", fd, static_cast<u64>(-5), 2, pos)), 0u);  // SEEK_END - 5
  CHECK_EQ(m.r64(pos), 6ull);
  CHECK_EQ(static_cast<u32>(t.sc(x, "sys_fs_read", fd, buf + 64, 100, nrw)), 0u);
  CHECK_EQ(m.r64(nrw), 5ull);  // only "WORLD" remains
  CHECK(m.read_cstr(buf + 64, 5) == "WORLD");
  CHECK_EQ(static_cast<u32>(t.sc(x, "sys_fs_fstat", fd, stat)), 0u);
  CHECK_EQ(m.r32(stat), 0100000u | 0666u);  // regular file
  CHECK_EQ(m.r64(stat + 36), 11ull);        // size at +36 (packed layout)
  CHECK_EQ(static_cast<u32>(t.sc(x, "sys_fs_ftruncate", fd, 5)), 0u);
  CHECK_EQ(static_cast<u32>(t.sc(x, "sys_fs_close", fd)), 0u);
  CHECK_EQ(static_cast<u32>(t.sc(x, "sys_fs_close", fd)), CELL_EBADF);
  CHECK_EQ(fs::file_size(hdd0 / "tmp" / "data.bin"), 5u);  // the host file really is there and truncated

  // open flags: EXCL on an existing file, missing file without CREAT, directory
  CHECK_EQ(static_cast<u32>(t.sc(x, "sys_fs_open", path, CELL_FS_O_RDWR | CELL_FS_O_CREAT | CELL_FS_O_EXCL, fdp, 0, 0, 0)), CELL_EEXIST);
  CHECK_EQ(static_cast<u32>(t.sc(x, "sys_fs_open", t.str("/dev_hdd0/tmp/none"), 0, fdp, 0, 0, 0)), CELL_ENOENT);
  CHECK_EQ(static_cast<u32>(t.sc(x, "sys_fs_open", t.str("/dev_hdd0/tmp"), 0, fdp, 0, 0, 0)), CELL_EISDIR);
  // O_TRUNC empties, O_APPEND appends
  CHECK_EQ(static_cast<u32>(t.sc(x, "sys_fs_open", path, CELL_FS_O_WRONLY | CELL_FS_O_APPEND, fdp, 0, 0, 0)), 0u);
  m.write(buf, "xy", 2);
  t.sc(x, "sys_fs_write", m.r32(fdp), buf, 2, nrw);
  t.sc(x, "sys_fs_close", m.r32(fdp));
  CHECK_EQ(fs::file_size(hdd0 / "tmp" / "data.bin"), 7u);
  CHECK_EQ(static_cast<u32>(t.sc(x, "sys_fs_open", path, CELL_FS_O_WRONLY | CELL_FS_O_TRUNC, fdp, 0, 0, 0)), 0u);
  t.sc(x, "sys_fs_close", m.r32(fdp));
  CHECK_EQ(fs::file_size(hdd0 / "tmp" / "data.bin"), 0u);

  // stat of a directory and a missing path
  CHECK_EQ(static_cast<u32>(t.sc(x, "sys_fs_stat", t.str("/dev_hdd0/tmp"), stat)), 0u);
  CHECK_EQ(m.r32(stat), 0040000u | 0777u);
  CHECK_EQ(static_cast<u32>(t.sc(x, "sys_fs_stat", t.str("/dev_hdd0/nothing"), stat)), CELL_ENOENT);

  // mkdir / rename / listing / unlink / rmdir
  CHECK_EQ(static_cast<u32>(t.sc(x, "sys_fs_mkdir", t.str("/dev_hdd0/d1"), 0777)), 0u);
  CHECK_EQ(static_cast<u32>(t.sc(x, "sys_fs_mkdir", t.str("/dev_hdd0/d1"), 0777)), CELL_EEXIST);
  CHECK_EQ(static_cast<u32>(t.sc(x, "sys_fs_mkdir", t.str("/dev_hdd0/no/parent"), 0777)), CELL_ENOENT);
  CHECK_EQ(static_cast<u32>(t.sc(x, "sys_fs_rename", path, t.str("/dev_hdd0/d1/b.bin"))), 0u);
  { std::ofstream f(hdd0 / "d1" / "a.txt"); f << "a"; }
  CHECK_EQ(static_cast<u32>(t.sc(x, "sys_fs_opendir", t.str("/dev_hdd0/d1"), fdp)), 0u);
  std::vector<std::pair<int, std::string>> ents;
  for (;;) {
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_fs_readdir", m.r32(fdp), dirent, nrw)), 0u);
    if (m.r64(nrw) == 0) break;
    CHECK_EQ(m.r64(nrw), 258ull);
    ents.emplace_back(m.r8(dirent), m.read_cstr(dirent + 2, 255));
    CHECK_EQ(m.r8(dirent + 1), static_cast<u8>(ents.back().second.size()));  // d_namlen
  }
  CHECK_EQ(static_cast<u32>(t.sc(x, "sys_fs_closedir", m.r32(fdp))), 0u);
  CHECK_EQ(ents.size(), 4u);
  CHECK(ents[0] == std::make_pair(1, std::string(".")));       // type 1 = directory
  CHECK(ents[1] == std::make_pair(1, std::string("..")));
  CHECK(ents[2] == std::make_pair(2, std::string("a.txt")));   // type 2 = regular, sorted by name
  CHECK(ents[3] == std::make_pair(2, std::string("b.bin")));
  CHECK_EQ(static_cast<u32>(t.sc(x, "sys_fs_rmdir", t.str("/dev_hdd0/d1"))), CELL_ENOTEMPTY);
  CHECK_EQ(static_cast<u32>(t.sc(x, "sys_fs_unlink", t.str("/dev_hdd0/d1/a.txt"))), 0u);
  CHECK_EQ(static_cast<u32>(t.sc(x, "sys_fs_unlink", t.str("/dev_hdd0/d1/b.bin"))), 0u);
  CHECK_EQ(static_cast<u32>(t.sc(x, "sys_fs_unlink", t.str("/dev_hdd0/d1/b.bin"))), CELL_ENOENT);
  CHECK_EQ(static_cast<u32>(t.sc(x, "sys_fs_rmdir", t.str("/dev_hdd0/d1"))), 0u);
  CHECK(!fs::exists(hdd0 / "d1"));
  CHECK_EQ(static_cast<u32>(t.sc(x, "sys_fs_truncate", t.str("/dev_hdd0/tmp/none"), 0)), CELL_ENOENT);

  // read-only disc: reads work, every modification is EROFS
  {
    std::ofstream f(t.root / "bdvd" / "PS3_GAME" / "USRDIR" / "Data.PAK", std::ios::binary);
    f << "0123456789";
  }
  // case insensitive lookup (the host is usually case sensitive, the console file system is not)
  CHECK_EQ(static_cast<u32>(t.sc(x, "sys_fs_open", t.str("/dev_bdvd/PS3_GAME/USRDIR/data.pak"), 0, fdp, 0, 0, 0)), 0u);
  CHECK_EQ(static_cast<u32>(t.sc(x, "sys_fs_read", m.r32(fdp), buf, 4, nrw)), 0u);
  CHECK(m.read_cstr(buf, 4) == "0123");
  t.sc(x, "sys_fs_close", m.r32(fdp));
  CHECK_EQ(static_cast<u32>(t.sc(x, "sys_fs_open", t.str("/dev_bdvd/PS3_GAME/USRDIR/new.bin"), CELL_FS_O_WRONLY | CELL_FS_O_CREAT, fdp, 0, 0, 0)), CELL_EROFS);
  CHECK_EQ(static_cast<u32>(t.sc(x, "sys_fs_mkdir", t.str("/dev_bdvd/x"), 0777)), CELL_EROFS);
  CHECK_EQ(static_cast<u32>(t.sc(x, "sys_fs_unlink", t.str("/dev_bdvd/PS3_GAME/USRDIR/Data.PAK"))), CELL_EROFS);

  // a bad buffer is a fault, not a crash (0xA0000000 is outside every region the run-time maps; low addresses are mapped for the boot structures)
  CHECK_EQ(static_cast<u32>(t.sc(x, "sys_fs_stat", t.str("/dev_hdd0/tmp"), 0xA0000000)), CELL_EFAULT);
  return TEST_RESULT();
}
