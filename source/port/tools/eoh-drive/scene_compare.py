#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Compares scene lengths and speaking-line timing between a 30 FPS and a 60 FPS run log made with
SPARTAN_EOH_SCENE_LOG=1 (and SPARTAN_EOH_VOICE_LOG=1 for the lines).

    python scene_compare.py RUN30.txt RUN60.txt [-v]

Play the same thing in both runs (for example the first story chapter, skipping nothing). Scenes are
matched by name in the order they ran. A cutscene, intro or result screen that plays on its own
should take the same time at both rates; one that is clearly shorter at 60 FPS still counts game
frames. Scenes that wait for the player (menus, free walk, battles) differ by how fast you were,
so they are listed but not flagged unless -v. Inside matched cutscenes (ccSceneDemo...), each
speaking line's start time since the scene began is compared too.
"""
import difflib
import re
import sys

SCENE_BEGIN = re.compile(r"^Scene\+: (\d+) (\S+) obj=(\w+)")
SCENE_END = re.compile(r"^Scene-: (\d+) (\S+) ms=([\d.]+) obj=(\w+)")
LINE = re.compile(r"^Voice: (\d+) line text=(\S+)")
# Scenes that run on their own (no player input decides their length).
AUTOMATIC = re.compile(r"Demo|Movie|Begin|RoundBegin|RoundEnd|BattleEnd$|Logo|Loading|StaffRoll|Arasuji|Result")


def load(path):
    scenes, open_scenes, lines = [], {}, []
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            m = SCENE_BEGIN.match(line)
            if m:
                open_scenes[m[3]] = len(scenes)
                scenes.append({"name": m[2], "start": int(m[1]), "ms": None, "lines": []})
                continue
            m = SCENE_END.match(line)
            if m and m[4] in open_scenes:
                scenes[open_scenes.pop(m[4])]["ms"] = float(m[3])
                continue
            m = LINE.match(line)
            if m:
                lines.append((int(m[1]), m[2]))
    # Each line belongs to the newest scene that had started and not yet ended at that time.
    for t, text in lines:
        best = None
        for s in scenes:
            end = s["start"] + (s["ms"] if s["ms"] is not None else 1e12)
            if s["start"] <= t <= end and (best is None or s["start"] >= best["start"]):
                best = s
        if best is not None:
            best["lines"].append((t - best["start"], text))
    return [s for s in scenes if s["ms"] is not None]


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("-")]
    verbose = "-v" in sys.argv
    if len(args) != 2:
        sys.exit(__doc__)
    a, b = load(args[0]), load(args[1])
    print(f"Scenes: 30 FPS {len(a)}, 60 FPS {len(b)}")
    sm = difflib.SequenceMatcher(a=[s["name"] for s in a], b=[s["name"] for s in b], autojunk=False)
    flagged = 0
    for tag, i1, i2, j1, j2 in sm.get_opcodes():
        if tag != "equal":
            continue
        for x, y in zip(a[i1:i2], b[j1:j2]):
            auto = bool(AUTOMATIC.search(x["name"]))
            if x["ms"] < 200 and y["ms"] < 200:
                continue
            r = y["ms"] / x["ms"] if x["ms"] else float("inf")
            bad = auto and (r < 0.85 or r > 1.15)
            flagged += bad
            if bad or verbose:
                kind = "auto" if auto else "player"
                print(f"  {x['name']:<40} {kind:6} {x['ms']:9.0f} ms -> {y['ms']:9.0f} ms (x{r:.2f})"
                      + ("  <-- DIFFERENT" if bad else ""))
            if auto and x["lines"] and y["lines"]:
                lm = difflib.SequenceMatcher(a=[t for _, t in x["lines"]], b=[t for _, t in y["lines"]], autojunk=False)
                for ltag, k1, k2, l1, l2 in lm.get_opcodes():
                    if ltag != "equal":
                        continue
                    for (ta, text), (tb, _) in zip(x["lines"][k1:k2], y["lines"][l1:l2]):
                        if ta < 300 and tb < 300:
                            continue
                        lr = tb / ta if ta else float("inf")
                        if lr < 0.9 or lr > 1.1 or verbose:
                            print(f"      line {text}: starts at {ta} ms -> {tb} ms (x{lr:.2f})"
                                  + ("  <-- DIFFERENT" if (lr < 0.9 or lr > 1.1) else ""))
    print(f"{flagged} automatic scenes differ by more than 15%")


if __name__ == "__main__":
    main()
