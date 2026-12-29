// cellGame (boot check, content permission, game data, PARAM.SFO parameters) and cellSaveData.
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>

#include "libs.hpp"

namespace ps3rt {
namespace {

namespace fs = std::filesystem;
Runtime& RT() { return Runtime::get(); }
Runtime::Libs& L() { return *Runtime::get().libs; }
constexpr u32 CELL_GAME_ERROR_NOTFOUND = 0x8002cb04, CELL_GAME_ERROR_BROKEN = 0x8002cb05, CELL_GAME_ERROR_PARAM = 0x8002cb07,
              CELL_GAME_ERROR_NOTPATCH = 0x8002cb27, CELL_GAME_ERROR_FAILURE = 0x8002cb22, CELL_GAME_ERROR_BUSY = 0x8002cb23;
constexpr s32 kSizeNotCalc = -1;

bool read_file(const fs::path& p, std::vector<u8>& out) {
  std::ifstream f(p, std::ios::binary);
  if (!f) return false;
  out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return true;
}

bool load_sfo(const std::string& guest_dir, Sfo& sfo) {
  fs::path hp;
  if (!RT().vfs.resolve(guest_dir + "/PARAM.SFO", hp)) return false;
  std::vector<u8> d;
  return read_file(hp, d) && sfo.parse(d);
}

void put_size(Memory& m, ea_t p, s32 hdd_free_kb, s32 size_kb, s32 sys_kb) {
  m.w32(p, static_cast<u32>(hdd_free_kb));
  m.w32(p + 4, static_cast<u32>(size_kb));
  m.w32(p + 8, static_cast<u32>(sys_kb));
}

s32 hdd_free_kb() {
  u64 f = 0, t = 0;
  if (RT().vfs.disk_free("/dev_hdd0", &f, &t) != CELL_OK) return 40 * 1024 * 1024 - 256;
  return static_cast<s32>(std::min<u64>(f / 1024, 0x7FFFFFFF));
}

void put_str(Memory& m, ea_t p, const std::string& s, u32 cap) {
  m.fill(p, 0, cap);
  m.write(p, s.data(), std::min<size_t>(s.size(), cap - 1));
}

u64 cellGameBootCheck(Args& a) {
  // (u32* type, u32* attributes, CellGameContentSize* size, char dirName[32])
  if (!a.ptr(0) || !a.ptr(1)) return R(CELL_GAME_ERROR_PARAM);
  Runtime::Libs::Game& g = L().game;
  std::lock_guard<std::mutex> lk(g.m);
  g.perm_sfo = Sfo();
  const bool have = load_sfo("/dev_bdvd/PS3_GAME", g.perm_sfo);
  if (!have) log(LogLevel::Warn, "cellGameBootCheck: /dev_bdvd/PS3_GAME/PARAM.SFO not readable");
  g.mode = 1;
  g.dir.clear();
  a.mem.w32(a.ptr(0), 1);  // CELL_GAME_GAMETYPE_DISC
  a.mem.w32(a.ptr(1), 0);
  if (a.ptr(2)) put_size(a.mem, a.ptr(2), hdd_free_kb(), kSizeNotCalc, 4);
  if (a.ptr(3)) put_str(a.mem, a.ptr(3), "", 32);  // dirName: empty for a disc boot
  return R(CELL_OK);
}

u64 cellGameDataCheck(Args& a) {
  // (u32 type, const char* dirName, CellGameContentSize* size)
  const u32 type = a.u32_(0);
  if (type - 1 >= 3 || (type != 1 && !a.ptr(1))) return R(CELL_GAME_ERROR_PARAM);
  Runtime::Libs::Game& g = L().game;
  std::lock_guard<std::mutex> lk(g.m);
  const std::string name = type == 1 ? std::string() : a.mem.read_cstr(a.ptr(1), 32);
  const std::string dir = type == 1 ? "/dev_bdvd/PS3_GAME" : "/dev_hdd0/game/" + name;
  g.perm_sfo = Sfo();
  const bool have = load_sfo(dir, g.perm_sfo);
  if (a.ptr(2)) put_size(a.mem, a.ptr(2), hdd_free_kb(), have ? kSizeNotCalc : 0, have ? 0 : 0);
  g.mode = type == 1 ? 1 : 3;
  g.dir = name;
  g.can_create = type == 3;
  log(LogLevel::Info, "cellGameDataCheck(type %u, '%s') -> %s", type, dir.c_str(), have ? "exists" : "CELL_GAME_RET_NONE");
  return have ? R(CELL_OK) : R(2);  // CELL_GAME_RET_NONE
}

u64 cellGameContentPermit(Args& a) {
  // (char contentInfoPath[128], char usrdirPath[128])
  if (!a.ptr(0) || !a.ptr(1)) return R(CELL_GAME_ERROR_PARAM);
  Runtime::Libs::Game& g = L().game;
  std::lock_guard<std::mutex> lk(g.m);
  if (g.mode == 0) return R(CELL_GAME_ERROR_FAILURE);
  const std::string dir = g.dir.empty() ? "/dev_bdvd/PS3_GAME" : "/dev_hdd0/game/" + g.dir;
  if (g.created) {
    // Finalise the game data created with cellGameCreateGameData: PARAM.SFO is written now.
    fs::path hp;
    if (RT().vfs.resolve(dir + "/PARAM.SFO", hp)) {
      const auto bytes = g.perm_sfo.serialize();
      std::ofstream f(hp, std::ios::binary | std::ios::trunc);
      f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    g.created = false;
  }
  put_str(a.mem, a.ptr(0), dir, 128);
  put_str(a.mem, a.ptr(1), dir + "/USRDIR", 128);
  g.mode = 0;
  return R(CELL_OK);
}

u64 cellGameCreateGameData(Args& a) {
  // (CellGameSetInitParams* init, char tmpContentInfoPath[128], char tmpUsrdirPath[128])
  if (!a.ptr(0) || !a.ptr(1) || !a.ptr(2)) return R(CELL_GAME_ERROR_PARAM);
  Runtime::Libs::Game& g = L().game;
  std::lock_guard<std::mutex> lk(g.m);
  if (g.mode != 3 || !g.can_create) return R(CELL_GAME_ERROR_FAILURE);
  const std::string title = a.mem.read_cstr(a.ptr(0), 128), title_id = a.mem.read_cstr(a.ptr(0) + 128, 9),
                    version = a.mem.read_cstr(a.ptr(0) + 140, 5);
  const std::string dir = "/dev_hdd0/game/" + g.dir;
  RT().vfs.mkdir(dir);
  RT().vfs.mkdir(dir + "/USRDIR");
  g.perm_sfo.set_string("CATEGORY", "GD", 4);
  g.perm_sfo.set_string("TITLE", title, 128);
  g.perm_sfo.set_string("TITLE_ID", title_id, 16);
  g.perm_sfo.set_string("VERSION", version, 8);
  g.created = true;
  put_str(a.mem, a.ptr(1), dir, 128);
  put_str(a.mem, a.ptr(2), dir + "/USRDIR", 128);
  return R(CELL_OK);
}

u64 cellGameDeleteGameData(Args& a) {
  if (!a.ptr(0)) return R(CELL_GAME_ERROR_PARAM);
  const std::string name = a.mem.read_cstr(a.ptr(0), 32);
  fs::path hp;
  if (name.empty() || name.find('/') != std::string::npos || name.find("..") != std::string::npos) return R(CELL_GAME_ERROR_PARAM);
  if (!RT().vfs.resolve("/dev_hdd0/game/" + name, hp)) return R(CELL_GAME_ERROR_NOTFOUND);
  std::error_code ec;
  if (!fs::exists(hp, ec)) return R(CELL_GAME_ERROR_NOTFOUND);
  fs::remove_all(hp, ec);
  return R(CELL_OK);
}

u64 cellGameContentErrorDialog(Args& a) {
  log(LogLevel::Warn, "cellGameContentErrorDialog(type=%d, errNeedSizeKB=%d, dir=%s): auto-confirmed", a.s32_(0), a.s32_(1),
      a.ptr(2) ? a.mem.read_cstr(a.ptr(2), 32).c_str() : "");
  return R(CELL_OK);
}

u64 cellGamePatchCheck(Args& a) {
  if (a.ptr(0)) put_size(a.mem, a.ptr(0), hdd_free_kb(), kSizeNotCalc, 4);
  return R(CELL_GAME_ERROR_NOTPATCH);  // there is no patch for a disc running from a directory
}

std::string title_key(u32 id) {
  if (id == 0) return "TITLE_" + std::string(RT().system_language() < 10 ? "0" : "") + std::to_string(RT().system_language());
  if (id == 1) return "TITLE";
  char b[32];
  std::snprintf(b, sizeof b, "TITLE_%02u", id - 2);
  return b;
}

u64 cellGameGetParamInt(Args& a) {
  // (int id, int* value)
  const u32 id = a.u32_(0);
  if (!a.ptr(1)) return R(CELL_GAME_ERROR_PARAM);
  Runtime::Libs::Game& g = L().game;
  const char* key = id == 102 ? "PARENTAL_LEVEL" : id == 103 ? "RESOLUTION" : id == 104 ? "SOUND_FORMAT" : nullptr;
  if (!key) return R(CELL_GAME_ERROR_PARAM);
  std::lock_guard<std::mutex> lk(g.m);
  a.mem.w32(a.ptr(1), g.perm_sfo.get_int(key, 0));
  return R(CELL_OK);
}

u64 cellGameGetParamString(Args& a) {
  // (int id, char* buf, u32 bufsize)
  const u32 id = a.u32_(0), size = a.u32_(2);
  if (!a.ptr(1) || size == 0) return R(CELL_GAME_ERROR_PARAM);
  Runtime::Libs::Game& g = L().game;
  std::lock_guard<std::mutex> lk(g.m);
  std::string key;
  if (id <= 21) key = title_key(id);
  else if (id == 100) key = "TITLE_ID";
  else if (id == 101) key = "VERSION";
  else if (id == 105) key = "PS3_SYSTEM_VER";
  else if (id == 106) key = "APP_VER";
  else return R(CELL_GAME_ERROR_PARAM);
  put_str(a.mem, a.ptr(1), g.perm_sfo.get_string(key), size);
  return R(CELL_OK);
}

u64 cellGameSetParamString(Args& a) {
  // (int id, const char* str): changes the PARAM.SFO that cellGameContentPermit writes (game data creation)
  Runtime::Libs::Game& g = L().game;
  std::lock_guard<std::mutex> lk(g.m);
  std::string key;
  const u32 id = a.u32_(0);
  if (id <= 21) key = title_key(id);
  else if (id == 101) key = "VERSION";
  else if (id == 106) key = "APP_VER";
  else return R(CELL_GAME_ERROR_PARAM);
  g.perm_sfo.set_string(key, a.mem.read_cstr(a.ptr(1), 128), 128);
  return R(CELL_OK);
}

u64 cellGameGetSizeKB(Args& a) {
  if (a.ptr(0)) a.mem.w32(a.ptr(0), 0);
  return R(CELL_OK);
}

// ------------------------------------------------------------------------------------------------------------------
// cellSaveData
// ------------------------------------------------------------------------------------------------------------------

constexpr u32 CELL_SAVEDATA_ERROR_CBRESULT = 0x8002b401, CELL_SAVEDATA_ERROR_ACCESS_ERROR = 0x8002b402,
              CELL_SAVEDATA_ERROR_PARAM = 0x8002b404, CELL_SAVEDATA_ERROR_FAILURE = 0x8002b407,
              CELL_SAVEDATA_ERROR_NODATA = 0x8002b40b, CELL_SAVEDATA_ERROR_NOTSUPPORTED = 0x8002b40c;

const char* kSaveRoot = "/dev_hdd0/home/00000001/savedata/";

struct SaveDir {
  std::string name;
  s64 atime = 0, mtime = 0, ctime = 0;
  Sfo sfo;
  std::string list_param, subtitle;
};

std::vector<SaveDir> list_save_dirs(const std::string& prefix) {
  std::vector<SaveDir> out;
  Vfs& v = RT().vfs;
  u32 fd;
  if (v.opendir(kSaveRoot, &fd) != CELL_OK) return out;
  FsDirent e;
  bool have;
  while (v.readdir(fd, &e, &have) == CELL_OK && have) {
    if (e.type != CELL_FS_TYPE_DIRECTORY || e.name == "." || e.name == "..") continue;
    if (!prefix.empty() && e.name.compare(0, prefix.size(), prefix) != 0) continue;
    SaveDir d;
    d.name = e.name;
    FsStat st;
    if (v.stat(std::string(kSaveRoot) + e.name, &st) != CELL_OK) continue;
    d.atime = st.atime; d.mtime = st.mtime; d.ctime = st.ctime;
    load_sfo(std::string(kSaveRoot) + e.name, d.sfo);
    d.list_param = d.sfo.get_string("SAVEDATA_LIST_PARAM");
    d.subtitle = d.sfo.get_string("SUB_TITLE");
    out.push_back(d);
  }
  v.closedir(fd);
  return out;
}

struct Scratch {  // guest memory for the structures handed to the callbacks
  ea_t base = 0;
  u32 size = 0;
  u32 used = 0;
  ea_t take(u32 n) {
    n = (n + 15) & ~15u;
    const ea_t p = base + used;
    used += n;
    if (used > size) fatal("cellSaveData scratch memory exhausted");
    return p;
  }
  ~Scratch() {
    if (base) L().libc.heap.free(base);
  }
};

void fill_dirlist_entry(Memory& m, ea_t p, const SaveDir& d) {
  m.fill(p, 0, 48);
  m.write(p, d.name.data(), std::min<size_t>(d.name.size(), 31));
  m.write(p + 32, d.list_param.data(), std::min<size_t>(d.list_param.size(), 7));
}

void write_param_sfo(const std::string& guest_dir, Memory& m, ea_t sys_param, const std::string& dir_name) {
  Sfo sfo;
  sfo.set_string("TITLE", m.read_cstr(sys_param, 128), 128);
  sfo.set_string("SUB_TITLE", m.read_cstr(sys_param + 128, 128), 128);
  sfo.set_string("DETAIL", m.read_cstr(sys_param + 256, 1024), 1024);
  sfo.set_int("ATTRIBUTE", m.r32(sys_param + 1280));
  sfo.set_int("PARENTAL_LEVEL", m.r32(sys_param + 1284));
  sfo.set_string("SAVEDATA_LIST_PARAM", m.read_cstr(sys_param + 1288, 8), 8);
  sfo.set_string("SAVEDATA_DIRECTORY", dir_name, 32);
  sfo.set_string("CATEGORY", "SD", 4);
  sfo.set_string("ACCOUNT_ID", "0000000000000000", 16);
  sfo.set_string("PARAMS", "", 1024);
  sfo.set_string("PARAMS2", "", 12);
  fs::path hp;
  if (!RT().vfs.resolve(guest_dir + "/PARAM.SFO", hp)) return;
  const auto bytes = sfo.serialize();
  std::ofstream f(hp, std::ios::binary | std::ios::trunc);
  f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

enum class SdOp { ListLoad, ListSave, FixedLoad, FixedSave, AutoLoad, AutoSave };

u64 savedata_op(Args& a, SdOp op, ea_t set_list, ea_t set_buf, ea_t func_list, ea_t func_stat, ea_t func_file, u32 container, ea_t userdata,
                const std::string& auto_dir) {
  Memory& m = a.mem;
  Runtime& r = RT();
  PPCContext& ctx = a.ctx;
  const bool is_load = op == SdOp::ListLoad || op == SdOp::FixedLoad || op == SdOp::AutoLoad;
  (void)container;
  if (!set_buf || !m.is_mapped(set_buf, 40) || !func_stat || !func_file) return R(CELL_SAVEDATA_ERROR_PARAM);
  const u32 dir_list_max = m.r32(set_buf);
  std::string prefix;
  if (set_list && op != SdOp::AutoLoad && op != SdOp::AutoSave) {
    const ea_t pp = m.r32(set_list + 8);
    if (pp) prefix = m.read_cstr(pp, 256);
  }

  Scratch sc;
  sc.size = 0x20000 + 0x40 * 2048;
  sc.base = L().libc.heap.alloc(sc.size, 16);
  if (!sc.base) return R(CELL_SAVEDATA_ERROR_FAILURE);
  m.fill(sc.base, 0, sc.size);

  const ea_t cb_result = sc.take(20);
  auto cb_reset = [&] { m.fill(cb_result, 0, 12); m.w32(cb_result + 16, static_cast<u32>(userdata)); };
  auto cb_code = [&]() { return static_cast<s32>(m.r32(cb_result)); };

  std::string chosen;
  bool is_new = false;
  std::vector<SaveDir> dirs;

  if (op == SdOp::AutoLoad || op == SdOp::AutoSave) {
    chosen = auto_dir;
    dirs = list_save_dirs(chosen);
    is_new = true;
    for (auto& d : dirs)
      if (d.name == chosen) is_new = false;
  } else {
    dirs = list_save_dirs(prefix);
    // newest first (default sort), then the game's sort request
    const u32 sort_type = set_list ? m.r32(set_list) : 0, sort_order = set_list ? m.r32(set_list + 4) : 0;
    std::sort(dirs.begin(), dirs.end(), [&](const SaveDir& x, const SaveDir& y) {
      bool lt = sort_type == 1 ? x.subtitle < y.subtitle : x.mtime < y.mtime;
      return sort_order == 0 ? !lt && (sort_type == 1 ? x.subtitle != y.subtitle : x.mtime != y.mtime) : lt;
    });
    if (dir_list_max && dirs.size() > dir_list_max) dirs.resize(dir_list_max);
    const ea_t list_get = sc.take(76), dir_list = sc.take(48 * static_cast<u32>(std::max<size_t>(dirs.size(), 1)));
    for (size_t i = 0; i < dirs.size(); ++i) fill_dirlist_entry(m, dir_list + static_cast<u32>(i) * 48, dirs[i]);
    m.w32(list_get, static_cast<u32>(dirs.size()));
    m.w32(list_get + 4, static_cast<u32>(dirs.size()));
    m.w32(list_get + 8, dir_list);
    if (op == SdOp::ListLoad || op == SdOp::ListSave) {
      if (!func_list) return R(CELL_SAVEDATA_ERROR_PARAM);
      const ea_t list_set = sc.take(24);
      cb_reset();
      call_guest(ctx, func_list, cb_result, list_get, list_set);
      log(LogLevel::Info, "cellSaveData: list stage prefix '%s', %zu directories, callback result %d, focus %u, fixed %u, newData 0x%08x", prefix.c_str(), dirs.size(),
          cb_code(), m.r32(list_set), m.r32(list_set + 8), m.r32(list_set + 16));
      // Callback results as in RPCS3 savedata_op: OK_LAST (and, at the list stage only, OK_LAST_NOCONFIRM) ends the call with CELL_OK even
      // when the list is empty (a game-launch probe); -1..-5 are CELL_SAVEDATA_CBRESULT_ERR_*; anything else is a parameter error.
      if (cb_code() == 2) return R(CELL_OK);
      if (cb_code() == 1) return R(CELL_OK);  // the game finished at the list stage
      if (cb_code() != 0) return R(cb_code() >= -5 && cb_code() < 0 ? CELL_SAVEDATA_ERROR_CBRESULT : CELL_SAVEDATA_ERROR_PARAM);
      const u32 focus_pos = m.r32(list_set), fixed_num = m.r32(list_set + 8);
      const ea_t focus_dir = m.r32(list_set + 4), fixed_list = m.r32(list_set + 12), new_data = m.r32(list_set + 16);
      auto exists = [&](const std::string& n) {
        for (auto& d : dirs) if (d.name == n) return true;
        return false;
      };
      if (fixed_num) {
        // the game lists the entries the player may choose from
        for (u32 i = 0; i < fixed_num && chosen.empty(); ++i) {
          const std::string n = m.read_cstr(fixed_list + i * 48, 32);
          if (is_load ? exists(n) : true) chosen = n;
        }
      } else if (focus_pos == 0 && focus_dir && exists(m.read_cstr(focus_dir, 32))) {
        chosen = m.read_cstr(focus_dir, 32);
      } else if (!dirs.empty() && focus_pos != 5) {
        chosen = focus_pos == 2 ? dirs.back().name : focus_pos == 4 ? dirs.back().name : dirs.front().name;
      }
      if (chosen.empty() && new_data && !is_load) {
        const ea_t dn = m.r32(new_data + 4);
        chosen = dn ? m.read_cstr(dn, 32) : "SAVE0000";
        is_new = true;
      }
      if (chosen.empty()) return R(is_load ? CELL_SAVEDATA_ERROR_NODATA : CELL_SAVEDATA_ERROR_NODATA);
      log(LogLevel::Info, "cellSaveData: list stage auto-selected '%s'%s", chosen.c_str(), is_new ? " (new data)" : "");
    } else {
      // fixed: the game names the directory
      const ea_t fixed_set = sc.take(12);
      cb_reset();
      if (!func_list) return R(CELL_SAVEDATA_ERROR_PARAM);
      call_guest(ctx, func_list, cb_result, list_get, fixed_set);
      if (cb_code() == 1) return R(CELL_OK);  // OK_LAST_NOCONFIRM is not valid at the fixed stage
      if (cb_code() != 0) return R(cb_code() >= -5 && cb_code() < 0 ? CELL_SAVEDATA_ERROR_CBRESULT : CELL_SAVEDATA_ERROR_PARAM);
      chosen = m.read_cstr(m.r32(fixed_set), 32);
      is_new = true;
      for (auto& d : dirs) if (d.name == chosen) is_new = false;
    }
  }
  if (chosen.empty() || chosen.find('/') != std::string::npos || chosen.find("..") != std::string::npos) return R(CELL_SAVEDATA_ERROR_PARAM);
  if (is_load && is_new) return R(CELL_SAVEDATA_ERROR_NODATA);

  const std::string guest_dir = std::string(kSaveRoot) + chosen;
  if (!is_load) {
    r.vfs.mkdir("/dev_hdd0/home");
    r.vfs.mkdir("/dev_hdd0/home/00000001");
    r.vfs.mkdir("/dev_hdd0/home/00000001/savedata");
    r.vfs.mkdir(guest_dir);
  }

  // ---- stat stage ----
  const ea_t stat_get = sc.take(1704), stat_set = sc.take(12);
  SaveDir cur;
  for (auto& d : dirs) if (d.name == chosen) cur = d;
  if (!is_new) {
    FsStat st;
    r.vfs.stat(guest_dir, &st);
    cur.atime = st.atime; cur.mtime = st.mtime; cur.ctime = st.ctime;
    if (cur.sfo.entries().empty()) load_sfo(guest_dir, cur.sfo);
  }
  // file list
  std::vector<std::pair<std::string, FsStat>> files;
  u64 total_bytes = 0;
  if (!is_new) {
    u32 fd;
    if (r.vfs.opendir(guest_dir, &fd) == CELL_OK) {
      FsDirent e; bool have;
      while (r.vfs.readdir(fd, &e, &have) == CELL_OK && have) {
        if (e.type != CELL_FS_TYPE_REGULAR || e.name == "PARAM.SFO") continue;
        FsStat st;
        if (r.vfs.stat(guest_dir + "/" + e.name, &st) == CELL_OK) { files.emplace_back(e.name, st); total_bytes += st.size; }
      }
      r.vfs.closedir(fd);
    }
  }
  const u32 file_list_max = m.r32(set_buf + 4);
  const ea_t file_list = sc.take(56 * static_cast<u32>(std::max<size_t>(files.size(), 1)));
  for (size_t i = 0; i < files.size(); ++i) {
    const ea_t p = file_list + static_cast<u32>(i) * 56;
    const std::string& n = files[i].first;
    const u32 type = n == "ICON0.PNG" ? 2 : n == "ICON1.PAM" ? 3 : n == "PIC1.PNG" ? 4 : n == "SND0.AT3" ? 5 : 1;
    m.w32(p, type);
    m.w64(p + 8, files[i].second.size);
    m.w64(p + 16, static_cast<u64>(files[i].second.atime));
    m.w64(p + 24, static_cast<u64>(files[i].second.mtime));
    m.w64(p + 32, static_cast<u64>(files[i].second.ctime));
    m.write(p + 40, n.data(), std::min<size_t>(n.size(), 12));
  }
  m.w32(stat_get, static_cast<u32>(hdd_free_kb()));
  m.w32(stat_get + 4, is_new ? 1 : 0);
  m.w64(stat_get + 8, static_cast<u64>(cur.atime));
  m.w64(stat_get + 16, static_cast<u64>(cur.mtime));
  m.w64(stat_get + 24, static_cast<u64>(cur.ctime));
  m.write(stat_get + 32, chosen.data(), std::min<size_t>(chosen.size(), 31));
  const ea_t gp = stat_get + 64;  // getParam (CellSaveDataSystemFileParam)
  if (!is_new) {
    put_str(m, gp, cur.sfo.get_string("TITLE"), 128);
    put_str(m, gp + 128, cur.sfo.get_string("SUB_TITLE"), 128);
    put_str(m, gp + 256, cur.sfo.get_string("DETAIL"), 1024);
    m.w32(gp + 1280, cur.sfo.get_int("ATTRIBUTE"));
    m.w32(gp + 1284, cur.sfo.get_int("PARENTAL_LEVEL"));
    put_str(m, gp + 1288, cur.sfo.get_string("SAVEDATA_LIST_PARAM"), 8);
  }
  m.w32(stat_get + 1616, 0);  // bind
  m.w32(stat_get + 1620, static_cast<u32>((total_bytes + 1023) / 1024));
  m.w32(stat_get + 1624, 4);
  m.w32(stat_get + 1628, static_cast<u32>(files.size()));
  m.w32(stat_get + 1632, static_cast<u32>(std::min<size_t>(files.size(), file_list_max ? file_list_max : files.size())));
  m.w32(stat_get + 1636, file_list);
  cb_reset();
  call_guest(ctx, func_stat, cb_result, stat_get, stat_set);
  const s32 stat_res = cb_code();
  if (stat_res != 0 && stat_res != 1 && stat_res != 2) return R(CELL_SAVEDATA_ERROR_CBRESULT);
  if (!is_load) {
    const ea_t set_param = m.r32(stat_set);
    if (set_param) write_param_sfo(guest_dir, m, set_param, chosen);
    else if (is_new) log(LogLevel::Warn, "cellSaveData: new save '%s' without setParam: no PARAM.SFO written", chosen.c_str());
  }
  if (stat_res != 0) return R(CELL_OK);

  // ---- file stage ----
  const ea_t file_get = sc.take(68), file_set = sc.take(48);
  for (;;) {
    m.fill(file_set, 0, 48);
    m.fill(file_get + 4, 0, 64);
    cb_reset();
    call_guest(ctx, func_file, cb_result, file_get, file_set);
    const s32 res = cb_code();
    if (res == 1 || res == 2) break;
    if (res != 0) return R(CELL_SAVEDATA_ERROR_CBRESULT);
    // CellSaveDataFileSet: +0 op, +4 reserved, +8 type, +12 secureFileId[16], +28 fileName, +32 offset, +36 size, +40 bufSize, +44 buf
    const u32 fop = m.r32(file_set), ftype = m.r32(file_set + 8), off = m.r32(file_set + 32), size = m.r32(file_set + 36),
              bsz = m.r32(file_set + 40);
    const ea_t fname = m.r32(file_set + 28), bptr = m.r32(file_set + 44);
    std::string name;
    switch (ftype) {
      case 2: name = "ICON0.PNG"; break;
      case 3: name = "ICON1.PAM"; break;
      case 4: name = "PIC1.PNG"; break;
      case 5: name = "SND0.AT3"; break;
      default: name = fname ? m.read_cstr(fname, 13) : std::string(); break;
    }
    if (name.empty() || name.find('/') != std::string::npos || name == "." || name == ".." || name == "PARAM.SFO")
      return R(CELL_SAVEDATA_ERROR_PARAM);
    const std::string gp2 = guest_dir + "/" + name;
    if ((fop == 0 || fop == 1 || fop == 3) && (bsz < size || (bsz && !bptr))) return R(CELL_SAVEDATA_ERROR_PARAM);
    switch (fop) {
      case 0: {  // read
        u32 fd;
        if (r.vfs.open(gp2, CELL_FS_O_RDONLY, &fd) != CELL_OK) return R(CELL_SAVEDATA_ERROR_FAILURE);
        u64 pos = 0, got = 0;
        r.vfs.lseek(fd, off, 0, &pos);
        r.vfs.read(fd, m.base() + bptr, size, &got);
        r.vfs.close(fd);
        m.w32(file_get, static_cast<u32>(got));
        break;
      }
      case 1: case 3: {  // write (truncate) / write without truncation
        u32 fd;
        const u32 flags = CELL_FS_O_RDWR | CELL_FS_O_CREAT | (fop == 1 ? static_cast<u32>(CELL_FS_O_TRUNC) : 0u);
        if (r.vfs.open(gp2, flags, &fd) != CELL_OK) return R(CELL_SAVEDATA_ERROR_ACCESS_ERROR);
        u64 pos = 0, put = 0;
        r.vfs.lseek(fd, off, 0, &pos);
        r.vfs.write(fd, m.base() + bptr, size, &put);
        r.vfs.close(fd);
        m.w32(file_get, static_cast<u32>(put));
        break;
      }
      case 2:
        r.vfs.unlink(gp2);
        m.w32(file_get, 0);
        break;
      default:
        return R(CELL_SAVEDATA_ERROR_PARAM);
    }
  }
  return R(CELL_OK);
}

u64 cellSaveDataListLoad2(Args& a) { return savedata_op(a, SdOp::ListLoad, a.ptr(1), a.ptr(2), a.ptr(3), a.ptr(4), a.ptr(5), a.u32_(6), a.ptr(7), ""); }
u64 cellSaveDataListSave2(Args& a) { return savedata_op(a, SdOp::ListSave, a.ptr(1), a.ptr(2), a.ptr(3), a.ptr(4), a.ptr(5), a.u32_(6), a.ptr(7), ""); }
u64 cellSaveDataListLoad(Args& a) { return savedata_op(a, SdOp::ListLoad, a.ptr(1), a.ptr(2), a.ptr(3), a.ptr(4), a.ptr(5), a.u32_(6), 0, ""); }
u64 cellSaveDataListSave(Args& a) { return savedata_op(a, SdOp::ListSave, a.ptr(1), a.ptr(2), a.ptr(3), a.ptr(4), a.ptr(5), a.u32_(6), 0, ""); }
u64 cellSaveDataFixedLoad2(Args& a) { return savedata_op(a, SdOp::FixedLoad, a.ptr(1), a.ptr(2), a.ptr(3), a.ptr(4), a.ptr(5), a.u32_(6), a.ptr(7), ""); }
u64 cellSaveDataFixedSave2(Args& a) { return savedata_op(a, SdOp::FixedSave, a.ptr(1), a.ptr(2), a.ptr(3), a.ptr(4), a.ptr(5), a.u32_(6), a.ptr(7), ""); }
u64 cellSaveDataFixedLoad(Args& a) { return savedata_op(a, SdOp::FixedLoad, a.ptr(1), a.ptr(2), a.ptr(3), a.ptr(4), a.ptr(5), a.u32_(6), 0, ""); }
u64 cellSaveDataFixedSave(Args& a) { return savedata_op(a, SdOp::FixedSave, a.ptr(1), a.ptr(2), a.ptr(3), a.ptr(4), a.ptr(5), a.u32_(6), 0, ""); }
// (version, dirName, errDialog, setBuf, funcStat, funcFile, container, userdata)
u64 cellSaveDataAutoLoad2(Args& a) { return savedata_op(a, SdOp::AutoLoad, 0, a.ptr(3), 0, a.ptr(4), a.ptr(5), a.u32_(6), a.ptr(7), a.mem.read_cstr(a.ptr(1), 32)); }
u64 cellSaveDataAutoSave2(Args& a) { return savedata_op(a, SdOp::AutoSave, 0, a.ptr(3), 0, a.ptr(4), a.ptr(5), a.u32_(6), a.ptr(7), a.mem.read_cstr(a.ptr(1), 32)); }
u64 cellSaveDataAutoLoad(Args& a) { return savedata_op(a, SdOp::AutoLoad, 0, a.ptr(3), 0, a.ptr(4), a.ptr(5), a.u32_(6), 0, a.mem.read_cstr(a.ptr(1), 32)); }
u64 cellSaveDataAutoSave(Args& a) { return savedata_op(a, SdOp::AutoSave, 0, a.ptr(3), 0, a.ptr(4), a.ptr(5), a.u32_(6), 0, a.mem.read_cstr(a.ptr(1), 32)); }

// cellSaveDataListAutoLoad/Save (version, errDialog, setList, setBuf, funcFixed, funcStat, funcFile, container, userdata): the fixed stage of
// cellSaveDataFixedLoad/Save with the error dialog flag in front; userdata is the ninth argument, on the stack.
u32 stack_arg9(Args& a) { return a.mem.r32(a.ctx.r[1].u32 + 0x30 + 8 * 8 + 4); }
u64 cellSaveDataListAutoLoad(Args& a) { return savedata_op(a, SdOp::FixedLoad, a.ptr(2), a.ptr(3), a.ptr(4), a.ptr(5), a.ptr(6), a.u32_(7), stack_arg9(a), ""); }
u64 cellSaveDataListAutoSave(Args& a) { return savedata_op(a, SdOp::FixedSave, a.ptr(2), a.ptr(3), a.ptr(4), a.ptr(5), a.ptr(6), a.u32_(7), stack_arg9(a), ""); }

// RPCS3 select_and_delete: the system shows this title's saves (directories starting with the title id that hold a PARAM.SFO), the user picks one
// and confirms, the directory is removed, and the list comes back until the user cancels (CELL_CANCEL = 1). There is no user interface here:
// the user always picks the first entry of the list (newest first), confirms, and then cancels.
u64 cellSaveDataDelete2(Args&) {
  const std::string prefix = RT().game_title_id();
  std::vector<SaveDir> dirs;
  if (!prefix.empty()) dirs = list_save_dirs(prefix);
  dirs.erase(std::remove_if(dirs.begin(), dirs.end(), [](const SaveDir& d) { return d.sfo.get_string("SAVEDATA_DIRECTORY").empty(); }), dirs.end());
  std::sort(dirs.begin(), dirs.end(), [](const SaveDir& x, const SaveDir& y) { return x.mtime > y.mtime; });
  if (!dirs.empty()) {
    fs::path hp;
    if (!RT().vfs.resolve(std::string(kSaveRoot) + dirs[0].name, hp)) return R(CELL_SAVEDATA_ERROR_FAILURE);
    std::error_code ec;
    fs::remove_all(hp, ec);
    if (ec) return R(CELL_SAVEDATA_ERROR_FAILURE);
    log(LogLevel::Info, "cellSaveDataDelete2: deleted '%s' (auto-confirmed, no user interface)", dirs[0].name.c_str());
  }
  return R(1);  // CELL_CANCEL
}

}  // namespace

void Runtime::Libs::game_init(Runtime& r) {
  // The title id comes from PARAM.SFO of the disc.
  Sfo s;
  if (r.cfg.title_id.empty() && !r.cfg.game_dir.empty()) {
    std::vector<u8> d;
    if (read_file(fs::path(r.cfg.game_dir) / "PARAM.SFO", d) && s.parse(d)) r.set_title_id(s.get_string("TITLE_ID"));
  } else {
    r.set_title_id(r.cfg.title_id);
  }
  // Release a thread's TLS block when it ends.
  r.kernel.thread_exit_hook = [this](PpuThread& t) {
    if (t.tls_block) libc.heap.free(t.tls_block);
    t.tls_block = 0;
  };
}

void register_lib_game(Runtime& r) {
  Hle& h = r.hle;
  const char* G = "cellGame";
  HLE_ADD(h, G, cellGameBootCheck);
  HLE_ADD(h, G, cellGameDataCheck);
  HLE_ADD(h, G, cellGameContentPermit);
  HLE_ADD(h, G, cellGameCreateGameData);
  HLE_ADD(h, G, cellGameDeleteGameData);
  HLE_ADD(h, G, cellGameContentErrorDialog);
  HLE_ADD(h, G, cellGamePatchCheck);
  HLE_ADD(h, G, cellGameGetParamInt);
  HLE_ADD(h, G, cellGameGetParamString);
  HLE_ADD(h, G, cellGameSetParamString);
  HLE_ADD(h, G, cellGameGetSizeKB);
  const char* S = "cellSysutil";
  HLE_ADD(h, S, cellSaveDataListLoad2);
  HLE_ADD(h, S, cellSaveDataListSave2);
  HLE_ADD(h, S, cellSaveDataListLoad);
  HLE_ADD(h, S, cellSaveDataListSave);
  HLE_ADD(h, S, cellSaveDataFixedLoad2);
  HLE_ADD(h, S, cellSaveDataFixedSave2);
  HLE_ADD(h, S, cellSaveDataFixedLoad);
  HLE_ADD(h, S, cellSaveDataFixedSave);
  HLE_ADD(h, S, cellSaveDataAutoLoad2);
  HLE_ADD(h, S, cellSaveDataAutoSave2);
  HLE_ADD(h, S, cellSaveDataAutoLoad);
  HLE_ADD(h, S, cellSaveDataAutoSave);
  HLE_ADD(h, S, cellSaveDataListAutoLoad);
  HLE_ADD(h, S, cellSaveDataListAutoSave);
  HLE_ADD(h, S, cellSaveDataDelete2);
}

}  // namespace ps3rt
