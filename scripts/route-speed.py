#!/usr/bin/env python3
"""Speed table of a route run: frames presented per wall-clock second and the per-second statistics between the route's `mark` lines.

    scripts/route-speed.py run.err [more.err ...] [--markdown]

Input is the stderr of `ps3-run --script <route> --profile ...` (Linux or Windows): the `[route] ... sig NAME ... wall W s frames F` lines that
`mark NAME` prints, and the once-per-second `[rsx stats]` / `[profile]` lines of `--profile`. A phase is the time between two marks and carries
the name of the mark that ends it. For each phase: flip-seconds (the guest clock), wall seconds, frames per wall second, and the mean per second of
the RSX counters (draws, GPU-thread time spent in draw/texture/present, time waiting for vblank and for the guest) and of the CPU time of each thread class.
"""
import re
import sys
from collections import defaultdict

MARK = re.compile(r'\[route\] ([\d.]+) s (?:sig )?(\S+) .*?wall ([\d.]+) s frames (\d+)')
NUM = r'([\d.]+)'
STATS = [
    ('flips/s', re.compile(NUM + r' flips/s')),
    ('draws/s', re.compile(r'flips/s, ' + NUM + ' draws/s')),
    ('draw ms', re.compile(r'\), draw ' + NUM + ' ms')),
    ('vblank wait ms', re.compile(r'vblank wait ' + NUM + ' ms')),
    ('texture ms', re.compile(r'texture lookup\+upload ' + NUM + ' ms')),
    ('write-back ms', re.compile(r'surface write-back ' + NUM + ' ms')),
    ('present ms', re.compile(r'present\+swap ' + NUM + ' ms')),
    ('fifo empty ms', re.compile(r'waiting for the guest\) ' + NUM + ' ms')),
    ('tex uploads/s', re.compile(r'texture uploads ' + NUM)),
    ('shader compiles/s', re.compile(r'shader compiles ' + NUM)),
]
PROF = re.compile(r'\[profile\] CPU ms per second by thread:(.*?) \| total ' + NUM)


def phases(path):
    out, cur, last = [], defaultdict(list), None
    for line in open(path, errors='replace'):
        m = MARK.search(line)
        if m and 'screenshot' not in line:
            t, name, wall, frames = float(m.group(1)), m.group(2), float(m.group(3)), int(m.group(4))
            if last is not None:
                out.append((name, t - last[0], wall - last[1], frames - last[2], cur))
            last, cur = (t, wall, frames), defaultdict(list)
            continue
        if last is None:
            continue
        for key, rx in STATS:
            s = rx.search(line)
            if s and line.startswith('[rsx stats]'):
                cur[key].append(float(s.group(1)))
        p = PROF.search(line)
        if p:
            for tok in re.finditer(r'\s(\S+) ' + NUM, p.group(1)):
                cur['cpu ' + tok.group(1)].append(float(tok.group(2)))
            cur['cpu total'].append(float(p.group(2)))
    return out


def mean(v):
    return sum(v) / len(v) if v else 0.0


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    md = '--markdown' in sys.argv
    if not args:
        print(__doc__)
        return 2
    for path in args:
        ph = phases(path)
        print(('### ' if md else '== ') + path)
        keys = []
        for _, _, _, _, st in ph:
            for k in st:
                if k not in keys:
                    keys.append(k)
        cpu = sorted([k for k in keys if k.startswith('cpu ')], key=lambda k: -max(mean(st.get(k, [])) for *_, st in ph))
        rsx = [k for k in keys if not k.startswith('cpu ')]
        head = ['phase', 'flip-s', 'wall s', 'frames/s'] + rsx + cpu[:6]
        rows = []
        for name, fs, wall, fr, st in ph:
            rows.append([name, '%.1f' % fs, '%.1f' % wall, '%.1f' % (fr / wall if wall > 0 else 0)] + ['%.0f' % mean(st.get(k, [])) for k in rsx + cpu[:6]])
        if md:
            print('| ' + ' | '.join(head) + ' |')
            print('|' + '---|' * len(head))
            for r in rows:
                print('| ' + ' | '.join(r) + ' |')
        else:
            print('  '.join('%12s' % h[:12] for h in head))
            for r in rows:
                print('  '.join('%12s' % c for c in r))
    return 0


if __name__ == '__main__':
    sys.exit(main())
