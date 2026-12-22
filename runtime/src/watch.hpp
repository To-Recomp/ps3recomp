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
// Last entries of the calling thread's call/branch trace ring (empty unless the generated code was instrumented).
std::string trace_ring_dump(u32 max_entries);
// The same for every thread that logged (ps3-run --exit-after prints it when PS3RT_TRACE_DUMP is set).
std::string trace_ring_dump_all(u32 max_entries);

bool watch_add(Runtime& rt, ea_t ea, u32 len);
// Called from the fault handlers; true when the fault was a watch hit (execution resumes).
// Returns 0 (not a watch fault), 1 (handled, the page re-arms itself shortly) or 2 (handled: the caller must single-step the faulting
// instruction, then call watch_step_done(), which re-arms the page; x86-64 only).
int watch_fault(u64 host_addr, bool is_write, bool write_known);
void watch_step_done();

}  // namespace ps3rt
