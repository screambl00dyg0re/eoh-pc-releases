#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""60 FPS speed audit: compares a 30 FPS and a 60 FPS run log made with SPARTAN_EOH_AUDIT=1
(and, if on, SPARTAN_EOH_HEALTH_LOG=1 and SPARTAN_EOH_VOICE_LOG=1).

    python audit_compare.py RUN30.txt RUN60.txt

Prints what runs at a different speed at 60 FPS than at 30 FPS:
  - actions: median real time of each action id (per character class), 60 FPS / 30 FPS.
    About 1.0 is right; about 0.5 means the action still runs on game frames (twice as fast).
  - character data: dwords of the character object that rise or fall per second at a different
    rate (gauges, timers). Counters that only count frames show 2.0 too; they are listed apart.
  - health: damage and healing per second of match time by calling code.
  - effects and lines: how often each effect cue and speaking line plays per minute.
"""
import re
import statistics
import sys
from collections import defaultdict

ACT = re.compile(r"^Act: (\d+) who=(\w+) vt=0x(\w+) id=0x(\w+) ms=([\d.]+) frames=(\d+) count=(-?\d+) next=0x(\w+)")
CHAR = re.compile(r"^AuditChar: who=(\w+) vt=0x(\w+) seconds=([\d.]+) frames=(\d+)")
SCAN = re.compile(r"^AuditScan: who=(\w+) off=0x(\w+) fup=(\S+) fdown=(\S+) fchg=(\S+) iup=(\S+) idown=(\S+) ichg=(\S+)")
HEALTH = re.compile(r"^Health: (\d+) obj=(\w+) amount=(-?[\d.]+) .* caller=0x(\w+)")
VOICE = re.compile(r"^Voice: (\d+) (play|named|sound|line) .*?(?:cue|text)=(\S+)")


def load(path):
    acts = defaultdict(list)            # (vt, id) -> [(ms, frames, count)]
    chars = {}                          # who -> (vt, seconds)
    scan = defaultdict(dict)            # who -> off -> rates
    health = defaultdict(float)         # (sign, caller) -> total amount
    voice = defaultdict(int)            # (kind, cue) -> plays
    first = last = None
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            m = ACT.match(line)
            if m:
                t = int(m[1])
                first = t if first is None else first
                last = t
                acts[(m[3], m[4])].append((float(m[5]), int(m[6]), int(m[7])))
                continue
            m = CHAR.match(line)
            if m:
                chars[m[1]] = (m[2], float(m[3]))
                continue
            m = SCAN.match(line)
            if m:
                scan[m[1]][int(m[2], 16)] = tuple(float(x) for x in m.groups()[2:])
                continue
            m = HEALTH.match(line)
            if m:
                a = float(m[3])
                health[("damage" if a < 0 else "heal", m[4])] += abs(a)
                continue
            m = VOICE.match(line)
            if m:
                voice[(m[2], m[3])] += 1
    match_s = max((last - first) / 1000.0, 1.0) if first is not None else 1.0
    return acts, chars, scan, health, voice, match_s


def ratio(a, b):
    return b / a if a else float("inf") if b else 1.0


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    a30 = load(sys.argv[1])
    a60 = load(sys.argv[2])
    acts30, chars30, scan30, health30, voice30, s30 = a30
    acts60, chars60, scan60, health60, voice60, s60 = a60
    print(f"Match time with actions: 30 FPS {s30:.0f} s, 60 FPS {s60:.0f} s")
    vts30 = sorted({v for v, _ in chars30.values()})
    vts60 = sorted({v for v, _ in chars60.values()})
    print(f"Character classes: 30 FPS {vts30}, 60 FPS {vts60}")

    print("\n== Actions (median real time; flagged when 60/30 is under 0.8 or over 1.25)")
    rows = []
    for key in sorted(set(acts30) & set(acts60)):
        x, y = acts30[key], acts60[key]
        if len(x) < 3 or len(y) < 3:
            continue
        m30 = statistics.median(v[0] for v in x)
        m60 = statistics.median(v[0] for v in y)
        if m30 < 20 and m60 < 20:
            continue
        f30 = statistics.median(v[1] for v in x)
        f60 = statistics.median(v[1] for v in y)
        c30 = statistics.median(v[2] for v in x)
        c60 = statistics.median(v[2] for v in y)
        r = ratio(m30, m60)
        rows.append((r, key, len(x), len(y), m30, m60, f30, f60, c30, c60))
    flagged = [r for r in rows if r[0] < 0.8 or r[0] > 1.25]
    print(f"{len(rows)} actions compared, {len(flagged)} flagged")
    for r, (vt, aid), n30, n60, m30, m60, f30, f60, c30, c60 in sorted(rows, key=lambda r: r[0]):
        mark = "  <-- FAST" if r < 0.8 else "  <-- SLOW" if r > 1.25 else ""
        if mark or "-v" in sys.argv:
            print(f"  vt={vt} id=0x{aid}: n={n30}/{n60} ms {m30:.0f} -> {m60:.0f} (x{r:.2f}) "
                  f"frames {f30:.0f} -> {f60:.0f} count {c30:.0f} -> {c60:.0f}{mark}")

    print("\n== Character data rates (same class in both runs; changed at least once a second)")
    by_vt30 = {chars30[w][0]: w for w in scan30 if w in chars30}
    by_vt60 = {chars60[w][0]: w for w in scan60 if w in chars60}
    for vt in sorted(set(by_vt30) & set(by_vt60)):
        s_a, s_b = scan30[by_vt30[vt]], scan60[by_vt60[vt]]
        fast, counters = [], []
        for off in sorted(set(s_a) & set(s_b)):
            fu30, fd30, fc30, iu30, id30, ic30 = s_a[off]
            fu60, fd60, fc60, iu60, id60, ic60 = s_b[off]
            for name, a, b in (("float up", fu30, fu60), ("float down", fd30, fd60)):
                if a > 0.01 and b > 0.01 and (ratio(a, b) > 1.6 or ratio(a, b) < 0.6) and fc30 >= 1 and fc60 >= 1:
                    fast.append(f"+0x{off:x} {name} {a:.4g}/s -> {b:.4g}/s (x{ratio(a, b):.2f}), "
                                f"changes {fc30:.1f}/s -> {fc60:.1f}/s")
            if 25 <= ic30 <= 35 and 50 <= ic60 <= 70 and abs(iu30 - ic30) < 2 and abs(iu60 - ic60) < 2:
                counters.append(f"+0x{off:x}")
        print(f"  class vt={vt}: {len(fast)} rates differ")
        for line in fast:
            print("    " + line)
        if counters:
            print(f"    frame counters (+1 every frame, normal unless they time something): {' '.join(counters)}")

    print("\n== Health per second of match time (by calling code)")
    for key in sorted(set(health30) | set(health60)):
        a, b = health30.get(key, 0) / s30, health60.get(key, 0) / s60
        r = ratio(a, b)
        mark = "  <--" if (a > 1 or b > 1) and (r > 1.6 or r < 0.6) else ""
        print(f"  {key[0]:6} caller=0x{key[1]}: {a:.1f}/s -> {b:.1f}/s (x{r:.2f}){mark}")

    print("\n== Effect cues and lines per minute (only those played 5+ times in a run)")
    for key in sorted(set(voice30) | set(voice60)):
        a, b = voice30.get(key, 0), voice60.get(key, 0)
        if a < 5 and b < 5:
            continue
        pa, pb = a * 60 / s30, b * 60 / s60
        r = ratio(pa, pb)
        mark = "  <--" if r > 1.6 or r < 0.6 else ""
        print(f"  {key[0]:5} {key[1]}: {pa:.1f} -> {pb:.1f} per min (x{r:.2f}){mark}")


if __name__ == "__main__":
    main()
