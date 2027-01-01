// sceNp / sceNpTrophy (offline, not signed in), cellNetCtl (not connected), network libraries that abort.
#include <algorithm>
#include <cstring>
#include <fstream>

#include "libs.hpp"

namespace ps3rt {
namespace {

Runtime& RT() { return Runtime::get(); }
Runtime::Libs& L() { return *Runtime::get().libs; }

u64 ret_ok(Args&) { return R(CELL_OK); }

// ---- sceNp: initialisation only; there is no PSN ----

u64 sceNpInit(Args&) { return R(CELL_OK); }
u64 sceNpTerm(Args&) { return R(CELL_OK); }
// (k_licensee*, drm_path): content that is there needs no licence file here. A path that does not exist is content the player does not own
// (a DLC that is not installed): the file system error comes back, as on the console, and the game reads it as "no such DLC" (any other
// error code makes Tales of Xillia stop with its DLC error screen).
constexpr u32 SCE_NP_DRM_ERROR_INVALID_PARAM = 0x80029502;
u64 sceNpDrmIsAvailable(Args& a) {
  if (!a.ptr(1)) return R(SCE_NP_DRM_ERROR_INVALID_PARAM);
  FsStat st;
  const std::string path = a.mem.read_cstr(a.ptr(1), 1024);
  const u32 rc = RT().vfs.stat(path, &st);
  log(LogLevel::Info, "sceNpDrmIsAvailable('%s') -> 0x%08x", path.c_str(), rc);
  return R(rc);
}
u64 sceNpDrmIsAvailable2(Args& a) { return sceNpDrmIsAvailable(a); }
u64 sceNpManagerGetStatus(Args& a) {
  if (a.ptr(0) && a.mem.is_mapped(a.ptr(0), 4)) a.mem.w32(a.ptr(0), 0);  // SCE_NP_MANAGER_STATUS_OFFLINE
  return R(CELL_OK);
}

u64 sceNpManagerGetContentRatingFlag(Args& a) {
  // (s32* state, s32* age): the content rating restriction is off
  if (a.ptr(0) && a.mem.is_mapped(a.ptr(0), 4)) a.mem.w32(a.ptr(0), 0);
  if (a.ptr(1) && a.mem.is_mapped(a.ptr(1), 4)) a.mem.w32(a.ptr(1), 0);
  return R(CELL_OK);
}
u64 sceNpCommerce2Init(Args&) { return R(CELL_OK); }
constexpr u32 kNpOffline = 0x80029003;  // an error: there is no PSN and no store (the SDK's exact code for this call is not known here)
u64 sceNpCommerce2ExecuteStoreBrowse(Args&) { return R(kNpOffline); }

// ---- cellNetCtl ----

constexpr u32 kNetCtlNoDialog = 0x80130105;  // an error: the console is never connected, there is no network dialog (exact SDK code not known here)
u64 cellNetCtlNetStartDialog(Args&) { return R(kNetCtlNoDialog); }

u64 cellNetCtlGetState(Args& a) {
  if (a.ptr(0) && a.mem.is_mapped(a.ptr(0), 4)) a.mem.w32(a.ptr(0), 0);  // CELL_NET_CTL_STATE_Disconnected
  return R(CELL_OK);
}

// ---- sceNpTrophy ----

constexpr u32 SCE_NP_TROPHY_ERROR_NOT_INITIALIZED = 0x80022902, SCE_NP_TROPHY_ERROR_INVALID_ARGUMENT = 0x80022905,
              SCE_NP_TROPHY_ERROR_INVALID_CONTEXT = 0x80022909, SCE_NP_TROPHY_ERROR_ALREADY_INITIALIZED = 0x80022901,
              SCE_NP_TROPHY_ERROR_ALREADY_UNLOCKED = 0x80022911, SCE_NP_TROPHY_ERROR_INVALID_TROPHY_ID = 0x80022915;

std::string trophy_file(const std::string& comm) { return "/dev_hdd0/home/00000001/trophy/" + comm + "/ps3rt_unlock.bin"; }

void trophy_load(const std::string& comm, std::vector<u32>& f) {
  f.assign(4, 0);
  u32 fd;
  if (RT().vfs.open(trophy_file(comm), CELL_FS_O_RDONLY, &fd) != CELL_OK) return;
  u8 buf[16];
  u64 got = 0;
  RT().vfs.read(fd, buf, 16, &got);
  RT().vfs.close(fd);
  if (got == 16)
    for (int i = 0; i < 4; ++i) f[i] = u32(buf[i * 4]) | (u32(buf[i * 4 + 1]) << 8) | (u32(buf[i * 4 + 2]) << 16) | (u32(buf[i * 4 + 3]) << 24);
}

void trophy_save(const std::string& comm, const std::vector<u32>& f) {
  Vfs& v = RT().vfs;
  v.mkdir("/dev_hdd0/home");
  v.mkdir("/dev_hdd0/home/00000001");
  v.mkdir("/dev_hdd0/home/00000001/trophy");
  v.mkdir("/dev_hdd0/home/00000001/trophy/" + comm);
  u32 fd;
  if (v.open(trophy_file(comm), CELL_FS_O_RDWR | CELL_FS_O_CREAT | CELL_FS_O_TRUNC, &fd) != CELL_OK) return;
  u8 buf[16];
  for (int i = 0; i < 4; ++i)
    for (int j = 0; j < 4; ++j) buf[i * 4 + j] = static_cast<u8>(f[i] >> (8 * j));
  u64 put = 0;
  v.write(fd, buf, 16, &put);
  v.close(fd);
}

u64 sceNpTrophyInit(Args&) {
  auto& t = L().trophy;
  std::lock_guard<std::mutex> lk(t.m);
  if (t.initialised) return R(SCE_NP_TROPHY_ERROR_ALREADY_INITIALIZED);
  t.initialised = true;
  return R(CELL_OK);
}

u64 sceNpTrophyCreateContext(Args& a) {
  // (u32* context, SceNpCommunicationId* commId {char data[9]; char term; u8 num; char dummy}, commSign*, u64 options)
  auto& t = L().trophy;
  std::lock_guard<std::mutex> lk(t.m);
  if (!t.initialised) return R(SCE_NP_TROPHY_ERROR_NOT_INITIALIZED);
  if (!a.ptr(0) || !a.ptr(1) || !a.mem.is_mapped(a.ptr(0), 4) || !a.mem.is_mapped(a.ptr(1), 12)) return R(SCE_NP_TROPHY_ERROR_INVALID_ARGUMENT);
  char id[16];
  std::snprintf(id, sizeof id, "%.9s_%02u", a.mem.read_cstr(a.ptr(1), 9).c_str(), a.mem.r8(a.ptr(1) + 10));
  const u32 ctx = t.next_id++;
  t.contexts[ctx] = id;
  trophy_load(id, t.flags[id]);
  a.mem.w32(a.ptr(0), ctx);
  return R(CELL_OK);
}

u64 sceNpTrophyCreateHandle(Args& a) {
  auto& t = L().trophy;
  std::lock_guard<std::mutex> lk(t.m);
  if (!t.initialised) return R(SCE_NP_TROPHY_ERROR_NOT_INITIALIZED);
  if (!a.ptr(0) || !a.mem.is_mapped(a.ptr(0), 4)) return R(SCE_NP_TROPHY_ERROR_INVALID_ARGUMENT);
  const u32 h = t.next_id++;
  t.handles.push_back(h);
  a.mem.w32(a.ptr(0), h);
  return R(CELL_OK);
}

u64 sceNpTrophyRegisterContext(Args& a) {
  // (context, handle, statusCb(context, status, completed, total, arg), arg, options)
  auto& t = L().trophy;
  const u32 ctx = a.u32_(0);
  const ea_t cb = a.ptr(2), arg = a.ptr(3);
  {
    std::lock_guard<std::mutex> lk(t.m);
    if (!t.initialised) return R(SCE_NP_TROPHY_ERROR_NOT_INITIALIZED);
    if (!t.contexts.count(ctx)) return R(SCE_NP_TROPHY_ERROR_INVALID_CONTEXT);
  }
  if (!cb) return R(SCE_NP_TROPHY_ERROR_INVALID_ARGUMENT);
  // The trophy data of the disc is not parsed (the unlock state is kept in a ps3rt file): registration "installs" it at once.
  // The first status (NOT_INSTALLED = 1) is the permission request answered by the callback's return value; the progress states
  // follow through cellSysutilCheckCallback like on the console.
  const s32 r = static_cast<s32>(call_guest(a.ctx, cb, ctx, 1, 0, 0, arg));
  if (r < 0) return R(0x8002291b);  // SCE_NP_TROPHY_ERROR_PROCESSING_ABORTED
  auto& s = L().sysutil;
  std::lock_guard<std::mutex> lk(s.m);
  for (u32 st : {5u, 6u, 7u, 8u, 3u}) {  // SETUP, PROGRESS, FINALIZE, COMPLETE, then INSTALLED (the state the game polls for)
    SysutilPending p;
    p.slot_event = false;
    p.func = cb;
    p.a0 = ctx;
    p.a1 = st;
    p.a2 = st == 6 ? 1 : 0;  // completed
    p.a3 = st == 6 ? 1 : 0;  // total
    p.a4 = arg;
    s.pending.push_back(p);
  }
  return R(CELL_OK);
}

u64 sceNpTrophyGetRequiredDiskSpace(Args& a) {
  // (context, handle, u64* reqspace, options)
  if (!a.ptr(2) || !a.mem.is_mapped(a.ptr(2), 8)) return R(SCE_NP_TROPHY_ERROR_INVALID_ARGUMENT);
  a.mem.w64(a.ptr(2), 0);
  return R(CELL_OK);
}

u64 sceNpTrophyUnlockTrophy(Args& a) {
  // (context, handle, s32 trophyId, s32* platinumId)
  auto& t = L().trophy;
  std::lock_guard<std::mutex> lk(t.m);
  if (!t.initialised) return R(SCE_NP_TROPHY_ERROR_NOT_INITIALIZED);
  auto it = t.contexts.find(a.u32_(0));
  if (it == t.contexts.end()) return R(SCE_NP_TROPHY_ERROR_INVALID_CONTEXT);
  const s32 id = a.s32_(2);
  if (id < 0 || id >= 128) return R(SCE_NP_TROPHY_ERROR_INVALID_TROPHY_ID);
  auto& f = t.flags[it->second];
  if (f.size() < 4) f.assign(4, 0);
  if (f[id >> 5] & (1u << (id & 31))) return R(SCE_NP_TROPHY_ERROR_ALREADY_UNLOCKED);
  f[id >> 5] |= 1u << (id & 31);
  trophy_save(it->second, f);
  log(LogLevel::Info, "trophy %d unlocked (%s)", id, it->second.c_str());
  if (a.ptr(3) && a.mem.is_mapped(a.ptr(3), 4)) a.mem.w32(a.ptr(3), 0xFFFFFFFF);  // no platinum
  return R(CELL_OK);
}

u64 sceNpTrophyGetTrophyUnlockState(Args& a) {
  // (context, handle, SceNpTrophyFlagArray* flags (4 big endian words, trophy n = word n/32 bit 31-(n%32)... as a bit set), u32* count)
  auto& t = L().trophy;
  std::lock_guard<std::mutex> lk(t.m);
  if (!t.initialised) return R(SCE_NP_TROPHY_ERROR_NOT_INITIALIZED);
  auto it = t.contexts.find(a.u32_(0));
  if (it == t.contexts.end()) return R(SCE_NP_TROPHY_ERROR_INVALID_CONTEXT);
  if (!a.ptr(2) || !a.ptr(3) || !a.mem.is_mapped(a.ptr(2), 16) || !a.mem.is_mapped(a.ptr(3), 4)) return R(SCE_NP_TROPHY_ERROR_INVALID_ARGUMENT);
  const auto& f = t.flags[it->second];
  u32 highest = 0;
  for (int i = 0; i < 4; ++i) {
    a.mem.w32(a.ptr(2) + 4 * i, f.size() > static_cast<size_t>(i) ? f[i] : 0);
    for (int b = 0; b < 32; ++b)
      if (f.size() > static_cast<size_t>(i) && (f[i] & (1u << b))) highest = std::max<u32>(highest, i * 32 + b + 1);
  }
  a.mem.w32(a.ptr(3), highest);  // the number of trophies of the title is not read from the disc: highest unlocked + 1
  return R(CELL_OK);
}

}  // namespace

void register_lib_np(Runtime& r) {
  Hle& h = r.hle;
  const char* NP = "sceNp";
  HLE_ADD(h, NP, sceNpInit);
  HLE_ADD(h, NP, sceNpTerm);
  HLE_ADD(h, NP, sceNpDrmIsAvailable);
  HLE_ADD(h, NP, sceNpDrmIsAvailable2);
  HLE_ADD(h, NP, sceNpManagerGetStatus);
  HLE_ADD(h, NP, sceNpManagerGetContentRatingFlag);
  HLE_ADD(h, "sceNpCommerce2", sceNpCommerce2Init);
  HLE_ADD(h, "sceNpCommerce2", sceNpCommerce2ExecuteStoreBrowse);
  const char* TR = "sceNpTrophy";
  HLE_ADD(h, TR, sceNpTrophyInit);
  HLE_ADD(h, TR, sceNpTrophyCreateContext);
  HLE_ADD(h, TR, sceNpTrophyCreateHandle);
  HLE_ADD(h, TR, sceNpTrophyRegisterContext);
  HLE_ADD(h, TR, sceNpTrophyGetRequiredDiskSpace);
  HLE_ADD(h, TR, sceNpTrophyUnlockTrophy);
  HLE_ADD(h, TR, sceNpTrophyGetTrophyUnlockState);
  h.add(TR, "sceNpTrophyTerm", hle_thunk<ret_ok>);
  h.add(TR, "sceNpTrophyDestroyContext", hle_thunk<ret_ok>);
  h.add(TR, "sceNpTrophyDestroyHandle", hle_thunk<ret_ok>);
  h.add(TR, "sceNpTrophyAbortHandle", hle_thunk<ret_ok>);
  h.add("cellNetCtl", "cellNetCtlInit", hle_thunk<ret_ok>);
  h.add("cellNetCtl", "cellNetCtlTerm", hle_thunk<ret_ok>);
  HLE_ADD(h, "cellNetCtl", cellNetCtlGetState);
  h.add("cellNetCtl", "cellNetCtlNetStartDialogLoadAsync", hle_thunk<cellNetCtlNetStartDialog>);
  h.add("cellNetCtl", "cellNetCtlNetStartDialogUnloadAsync", hle_thunk<cellNetCtlNetStartDialog>);
  for (const char* n : {"cellHttpInit", "cellHttpCreateClient", "cellHttpCreateTransaction", "cellHttpSendRequest", "cellHttpEnd"})
    h.add_abort("cellHttp", n, "HTTP is not available: the console is not connected");
  for (const char* n : {"cellSslInit", "cellSslEnd", "cellSslCertificateLoader"})
    h.add_abort("cellSsl", n, "SSL is not available: the console is not connected");
}

}  // namespace ps3rt
