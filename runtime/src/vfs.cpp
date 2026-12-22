#include "ps3rt/vfs.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <string>
#include <cstring>
#include <system_error>

#include <sys/stat.h>
#if defined(_WIN32)
#include <io.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace ps3rt {

namespace {

int seek64(FILE* f, s64 off, int whence) {
#if defined(_WIN32)
  return _fseeki64(f, off, whence);
#else
  return fseeko(f, static_cast<off_t>(off), whence);
#endif
}
s64 tell64(FILE* f) {
#if defined(_WIN32)
  return _ftelli64(f);
#else
  return ftello(f);
#endif
}

u32 errno_to_cell(int e) {
  switch (e) {
    case 0: return CELL_OK;
    case ENOENT: return CELL_ENOENT;
    case EEXIST: return CELL_EEXIST;
    case EACCES: case EPERM: return CELL_EACCES;
    case ENOTDIR: return CELL_ENOTDIR;
    case EISDIR: return CELL_EISDIR;
    case ENOTEMPTY: return CELL_ENOTEMPTY;
    case ENOSPC: return CELL_ENOSPC;
    case EBADF: return CELL_EBADF;
    case EMFILE: return CELL_EMFILE;
    case EINVAL: return CELL_EINVAL;
    case EROFS: return CELL_EROFS;
    case ENAMETOOLONG: return CELL_ENAMETOOLONG;
    case EFBIG: return CELL_EFBIG;
    default: return CELL_EIO;
  }
}
u32 ec_to_cell(const std::error_code& ec) { return ec ? errno_to_cell(ec.value()) : CELL_OK; }

bool ieq(const std::string& a, const std::string& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i)
    if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
  return true;
}

bool host_stat(const fs::path& p, FsStat* out) {
#if defined(_WIN32)
  struct _stat64 st;
  if (_wstat64(p.c_str(), &st) != 0) return false;
#else
  struct stat st;
  if (::stat(p.c_str(), &st) != 0) return false;
#endif
  const bool dir = (st.st_mode & S_IFMT) == S_IFDIR;
  out->mode = (dir ? CELL_FS_S_IFDIR : CELL_FS_S_IFREG) | (dir ? 0777u : 0666u);
  out->uid = 0;
  out->gid = 0;
  out->atime = static_cast<s64>(st.st_atime);
  out->mtime = static_cast<s64>(st.st_mtime);
  out->ctime = static_cast<s64>(st.st_ctime);
  out->size = dir ? 4096 : static_cast<u64>(st.st_size);
  out->blksize = 4096;
  return true;
}

}  // namespace

std::string Vfs::normalize(const std::string& guest) {
  std::vector<std::string> parts;
  std::string cur;
  auto flush = [&] {
    if (cur.empty() || cur == ".") {
    } else if (cur == "..") {
      if (!parts.empty()) parts.pop_back();
    } else {
      parts.push_back(cur);
    }
    cur.clear();
  };
  for (char c : guest) {
    if (c == '/' || c == '\\') flush();
    else cur.push_back(c);
  }
  flush();
  std::string out;
  for (auto& p : parts) out += "/" + p;
  return out.empty() ? "/" : out;
}

void Vfs::mount(const std::string& prefix, const fs::path& host, bool ro) {
  std::lock_guard<std::mutex> lk(m_);
  const std::string np = normalize(prefix);
  mounts_.erase(std::remove_if(mounts_.begin(), mounts_.end(), [&](const Mount& m) { return m.prefix == np; }), mounts_.end());
  mounts_.push_back({np, host, ro});
}
void Vfs::set_fallback(Fallback f) {
  std::lock_guard<std::mutex> lk(m_);
  fallback_ = std::move(f);
}

void Vfs::unmount(const std::string& prefix) {
  std::lock_guard<std::mutex> lk(m_);
  const std::string np = normalize(prefix);
  mounts_.erase(std::remove_if(mounts_.begin(), mounts_.end(), [&](const Mount& m) { return m.prefix == np; }), mounts_.end());
}
bool Vfs::is_mounted(const std::string& prefix) const {
  std::lock_guard<std::mutex> lk(m_);
  const std::string np = normalize(prefix);
  for (auto& m : mounts_)
    if (m.prefix == np) return true;
  return false;
}

