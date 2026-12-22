#!/usr/bin/env python3
"""Independent check of the PPU decoder against LLVM's PowerPC assembler.

Every instruction word that `ppu-dis` decodes is printed as base-mnemonic assembler text; LLVM (llvm-mc) assembles that text and
the resulting word must equal the original. Words come from either a random-operand enumeration of every table entry
(`--fuzz N`) or from the executable segments of real modules (`--module FILE`).

usage: ppu_roundtrip.py <ppu-dis> [--fuzz N] [--module FILE]... [--llvm-mc PATH]
Exit status 0 = all words round-trip, 1 = mismatches, 77 = llvm-mc unavailable (CTest SKIP).
"""
import re
import shutil
import subprocess
import sys
import tempfile


def main():
    args = sys.argv[1:]
    dis = args.pop(0)
    mc = shutil.which("llvm-mc") or "/usr/sbin/llvm-mc"
    objcopy = shutil.which("llvm-objcopy") or "/usr/sbin/llvm-objcopy"
    jobs = []
    while args:
        a = args.pop(0)
        if a == "--fuzz":
            jobs.append(("fuzz", args.pop(0)))
        elif a == "--module":
            jobs.append(("module", args.pop(0)))
        elif a == "--llvm-mc":
            mc = args.pop(0)
    if not shutil.which(mc) and not shutil.os.path.exists(mc):
        print("llvm-mc not available: skipped")
        return 77
    bad = 0
    total = 0
    cell_only = 0
    for kind, arg in jobs:
        cmd = [dis, "--fuzz", arg, "7"] if kind == "fuzz" else [dis, arg]
        out = subprocess.run(cmd, capture_output=True, text=True)
        if out.returncode != 0:
            print(out.stderr)
            return 1
        rows = [l.split("\t") for l in out.stdout.splitlines() if l]
        skip_flags = 0x10 | 0x20  # F_NORT | F_CELL are not assembled by LLVM
        words = []
        lines = []
        for w, fl, text in rows:
            fl = int(fl, 16)
            if fl & skip_flags:
                cell_only += 1
                continue
            words.append(int(w, 16))
            lines.append(text)
        failed = set()
        for attempt in range(8):
            with tempfile.TemporaryDirectory() as td:
                src = f"{td}/a.s"
                with open(src, "w") as f:
                    f.write(".text\n")
                    for i, t in enumerate(lines):
                        f.write(("nop" if i in failed else t) + "\n")
                r = subprocess.run([mc, "-triple=powerpc64", "-mcpu=pwr7", "-filetype=obj", "-o", f"{td}/a.o", src], capture_output=True, text=True)
                errs = set(int(m.group(1)) - 2 for m in re.finditer(r":(\d+):\d+: error", r.stderr))
                if errs:
                    failed |= errs
                    continue
                subprocess.run([objcopy, "-O", "binary", "--only-section=.text", f"{td}/a.o", f"{td}/a.bin"], check=True)
                data = open(f"{td}/a.bin", "rb").read()
                break
        else:
            print("could not assemble")
            return 1
        for i in sorted(failed):
            # LLVM's assembler has no syntax for the absolute-address branch forms ('ba 4096' needs a relocation)
            if lines[i].split()[0] in ("ba", "bla", "bca", "bcla"):
                continue
            print(f"LLVM rejects: 0x{words[i]:08x}  {lines[i]}")
            bad += 1
        for i, w in enumerate(words):
            if i in failed:
                continue
            got = int.from_bytes(data[4 * i:4 * i + 4], "big")
            total += 1
            if got != w:
                bad += 1
                if bad < 40:
                    print(f"MISMATCH: 0x{w:08x} -> '{lines[i]}' -> 0x{got:08x}")
    print(f"{total} words round-tripped through llvm-mc, {bad} problems ({cell_only} Cell-only/hint words not covered)")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
