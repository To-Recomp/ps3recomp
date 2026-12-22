#!/usr/bin/env python3
"""Fill the `words:` lines of tests/ppu_cases.txt from its `asm:` lines using llvm-mc (big-endian PowerPC64).

The words are committed so that the tests build and run without LLVM; run this after editing an `asm:` line.
usage: mkcases.py tests/ppu_cases.txt
"""
import shutil
import subprocess
import sys
import tempfile


# Cell PPU instructions LLVM cannot assemble: X-form, primary 31
CELL_XO = {"lvlx": 519, "lvlxl": 775, "lvrx": 551, "lvrxl": 807, "stvlx": 647, "stvlxl": 903, "stvrx": 679, "stvrxl": 935}


def cell(line):
    parts = line.replace(",", " ").split()
    if parts and parts[0] in CELL_XO:
        d, a, b = (int(x) for x in parts[1:4])
        return ".long 0x%08x" % ((31 << 26) | (d << 21) | (a << 16) | (b << 11) | (CELL_XO[parts[0]] << 1))
    return line


def assemble(lines):
    lines = [cell(l) for l in lines]
    mc = shutil.which("llvm-mc") or "/usr/sbin/llvm-mc"
    objcopy = shutil.which("llvm-objcopy") or "/usr/sbin/llvm-objcopy"
    with tempfile.TemporaryDirectory() as td:
        with open(f"{td}/a.s", "w") as f:
            f.write(".text\n" + "\n".join(lines) + "\n")
        r = subprocess.run([mc, "-triple=powerpc64", "-mcpu=pwr7", "-filetype=obj", "-o", f"{td}/a.o", f"{td}/a.s"], capture_output=True, text=True)
        if r.returncode:
            sys.exit(r.stderr)
        subprocess.run([objcopy, "-O", "binary", "--only-section=.text", f"{td}/a.o", f"{td}/a.bin"], check=True)
        data = open(f"{td}/a.bin", "rb").read()
    return [int.from_bytes(data[i:i + 4], "big") for i in range(0, len(data), 4)]


def main():
    path = sys.argv[1]
    lines = [l for l in open(path).read().split("\n") if not l.strip().startswith("words:")]
    cases = []  # list of asm lists
    for l in lines:
        s = l.strip()
        if s.startswith("case "):
            cases.append([])
        elif s.startswith("asm:"):
            cases[-1].append(s[4:].strip())
    words = assemble([a for c in cases for a in c])
    out, idx, seen, base = [], -1, 0, 0
    for l in lines:
        s = l.strip()
        if s.startswith("case "):
            if idx >= 0:
                base += len(cases[idx])
            idx += 1
            seen = 0
        out.append(l)
        if s.startswith("asm:"):
            seen += 1
            if seen == len(cases[idx]):
                out.append("words: " + " ".join(f"{w:08x}" for w in words[base:base + seen]))
    open(path, "w").write("\n".join(out))
    print(f"{len(cases)} cases, {len(words)} instructions")


if __name__ == "__main__":
    main()