const Vfs::Mount* Vfs::find_mount(const std::string& norm) const {
  const Mount* best = nullptr;
  for (auto& m : mounts_) {
    if (norm.compare(0, m.prefix.size(), m.prefix) != 0) continue;
    if (norm.size() != m.prefix.size() && norm[m.prefix.size()] != '/') continue;
    if (!best || m.prefix.size() > best->prefix.size()) best = &m;
  }
  return best;
}

bool Vfs::resolve(const std::string& guest, fs::path& host, bool* ro) const {
  const std::string norm = normalize(guest);
  fs::path base;
  std::string rest;
  bool readonly = false;
  {
    std::lock_guard<std::mutex> lk(m_);
    const Mount* m = find_mount(norm);
    if (!m) return false;
    base = m->host;
    rest = norm.substr(m->prefix.size());
    readonly = m->ro;
  }
  fs::path cur = base;
  size_t pos = 0;
  while (pos < rest.size()) {
    const size_t next = rest.find('/', pos + 1);
    const std::string comp = rest.substr(pos + 1, next == std::string::npos ? std::string::npos : next - pos - 1);
    pos = next == std::string::npos ? rest.size() : next;
    fs::path cand = cur / comp;
    std::error_code ec;
    if (!fs::exists(cand, ec)) {
      // Host file systems are often case sensitive while the PS3 one is not: retry with a case-insensitive match.
      if (fs::is_directory(cur, ec)) {
        for (auto& e : fs::directory_iterator(cur, ec)) {
          if (ieq(e.path().filename().string(), comp)) {
            cand = e.path();
            break;
          }
        }
      }
    }
    cur = cand;
  }
  std::error_code ec2;
  if (!fs::exists(cur, ec2)) {
    Fallback fb;
    {
      std::lock_guard<std::mutex> lk(m_);
      fb = fallback_;
    }
    fs::path alt;
    if (fb && fb(guest, alt) && fs::exists(alt, ec2)) cur = alt;
  }
  host = cur;
  if (ro) *ro = readonly;
  return true;
}

u32 Vfs::open_(const std::string& path, u32 flags, u32* fd) {
  fs::path hp;
  bool ro = false;
  if (!resolve(path, hp, &ro)) return CELL_ENOENT;
  const u32 acc = flags & CELL_FS_O_ACCMODE;
  const bool want_write = acc != CELL_FS_O_RDONLY || (flags & (CELL_FS_O_CREAT | CELL_FS_O_TRUNC));
  std::error_code ec;
  const bool exists = fs::exists(hp, ec);
  if (exists && fs::is_directory(hp, ec)) return CELL_EISDIR;
  if (want_write && ro) return CELL_EROFS;
  if (!exists && !(flags & CELL_FS_O_CREAT)) return CELL_ENOENT;
  if (exists && (flags & CELL_FS_O_CREAT) && (flags & CELL_FS_O_EXCL)) return CELL_EEXIST;
  const char* mode;
  if (!exists || (flags & CELL_FS_O_TRUNC)) mode = "w+b";
  else if (acc == CELL_FS_O_RDONLY) mode = "rb";
  else mode = "r+b";
  FILE* f = std::fopen(hp.string().c_str(), mode);
  if (!f) return errno_to_cell(errno);
  auto file = std::make_shared<File>();
  file->f = f;
  file->append = (flags & CELL_FS_O_APPEND) != 0;
  file->writable = acc != CELL_FS_O_RDONLY;
  file->path = hp;
  std::lock_guard<std::mutex> lk(m_);
  *fd = next_fd_++;
  files_[*fd] = file;
  return CELL_OK;
}

