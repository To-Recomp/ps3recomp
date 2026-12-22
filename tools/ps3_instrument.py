#!/usr/bin/env python3
"""Opt-in instrumentation of ps3-gen output for debugging (writes a modified copy; the generator output is untouched).

  ps3_instrument.py <generated dir> <output dir> MODULE[:LOWADDR-HIGHADDR] [MODULE ...] [--branches]

Every function of the named modules (optionally only functions whose entry lies in the hex address range) gets a
ps3rt_trace_enter(ctx, entry) call; with --branches every conditional branch of those functions also logs the condition register
(ps3rt_trace_branch). The run-time keeps a ring buffer per thread and prints the last entries on a fatal error, a guest fault or a
non-zero exit (PS3RT_TRACE_DUMP=<n> sets how many). Build the instrumented copy instead of the original to use it.
"""
import os
import re
import shutil
import sys


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    branches = "--branches" in sys.argv
    if len(args) < 3:
        print(__doc__)
        return 2
    src, dst = args[0], args[1]
    sel = {}
    for spec in args[2:]:
        name, _, rng = spec.partition(":")
        lo, hi = 0, 0xFFFFFFFF
        if rng:
            a, b = rng.split("-")
            lo, hi = int(a, 16), int(b, 16)
        sel[name] = (lo, hi)
    os.makedirs(dst, exist_ok=True)
    fn_re = re.compile(r"^PPC_FUNC\(f_(\w+?)_([0-9A-Fa-f]{8})\)")
    ins_re = re.compile(r"^\t// ([0-9A-Fa-f]{8}): (bc|bclr|bcctr)")
    decl = ("extern void ps3rt_trace_enter(PPCContext& ctx, uint32_t addr);\n"
            "extern void ps3rt_trace_branch(PPCContext& ctx, uint32_t addr);\n")
    counts = [0, 0]
    for f in sorted(os.listdir(src)):
        sp, dp = os.path.join(src, f), os.path.join(dst, f)
        mod = f.split("_")[0].split(".")[0]
        if not f.endswith(".cpp") or mod not in sel or f.endswith("_table.cpp"):
            shutil.copy2(sp, dp)
            continue
        lo, hi = sel[mod]
        out, active, pending_branch = [], False, None
        for line in open(sp):
            m = fn_re.match(line)
            if m:
                active = lo <= int(m.group(2), 16) <= hi
                entry = int(m.group(2), 16)
            if line.startswith("#include") and decl:
                out.append(line)
                out.append(decl)
                decl = ""
                continue
            if active and line.strip() == "PS3RT_POLL();":
                out.append(line)
                out.append("\tps3rt_trace_enter(ctx, 0x%08x);\n" % entry)
                counts[0] += 1
                continue
            if active and branches:
                b = ins_re.match(line)
                if b:
                    out.append(line)
                    out.append("\tps3rt_trace_branch(ctx, 0x%s);\n" % b.group(1))
                    counts[1] += 1
                    continue
            out.append(line)
        open(dp, "w").writelines(out)
        decl = ("extern void ps3rt_trace_enter(PPCContext& ctx, uint32_t addr);\n"
                "extern void ps3rt_trace_branch(PPCContext& ctx, uint32_t addr);\n")
    print("instrumented %d function entries, %d branches" % tuple(counts))
    return 0


if __name__ == "__main__":
    sys.exit(main())
