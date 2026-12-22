// Debugging aids on guest memory: write/read watch points (page protection + fault handler) and the guest call stack.
#pragma once
#include <string>

#include "ps3rt/runtime.hpp"

namespace ps3rt {

// Guest call stack of `c` (current lr, then the saved lr of every frame of the PowerPC back chain through r1).
std::string guest_backtrace(Memory& mem, const PPCContext* c);

// Watches [ea, ea+len): every read and write is logged with the guest thread, lr and call stack (the first 64 accesses). Page
// protection based: the page is opened for a moment after each hit and re-armed by a helper thread, so accesses from other threads in
// that window are missed. Linux/x86-64 reports whether the access was a write; elsewhere it says "access".
bool watch_add(Runtime& rt, ea_t ea, u32 len);
// Called from the fault handlers; true when the fault was a watch hit (execution resumes).
bool watch_fault(u64 host_addr, bool is_write, bool write_known);

}  // namespace ps3rt