u32 Vfs::close_(u32 fd) {
  std::shared_ptr<File> f;
  {
    std::lock_guard<std::mutex> lk(m_);
    auto it = files_.find(fd);
    if (it == files_.end()) return CELL_EBADF;
    f = it->second;
    files_.erase(it);
  }
  std::lock_guard<std::mutex> lk(io_);
  std::fclose(f->f);
  return CELL_OK;
}

#define PS3RT_GET_FILE(fd, var)                              \
  std::shared_ptr<File> var;                                 \
  {                                                          \
    std::lock_guard<std::mutex> lk_(m_);                     \
    auto it_ = files_.find(fd);                              \
    if (it_ == files_.end()) return CELL_EBADF;              \
    var = it_->second;                                       \
  }

u32 Vfs::read_(u32 fd, void* buf, u64 n, u64* nread) {
  PS3RT_GET_FILE(fd, f);
  std::lock_guard<std::mutex> lk(io_);
  const size_t got = n ? std::fread(buf, 1, static_cast<size_t>(n), f->f) : 0;
  if (nread) *nread = got;
  if (got < n && std::ferror(f->f)) return CELL_EIO;
  return CELL_OK;
}

u32 Vfs::write_(u32 fd, const void* buf, u64 n, u64* nwritten) {
  PS3RT_GET_FILE(fd, f);
  if (!f->writable) return CELL_EBADF;
  std::lock_guard<std::mutex> lk(io_);
  if (f->append) seek64(f->f, 0, SEEK_END);
  const size_t put = n ? std::fwrite(buf, 1, static_cast<size_t>(n), f->f) : 0;
  if (nwritten) *nwritten = put;
  if (put < n) return errno_to_cell(errno ? errno : ENOSPC);
  return CELL_OK;
}

u32 Vfs::lseek_(u32 fd, s64 offset, u32 whence, u64* pos) {
  PS3RT_GET_FILE(fd, f);
  if (whence > 2) return CELL_EINVAL;
  std::lock_guard<std::mutex> lk(io_);
  const int w = whence == 0 ? SEEK_SET : whence == 1 ? SEEK_CUR : SEEK_END;
  if (seek64(f->f, offset, w) != 0) return CELL_EINVAL;
  if (pos) *pos = static_cast<u64>(tell64(f->f));
  return CELL_OK;
}

u32 Vfs::fstat_(u32 fd, FsStat* st) {
  PS3RT_GET_FILE(fd, f);
  std::lock_guard<std::mutex> lk(io_);
  std::fflush(f->f);
  if (!host_stat(f->path, st)) return CELL_EIO;
  return CELL_OK;
}

u32 Vfs::stat_(const std::string& path, FsStat* st) {
  fs::path hp;
  if (!resolve(path, hp)) return CELL_ENOENT;
  if (!host_stat(hp, st)) return CELL_ENOENT;
  return CELL_OK;
}

u32 Vfs::ftruncate_(u32 fd, u64 size) {
  PS3RT_GET_FILE(fd, f);
  if (!f->writable) return CELL_EBADF;
  std::lock_guard<std::mutex> lk(io_);
  std::fflush(f->f);
  std::error_code ec;
  fs::resize_file(f->path, size, ec);
  return ec_to_cell(ec);
}

u32 Vfs::truncate_(const std::string& path, u64 size) {
  fs::path hp;
  bool ro = false;
  if (!resolve(path, hp, &ro)) return CELL_ENOENT;
  if (ro) return CELL_EROFS;
  std::error_code ec;
  if (!fs::exists(hp, ec)) return CELL_ENOENT;
  fs::resize_file(hp, size, ec);
  return ec_to_cell(ec);
}

u32 Vfs::fsync(u32 fd) {
  PS3RT_GET_FILE(fd, f);
  std::lock_guard<std::mutex> lk(io_);
  std::fflush(f->f);
  return CELL_OK;
}

u32 Vfs::mkdir_(const std::string& path) {
  fs::path hp;
  bool ro = false;
  if (!resolve(path, hp, &ro)) return CELL_ENOENT;
  if (ro) return CELL_EROFS;
  std::error_code ec;
  if (fs::exists(hp, ec)) return CELL_EEXIST;
  if (!fs::exists(hp.parent_path(), ec)) return CELL_ENOENT;
  fs::create_directory(hp, ec);
  return ec_to_cell(ec);
}

