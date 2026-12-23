#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Report for a run with SPARTAN_EOH_FPS_SITES=1: which of the engine's frames-per-second reads
(probe.c, eoh_fps_sites.h) ran, in which scenes, and on how many game frames.

    python fps_sites_report.py RUN.txt [SITES_BY_FILE.txt]

Each "FpsSites:" line covers the time between two scene events (in=+Name: since that scene
started, in=-Name: since it ended). A read that runs on (nearly) every frame of a scene is a
check like "counter >= fps*5" against a count that the scene's update raises, the usual shape of
a 60 FPS timing bug when that update runs on every frame. A read that runs once or a few times
sets a length at the start of something. SITES_BY_FILE (lines "file count addr addr ...") adds
the source file of each read.
"""
import re
import sys
from collections import defaultdict

LINE = re.compile(r"^FpsSites: (\d+) ms=(\d+) frames=(\d+) in=(\S+)(.*)$")


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 1
    files = {}
    if len(sys.argv) > 2:
        for line in open(sys.argv[2], encoding="utf8", errors="replace"):
            if line.startswith("#"):
                continue
            parts = line.split()
            for a in parts[2:]:
                files[int(a, 16)] = parts[0]
    per_site = defaultdict(list)      # addr -> [(scene, hit frames, scene frames, ms)]
    scenes = defaultdict(lambda: [0, 0])   # scene -> [frames, ms]
    for line in open(sys.argv[1], encoding="utf8", errors="replace"):
        m = LINE.match(line)
        if not m:
            continue
        ms, frames, scene = int(m.group(2)), int(m.group(3)), m.group(4)
        scenes[scene][0] += frames
        scenes[scene][1] += ms
        for item in m.group(5).split():
            a, n = item.split("=")
            per_site[int(a, 16)].append((scene, int(n), frames, ms))
    if not per_site:
        print("no FpsSites lines (was SPARTAN_EOH_FPS_SITES=1 set?)")
        return 1
    every, often, once = [], [], []
    for a, rows in per_site.items():
        best = max(rows, key=lambda r: (r[1] / max(r[2], 1), r[1]))
        share = best[1] / max(best[2], 1)
        total = sum(r[1] for r in rows)
        entry = (a, share, total, best, sorted({r[0] for r in rows}))
        if share >= 0.8 and best[2] >= 10:
            every.append(entry)
        elif total > 5:
            often.append(entry)
        else:
            once.append(entry)
    print("%d of the reads ran (%d scene intervals)" % (len(per_site), sum(len(v) for v in per_site.values())))

    def show(title, rows):
        print("\n== %s (%d)" % (title, len(rows)))
        for a, share, total, best, where in sorted(rows, key=lambda e: (files.get(e[0], "~"), e[0])):
            print("  %7x %-36s hit on %5d frames; best %-28s %4d/%-5d (%3.0f%%)  scenes: %s" % (
                a, files.get(a, "?")[:36], total, best[0][:28], best[1], best[2], 100 * share,
                ",".join(where)[:120]))

    show("Read on nearly every frame of a scene (compare checks: look first)", every)
    show("Read many times", often)
    show("Read once or a few times (lengths set at a start)", once)
    print("\n== Scene time covered")
    for s, (f, ms) in sorted(scenes.items(), key=lambda kv: -kv[1][1])[:40]:
        print("  %-40s %7d frames %8.1f s" % (s, f, ms / 1000))
    return 0


if __name__ == "__main__":
    sys.exit(main())
