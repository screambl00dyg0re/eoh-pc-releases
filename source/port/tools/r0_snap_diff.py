# SPDX-License-Identifier: GPL-2.0-or-later
"""Rollback step R0b: find live health and position in the R0 recorder's snapshots.

    python -I tools/r0_snap_diff.py <R0 folder>

Reads <folder>/snap-<fight>.bin (written by src/runtime_r0.c) and prints, per region of the fighter
objects, the 4-byte float fields that behave like health (starts above zero, changes, and ends at zero
for a knocked-out fighter) and runs of three floats that behave like a position (keep moving, stay in a
sane range). For each candidate it also says whether the replays (fight 2, 3...) hold the same values
at the same frames.
"""
import math
import os
import struct
import sys

REGIONS = ["unit", "character", "gauges (current, maximum) x32", "health object"]


def load(path):
    """{(frame, player): (team, [(address, bytes), ...])}"""
    out = {}
    with open(path, "rb") as f:
        data = f.read()
    at = 0
    while at + 20 <= len(data):
        magic, frame, player, team, count = struct.unpack_from("<5I", data, at)
        if magic != 0x4E533052:
            raise SystemExit(f"{path}: bad record at byte {at}")
        at += 20
        regions = []
        for _ in range(count):
            address, size = struct.unpack_from("<QI", data, at)
            at += 12
            regions.append((address, data[at:at + size]))
            at += size
        out[(frame, player)] = (team, regions)
    return out


def floats(blob):
    n = len(blob) // 4
    return struct.unpack_from(f"<{n}f", blob)


def series(snaps, player, region):
    frames = sorted(f for f, p in snaps if p == player)
    rows = []
    for frame in frames:
        team, regions = snaps[(frame, player)]
        if region < len(regions) and regions[region][1]:
            rows.append((frame, floats(regions[region][1])))
    return rows


def sane(v):
    return math.isfinite(v) and abs(v) < 1e6


def main():
    folder = sys.argv[1] if len(sys.argv) > 1 else "out/r0-run"
    fights = {}
    for name in sorted(os.listdir(folder)):
        if name.startswith("snap-") and name.endswith(".bin"):
            fights[int(name[5:-4])] = load(os.path.join(folder, name))
    if 1 not in fights:
        raise SystemExit(f"no snap-1.bin in {folder}")
    first = fights[1]
    players = sorted({p for _, p in first})
    teams = {p: first[next(k for k in first if k[1] == p)][0] for p in players}
    print(f"fight 1: {len({f for f, _ in first})} snapshots, players {players}, teams {teams}")

    def replay_note(player, region, index):
        notes = []
        for n, snaps in sorted(fights.items()):
            if n == 1:
                continue
            same = differ = 0
            for frame, row in series(snaps, player, region):
                if (frame, player) not in first:
                    continue
                base = floats(first[(frame, player)][1][region][1])
                if index < len(base) and index < len(row):
                    if struct.pack("<f", row[index]) == struct.pack("<f", base[index]):
                        same += 1
                    else:
                        differ += 1
            notes.append(f"fight {n}: {same} same/{differ} differ")
        return "; ".join(notes) if notes else "no replays"

    for region, name in enumerate(REGIONS):
        print(f"\n== {name} ==")
        health = []
        moving = {}
        for player in players:
            rows = series(first, player, region)
            if len(rows) < 3:
                continue
            width = min(len(r) for _, r in rows)
            for i in range(width):
                values = [r[i] for _, r in rows]
                if not all(sane(v) for v in values):
                    continue
                changes = sum(1 for a, b in zip(values, values[1:]) if a != b)
                if changes == 0:
                    continue
                start, end, low = values[0], values[-1], min(values)
                ups = sum(1 for a, b in zip(values, values[1:]) if b > a)
                if start > 1 and low >= 0 and end < start and ups <= changes // 3:
                    health.append((player, i, start, end, changes, ups))
                if changes >= len(values) // 3:
                    moving.setdefault(player, set()).add(i)
        # Health: same field index across players, ending at zero for at least one of them.
        by_field = {}
        for player, i, start, end, changes, ups in health:
            by_field.setdefault(i, []).append((player, start, end, changes, ups))
        ranked = sorted(by_field.items(), key=lambda kv: (-sum(1 for x in kv[1] if x[2] == 0), -len(kv[1])))
        for i, rows in ranked[:12]:
            desc = ", ".join(f"p{p} {s:g}->{e:g} ({c} changes, {u} up)" for p, s, e, c, u in rows)
            print(f" health? +0x{i * 4:x}: {desc}  [{replay_note(rows[0][0], region, i)}]")
        # Position: three consecutive moving fields, same offsets for every player.
        common = set.intersection(*moving.values()) if moving and len(moving) == len(players) else set()
        runs = sorted(i for i in common if i + 1 in common and i + 2 in common)
        shown = 0
        for i in runs:
            if shown >= 8:
                break
            p = players[0]
            rows = series(first, p, region)
            xs = [r[i:i + 3] for _, r in rows]
            if max(abs(v) for t in xs for v in t) > 100000:
                continue
            print(f" position? +0x{i * 4:x}: p{p} first {tuple(round(v, 2) for v in xs[0])} "
                  f"last {tuple(round(v, 2) for v in xs[-1])}  [{replay_note(p, region, i)}]")
            shown += 1


if __name__ == "__main__":
    main()