u32 Vfs::rmdir_(const std::string& path) {
  fs::path hp;
  bool ro = false;
  if (!resolve(path, hp, &ro)) return CELL_ENOENT;
  if (ro) return CELL_EROFS;
  std::error_code ec;
  if (!fs::exists(hp, ec)) return CELL_ENOENT;
  if (!fs::is_directory(hp, ec)) return CELL_ENOTDIR;
  if (!fs::is_empty(hp, ec)) return CELL_ENOTEMPTY;
  fs::remove(hp, ec);
  return ec_to_cell(ec);
}

u32 Vfs::unlink_(const std::string& path) {
  fs::path hp;
  bool ro = false;
  if (!resolve(path, hp, &ro)) return CELL_ENOENT;
  if (ro) return CELL_EROFS;
  std::error_code ec;
  if (!fs::exists(hp, ec)) return CELL_ENOENT;
  if (fs::is_directory(hp, ec)) return CELL_EISDIR;
  fs::remove(hp, ec);
  return ec_to_cell(ec);
}

u32 Vfs::rename_(const std::string& from, const std::string& to) {
  fs::path a, b;
  bool ra = false, rb = false;
  if (!resolve(from, a, &ra) || !resolve(to, b, &rb)) return CELL_ENOENT;
  if (ra || rb) return CELL_EROFS;
  std::error_code ec;
  if (!fs::exists(a, ec)) return CELL_ENOENT;
  fs::rename(a, b, ec);
  return ec_to_cell(ec);
}

u32 Vfs::opendir_(const std::string& path, u32* fd) {
  fs::path hp;
  if (!resolve(path, hp)) return CELL_ENOENT;
  std::error_code ec;
  if (!fs::exists(hp, ec)) return CELL_ENOENT;
  if (!fs::is_directory(hp, ec)) return CELL_ENOTDIR;
  auto d = std::make_shared<Dir>();
  d->entries.push_back({CELL_FS_TYPE_DIRECTORY, "."});
  d->entries.push_back({CELL_FS_TYPE_DIRECTORY, ".."});
  std::vector<FsDirent> list;
  for (auto& e : fs::directory_iterator(hp, ec)) {
    std::error_code ec2;
    list.push_back({e.is_directory(ec2) ? CELL_FS_TYPE_DIRECTORY : CELL_FS_TYPE_REGULAR, e.path().filename().string()});
  }
  std::sort(list.begin(), list.end(), [](const FsDirent& a, const FsDirent& b) { return a.name < b.name; });
  d->entries.insert(d->entries.end(), list.begin(), list.end());
  std::lock_guard<std::mutex> lk(m_);
  *fd = next_fd_++;
  dirs_[*fd] = d;
  return CELL_OK;
}

u32 Vfs::readdir_(u32 fd, FsDirent* ent, bool* have) {
  std::lock_guard<std::mutex> lk(m_);
  auto it = dirs_.find(fd);
  if (it == dirs_.end()) return CELL_EBADF;
  Dir& d = *it->second;
  if (d.next >= d.entries.size()) {
    *have = false;
    return CELL_OK;
  }
  *ent = d.entries[d.next++];
  *have = true;
  return CELL_OK;
}

u32 Vfs::closedir_(u32 fd) {
  std::lock_guard<std::mutex> lk(m_);
  return dirs_.erase(fd) ? CELL_OK : CELL_EBADF;
}

u32 Vfs::disk_free(const std::string& path, u64* free_bytes, u64* total_bytes) {
  fs::path hp;
  if (!resolve(path, hp)) return CELL_ENOENT;
  std::error_code ec;
  while (!fs::exists(hp, ec) && hp.has_parent_path() && hp != hp.parent_path()) hp = hp.parent_path();
  const auto info = fs::space(hp, ec);
  if (ec) return ec_to_cell(ec);
  *free_bytes = info.available;
  *total_bytes = info.capacity;
  return CELL_OK;
}

}  // namespace ps3rt

