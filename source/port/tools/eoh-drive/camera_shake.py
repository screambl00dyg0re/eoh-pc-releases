#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Camera shake from a run log made with SPARTAN_EOH_CAMERA_LOG=1 ("Cam: ms x y z dx dy dz").

    python camera_shake.py RUN.txt [RUN2.txt ...]

A camera that bounces moves up, then down, then up on consecutive frames. For each log this counts
height and pitch reversals per second of camera time (a reversal: the change since the last frame
switches sign and both changes are larger than a small threshold), lists the worst one-second
windows, and gives the median frame time. Camera cuts (jumps over 300 units) are skipped.
"""
import statistics
import sys


def load(path):
    rows = []
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            if line.startswith("Cam: "):
                p = line.split()
                rows.append((int(p[1]), float(p[3]), float(p[6])))   # ms, height (y), pitch (dir y)
    return rows


def reversals(rows, index, threshold):
    out = []
    for a, b, c in zip(rows, rows[1:], rows[2:]):
        d1, d2 = b[index] - a[index], c[index] - b[index]
        if abs(d1) > 300 or abs(d2) > 300:
            continue
        if d1 * d2 < 0 and abs(d1) > threshold and abs(d2) > threshold:
            out.append(c[0])
    return out


def main():
    for path in sys.argv[1:]:
        rows = load(path)
        if len(rows) < 10:
            print(f"{path}: too few Cam: lines")
            continue
        secs = (rows[-1][0] - rows[0][0]) / 1000.0
        dt = statistics.median(b[0] - a[0] for a, b in zip(rows, rows[1:]))
        h = reversals(rows, 1, 0.5)
        p = reversals(rows, 2, 0.0005)
        print(f"{path}: {len(rows)} frames over {secs:.0f} s (frame {dt} ms); "
              f"height reversals {len(h) / secs:.2f}/s, pitch reversals {len(p) / secs:.2f}/s")
        windows = {}
        for t in h + p:
            windows[t // 1000] = windows.get(t // 1000, 0) + 1
        worst = sorted(windows.items(), key=lambda kv: -kv[1])[:8]
        print("  worst seconds (since the log started, count):",
              ", ".join(f"{s}s:{n}" for s, n in sorted(worst)))


if __name__ == "__main__":
    main()
