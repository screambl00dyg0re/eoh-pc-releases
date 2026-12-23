#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Compare two SPARTAN_EOH_TRACE=1 runs (usually 30 FPS and 60 FPS with the same scripted presses).

    python -I trace_compare.py RUN30.txt RUN60.txt [--all]

Reads the "T:" lines (see eoh_trace_install in src/probe.c) and the "Scene+/-" lines. Prints:

1. State durations: for every state machine owner (vtable) and state, how long the game stayed in
   that state, as a median over all visits, in both runs. A state that ends after a fixed number
   of updates lasts half as long at 60 FPS when its counter runs every frame; one that waits on
   the player varies with the script. Ratios outside 0.8-1.25 are marked "<<" (60 FPS too short)
   or ">>" (too long).
2. Presses: for each button press (in order), the delay to the first few state changes and
   scene starts that follow, matched by name between the runs.
3. Doubled presses: how many game frames the menu button reader's "pressed" mask (watch w1 in the
   default watch list) stayed set after each press. One frame is right; two means a menu that
   updates every frame saw the press twice.
"""
import re
import statistics
import sys
from collections import defaultdict

T = re.compile(r'^T: (\d+) (\d+) (\S+) ?(.*)$')
SCENE = re.compile(r'^Scene([+-]): (\d+) (\S+)')


def load(path):
    events = []          # (ms, frame, kind, data)
    with open(path, encoding='latin1', errors='replace') as f:
        for line in f:
            m = T.match(line)
            if m:
                ms, frame, kind, rest = int(m.group(1)), int(m.group(2)), m.group(3), m.group(4)
                events.append((ms, frame, kind, rest.split()))
                continue
            m = SCENE.match(line)
            if m:
                events.append((int(m.group(2)), -1, 'scene' + m.group(1), [m.group(3)]))
    events.sort(key=lambda e: e[0])
    return events


def state_durations(events):
    """{(vt, state): [ms, ...]} from consecutive changes of each machine."""
    entered = {}
    out = defaultdict(list)
    for ms, frame, kind, d in events:
        if kind != 'sm' or len(d) < 4:
            continue
        machine, vt, old, new = d[0], d[1], d[2], d[3]
        if machine in entered:
            st, t0 = entered[machine]
            out[(vt, st)].append(ms - t0)
        entered[machine] = (new, ms)
    return out


def presses(events):
    """Times of button presses (bits that go from 0 to 1) and the buttons pressed."""
    last = 0
    out = []
    for ms, frame, kind, d in events:
        if kind != 'pad':
            continue
        b = int(d[0], 16)
        down = b & ~last
        if down:
            out.append((ms, frame, down))
        last = b
    return out


def follow(events, start_ms, end_ms, limit=8):
    """Named events between two presses: state changes as vt:new, scene starts."""
    out = []
    for ms, frame, kind, d in events:
        if ms < start_ms or ms >= end_ms:
            continue
        if kind == 'sm' and len(d) >= 4:
            out.append((ms - start_ms, 'sm %s:%s' % (d[1], d[3])))
        elif kind == 'scene+':
            out.append((ms - start_ms, 'scene ' + d[0]))
        if len(out) >= limit:
            break
    return out


def pressed_frames(events, watch='w1'):
    """For each rise of the pressed mask, the number of frames it stayed non-zero."""
    runs = []
    on_frame = None
    for ms, frame, kind, d in events:
        if kind != watch:
            continue
        v = int(d[0])
        if v > 0 and on_frame is None:
            on_frame = frame
        elif v <= 0 and on_frame is not None:
            runs.append(frame - on_frame)
            on_frame = None
    return runs


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    show_all = '--all' in sys.argv
    if len(args) != 2:
        print(__doc__)
        return 2
    a, b = load(args[0]), load(args[1])
    print('== State durations (median ms; n = visits)')
    da, db = state_durations(a), state_durations(b)
    keys = sorted(set(da) | set(db))
    for k in keys:
        xa, xb = da.get(k, []), db.get(k, [])
        if not xa or not xb:
            if show_all:
                print('  %-10s state %-3s  run1 n=%d  run2 n=%d' % (k[0], k[1], len(xa), len(xb)))
            continue
        ma, mb = statistics.median(xa), statistics.median(xb)
        ratio = mb / ma if ma else float('inf')
        mark = '  '
        if max(ma, mb) >= 100 and (ratio < 0.8 or ratio > 1.25):
            mark = '<<' if ratio < 1 else '>>'
        if mark != '  ' or show_all:
            print('%s %-10s state %-3s %7.0f ms (n=%d)  %7.0f ms (n=%d)  x%.2f' % (mark, k[0], k[1], ma, len(xa), mb, len(xb), ratio))
    print('== Presses (delay after each press, run1 | run2)')
    pa, pb = presses(a), presses(b)
    for i in range(min(len(pa), len(pb))):
        ta = pa[i + 1][0] if i + 1 < len(pa) else 1 << 62
        tb = pb[i + 1][0] if i + 1 < len(pb) else 1 << 62
        fa, fb = follow(a, pa[i][0], ta), follow(b, pb[i][0], tb)
        names = []
        for _, n in fa + fb:
            if n not in names:
                names.append(n)
        print('  press %d buttons %x' % (i + 1, pa[i][2]))
        for n in names:
            xa = next((t for t, m in fa if m == n), None)
            xb = next((t for t, m in fb if m == n), None)
            mark = '  '
            if xa is not None and xb is not None and max(xa, xb) >= 100 and xa and (xb / xa < 0.8 or xb / xa > 1.25):
                mark = '<<' if xb < xa else '>>'
            print('   %s %-34s %6s %6s' % (mark, n, '-' if xa is None else xa, '-' if xb is None else xb))
    print('== Pressed mask frames per press (1 is right, 2 = seen twice)')
    for name, ev in (('run1', a), ('run2', b)):
        runs = pressed_frames(ev)
        hist = defaultdict(int)
        for r in runs:
            hist[r] += 1
        print('  %s: %s' % (name, ', '.join('%d frame(s) x%d' % (k, hist[k]) for k in sorted(hist)) or 'no presses seen'))
    return 0


if __name__ == '__main__':
    sys.exit(main())
