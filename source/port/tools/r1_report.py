#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Summary of a memory measurement (SPARTAN_R1, src/runtime_r1.c).

Usage: python -I tools/r1_report.py <folder> [fight number, default 1]

Prints how many 4 KiB pages change per fight frame, in which memory ranges, and which of them also
change while the fight is paused (side threads: sound, files, drawing)."""
import struct
import sys
from bisect import bisect_right
from collections import Counter, defaultdict
from pathlib import Path

# The game's heaps (FUN_007c28d0 names them; addresses from the order they are mapped in).
HEAPS = {0x1004000000: 'App', 0x100ae00000: 'Demo', 0x100ce00000: 'Texture', 0x100da00000: 'Sound',
         0x100f200000: 'Player00', 0x1011200000: 'Player01', 0x1013200000: 'Player10', 0x1015200000: 'Player11',
         0x1017200000: 'Resident', 0x1018200000: 'graphics (CPU)', 0x1058200000: 'graphics (GPU 1)',
         0x1078200000: 'graphics (GPU 2)', 0x1000000000: 'malloc?'}


def writers(folder, fight, ranges, starts):
    """Who writes: each watched page's first writer (SPARTAN_R1_WRITERS=1), per heap and thread."""
    path = folder / f'r1-writers-{fight}.bin'
    if not path.exists():
        return
    for label, state in (('playing', 0), ('paused', 1)):
        threads, code = defaultdict(Counter), defaultdict(Counter)
        for at, frame, paused, *rest in struct.iter_unpack('<QII4I16s', path.read_bytes()):
            if paused != state:
                continue
            i = bisect_right(starts, at) - 1
            heap = HEAPS.get(ranges[i][0], f'{ranges[i][2]} {ranges[i][0]:#x}') if i >= 0 else '?'
            thread = rest[4].split(b'\0')[0].decode('ascii', 'replace')
            threads[heap][thread] += 1
            code[heap, thread][' < '.join(f'{c:#x}' for c in rest[:3] if c)] += 1
        print(f'\nwriters while {label} (first writer of pages picked at random):')
        for heap, by in sorted(threads.items(), key=lambda kv: -sum(kv[1].values())):
            total = sum(by.values())
            print(f'  {heap}: {total}')
            for thread, n in by.most_common(6):
                top = '; '.join(f'{c} ({k})' for c, k in code[heap, thread].most_common(3))
                print(f'    {100 * n / total:4.0f}% {thread}: {top}')


def spread(values):
    v = sorted(values)
    return f'{v[len(v)//2]} median, {v[len(v)*95//100]} on 1 frame in 20, {v[-1]} most' if v else 'no frames'


def main():
    if len(sys.argv) not in (2, 3):
        sys.exit(__doc__)
    folder, fight = Path(sys.argv[1]), sys.argv[2] if len(sys.argv) == 3 else '1'
    rows = [line.split() for line in (folder / f'r1-frames-{fight}.txt').read_text().splitlines()]
    kinds = rows[0][3:]
    # The first 32 frames look at every page for the first time.
    frames = [[int(x) for x in r] for r in rows[1:]][32:]
    for label, state in (('playing', 0), ('paused', 1)):
        some = [f for f in frames if f[1] == state]
        print(f'{label}: {len(some)} frames')
        if not some:
            continue
        print(f'  all changed pages: {spread(sum(f[3:]) for f in some)}')
        for i, kind in enumerate(kinds):
            if any(f[3 + i] for f in some):
                print(f'  {kind}: {spread(f[3 + i] for f in some)}')
        print(f'  measuring took {spread(f[2] / 1000 for f in some)} (ms)')

    playing = sum(f[1] == 0 for f in frames) or 1
    paused = sum(f[1] == 1 for f in frames)
    ranges = []
    for line in (folder / f'r1-ranges-{fight}.txt').read_text().splitlines():
        kind, start, size, prot = line.split()
        ranges.append((int(start, 16), int(size), kind, prot))
    ranges.sort()
    starts = [r[0] for r in ranges]
    heaps = defaultdict(lambda: [0, 0, 0, 0])   # pages, page changes while playing, pages in a pause too, not in a pause
    for line in (folder / f'r1-pages-{fight}.txt').read_text().splitlines():
        kind, at, live, still = line.split()
        at, live, still = int(at, 16), int(live), int(still)
        i = bisect_right(starts, at) - 1
        key = (ranges[i][0], ranges[i][1], kind) if i >= 0 and at < ranges[i][0] + ranges[i][1] else (0, 0, kind + ' (unmapped since)')
        h = heaps[key]
        h[0] += 1
        h[1] += live
        h[2 if still else 3] += 1
    print('\nranges with changes (pages per playing frame, then distinct pages):')
    for (start, size, kind), (n, live, both, fight_only) in sorted(heaps.items(), key=lambda kv: -kv[1][1]):
        print(f'  {kind:10} {start:#x} {HEAPS.get(start, "")} ({size / 2**20:.0f} MiB): {live / playing:.0f} per frame, '
              f'{n} pages: {fight_only} only while playing, {both} also while paused')
    writers(folder, fight, ranges, starts)
    if not paused:
        print('\nno settled pause was measured: which pages are side threads\' is unknown')


main()
