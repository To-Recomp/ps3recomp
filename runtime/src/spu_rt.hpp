// Glue between the run-time and the SPU library (ps3rt_spu): the process-wide SpuSystem and the lv2 SPU system calls.
#pragma once
#include "internal.hpp"
#include "ps3rt/spu.hpp"

namespace ps3rt {

// The SPU thread group layer of this process (created on first use, wired to guest memory and the kernel's event queues).
spu::SpuSystem& spu_system();
// Stops every SPU thread (process exit, Runtime teardown). Safe to call when nothing was created.
void shutdown_spu();
void register_syscalls_spu(Runtime&);

}  // namespace ps3rt
