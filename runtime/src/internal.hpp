// Run-time internals shared by the sources (not installed).
#pragma once
#include <string>

#include "ps3rt/runtime.hpp"

namespace ps3rt {

using SyscallFn = u64 (*)(Args&);
// Adds a syscall by its lv2 name (looked up in syscall_names.inc); fatal when the name is unknown.
void add_syscall(const char* name, SyscallFn fn);
SyscallFn find_syscall(u32 number);

#define SYSCALL(fn) add_syscall(#fn, fn)

void register_syscalls_process(Runtime&);   // sys_process_*, sys_ppu_thread_*, time, memory, mmapper, vm, tty, ss, prx, rsx, spu
void register_syscalls_sync(Runtime&);      // mutex, cond, semaphore, rwlock, event queue/port/flag, timer, lwmutex/lwcond
void register_syscalls_fs(Runtime&);        // sys_fs_*
// File system syscall bodies, shared with the cellFs* library functions (same argument layout).
u64 sc_fs_open(Args&); u64 sc_fs_read(Args&); u64 sc_fs_write(Args&); u64 sc_fs_close(Args&); u64 sc_fs_opendir(Args&);
u64 sc_fs_readdir(Args&); u64 sc_fs_closedir(Args&); u64 sc_fs_stat(Args&); u64 sc_fs_fstat(Args&); u64 sc_fs_mkdir(Args&);
u64 sc_fs_rmdir(Args&); u64 sc_fs_unlink(Args&); u64 sc_fs_rename(Args&); u64 sc_fs_lseek(Args&); u64 sc_fs_fsync(Args&);
u64 sc_fs_ftruncate(Args&); u64 sc_fs_truncate(Args&); u64 sc_fs_disk_free(Args&);
void register_libs(Runtime&);               // every cell*/sys* library function (libs.cpp calls the ones below)
void register_lib_sysprx(Runtime&);         // sysPrxForUser, syscall wrappers
void register_lib_sysutil(Runtime&);        // cellSysutil, cellSysmodule, cellVideoOut, cellAudioOut, MsgDialog, ScreenShot, cellRtc, cellL10n
void register_lib_game(Runtime&);           // cellGame, cellSaveData
void register_lib_gcm(Runtime&);            // cellGcmSys
void register_lib_io(Runtime&);             // sys_io (pad, keyboard, mouse), cellAudio
void register_lib_np(Runtime&);             // sceNp*, net libraries, SSL/HTTP
void register_lib_misc(Runtime&);           // cellRtc, cellL10n
void register_lib_atrac(Runtime&);          // cellAtrac (ATRAC3+ decoder)
void register_lib_sync(Runtime&);           // cellSync, cellSpurs (aborts), codec libraries (abort)

// printf-style formatting of a guest format string: arguments come from `va` (see format.cpp).
struct VaSource;

inline u64 sx(s32 v) { return static_cast<u64>(static_cast<s64>(v)); }

}  // namespace ps3rt