namespace ps3rt {
namespace {
template <typename T> std::string ptr_val(const T* p) { return p ? "&" : "null"; }
inline std::string ptr_val(const void* p) { return p ? "buf" : "null"; }
}
u32 Vfs::open(const std::string& path, u32 flags, u32* fd) {
  const u32 r = open_(path, flags, fd);
  if (trace) {
    char tmp[16];
    std::snprintf(tmp, sizeof tmp, "0x%08x", r);
    trace(std::string("open(") + "path=\"" + path + "\"" + ", " + "flags=" + std::to_string(static_cast<long long>(flags)) + ", " + "fd=" + ptr_val(fd) + ") = " + tmp + (r == 0 && fd ? " fd=" + std::to_string(*fd) : std::string()));
  }
  return r;
}
u32 Vfs::close(u32 fd) {
  const u32 r = close_(fd);
  if (trace) {
    char tmp[16];
    std::snprintf(tmp, sizeof tmp, "0x%08x", r);
    trace(std::string("close(") + "fd=" + std::to_string(static_cast<long long>(fd)) + ") = " + tmp);
  }
  return r;
}
u32 Vfs::read(u32 fd, void* buf, u64 n, u64* nread) {
  const u32 r = read_(fd, buf, n, nread);
  if (trace) {
    char tmp[16];
    std::snprintf(tmp, sizeof tmp, "0x%08x", r);
    trace(std::string("read(") + "fd=" + std::to_string(static_cast<long long>(fd)) + ", " + "buf=" + ptr_val(buf) + ", " + "n=" + std::to_string(static_cast<long long>(n)) + ", " + "nread=" + ptr_val(nread) + ") = " + tmp + (r == 0 && nread ? " nread=" + std::to_string(*nread) : std::string()));
  }
  return r;
}
u32 Vfs::write(u32 fd, const void* buf, u64 n, u64* nwritten) {
  const u32 r = write_(fd, buf, n, nwritten);
  if (trace) {
    char tmp[16];
    std::snprintf(tmp, sizeof tmp, "0x%08x", r);
    trace(std::string("write(") + "fd=" + std::to_string(static_cast<long long>(fd)) + ", " + "buf=" + ptr_val(buf) + ", " + "n=" + std::to_string(static_cast<long long>(n)) + ", " + "nwritten=" + ptr_val(nwritten) + ") = " + tmp);
  }
  return r;
}
u32 Vfs::lseek(u32 fd, s64 offset, u32 whence, u64* pos) {
  const u32 r = lseek_(fd, offset, whence, pos);
  if (trace) {
    char tmp[16];
    std::snprintf(tmp, sizeof tmp, "0x%08x", r);
    trace(std::string("lseek(") + "fd=" + std::to_string(static_cast<long long>(fd)) + ", " + "offset=" + std::to_string(static_cast<long long>(offset)) + ", " + "whence=" + std::to_string(static_cast<long long>(whence)) + ", " + "pos=" + ptr_val(pos) + ") = " + tmp + (r == 0 && pos ? " pos=" + std::to_string(*pos) : std::string()));
  }
  return r;
}
u32 Vfs::fstat(u32 fd, FsStat* st) {
  const u32 r = fstat_(fd, st);
  if (trace) {
    char tmp[16];
    std::snprintf(tmp, sizeof tmp, "0x%08x", r);
    trace(std::string("fstat(") + "fd=" + std::to_string(static_cast<long long>(fd)) + ", " + "st=" + ptr_val(st) + ") = " + tmp + (r == 0 && st ? " size=" + std::to_string(st->size) : std::string()));
  }
  return r;
}
u32 Vfs::stat(const std::string& path, FsStat* st) {
  const u32 r = stat_(path, st);
  if (trace) {
    char tmp[16];
    std::snprintf(tmp, sizeof tmp, "0x%08x", r);
    trace(std::string("stat(") + "path=\"" + path + "\"" + ", " + "st=" + ptr_val(st) + ") = " + tmp + (r == 0 && st ? " size=" + std::to_string(st->size) : std::string()));
  }
  return r;
}
u32 Vfs::ftruncate(u32 fd, u64 size) {
  const u32 r = ftruncate_(fd, size);
  if (trace) {
    char tmp[16];
    std::snprintf(tmp, sizeof tmp, "0x%08x", r);
    trace(std::string("ftruncate(") + "fd=" + std::to_string(static_cast<long long>(fd)) + ", " + "size=" + std::to_string(static_cast<long long>(size)) + ") = " + tmp);
  }
  return r;
}
u32 Vfs::truncate(const std::string& path, u64 size) {
  const u32 r = truncate_(path, size);
  if (trace) {
    char tmp[16];
    std::snprintf(tmp, sizeof tmp, "0x%08x", r);
    trace(std::string("truncate(") + "path=\"" + path + "\"" + ", " + "size=" + std::to_string(static_cast<long long>(size)) + ") = " + tmp);
  }
  return r;
}
u32 Vfs::mkdir(const std::string& path) {
  const u32 r = mkdir_(path);
  if (trace) {
    char tmp[16];
    std::snprintf(tmp, sizeof tmp, "0x%08x", r);
    trace(std::string("mkdir(") + "path=\"" + path + "\"" + ") = " + tmp);
  }
  return r;
}
u32 Vfs::rmdir(const std::string& path) {
  const u32 r = rmdir_(path);
  if (trace) {
    char tmp[16];
    std::snprintf(tmp, sizeof tmp, "0x%08x", r);
    trace(std::string("rmdir(") + "path=\"" + path + "\"" + ") = " + tmp);
  }
  return r;
}
u32 Vfs::unlink(const std::string& path) {
  const u32 r = unlink_(path);
  if (trace) {
    char tmp[16];
    std::snprintf(tmp, sizeof tmp, "0x%08x", r);
    trace(std::string("unlink(") + "path=\"" + path + "\"" + ") = " + tmp);
  }
  return r;
}
u32 Vfs::rename(const std::string& from, const std::string& to) {
  const u32 r = rename_(from, to);
  if (trace) {
    char tmp[16];
    std::snprintf(tmp, sizeof tmp, "0x%08x", r);
    trace(std::string("rename(") + "from=\"" + from + "\"" + ", " + "to=\"" + to + "\"" + ") = " + tmp);
  }
  return r;
}
u32 Vfs::opendir(const std::string& path, u32* fd) {
  const u32 r = opendir_(path, fd);
  if (trace) {
    char tmp[16];
    std::snprintf(tmp, sizeof tmp, "0x%08x", r);
    trace(std::string("opendir(") + "path=\"" + path + "\"" + ", " + "fd=" + ptr_val(fd) + ") = " + tmp + (r == 0 && fd ? " fd=" + std::to_string(*fd) : std::string()));
  }
  return r;
}
u32 Vfs::readdir(u32 fd, FsDirent* ent, bool* have) {
  const u32 r = readdir_(fd, ent, have);
  if (trace) {
    char tmp[16];
    std::snprintf(tmp, sizeof tmp, "0x%08x", r);
    trace(std::string("readdir(") + "fd=" + std::to_string(static_cast<long long>(fd)) + ", " + "ent=" + ptr_val(ent) + ", " + "have=" + ptr_val(have) + ") = " + tmp + (r == 0 && have && *have && ent ? std::string(" name=") + ent->name : std::string(" end")));
  }
  return r;
}
u32 Vfs::closedir(u32 fd) {
  const u32 r = closedir_(fd);
  if (trace) {
    char tmp[16];
    std::snprintf(tmp, sizeof tmp, "0x%08x", r);
    trace(std::string("closedir(") + "fd=" + std::to_string(static_cast<long long>(fd)) + ") = " + tmp);
  }
  return r;
}

}  // namespace ps3rt
