# drawcmp.py RUN_DIR [A B ...]: compares the fight random draws (generator "m") of copies A and B (or each listed copy
# with the first) frame by frame, using each
# frame's LAST run (a replay replaces what the first run drew). Prints frames where the counts differ ("wobbles").
import sys, collections

def history(path):
    """Returns one dict per round: frame -> list of caller chains (the last run of that frame).
    Each line gets a place in the main loop's order: the pass that runs fight frame F does (0) the bone-height draw
    (FUN_01135195 via 0x9258de, labelled F-1: the frame number moves on later), (1) the network step (labelled F-1,
    7937df 950ba7 950481; in a replay a bare "m 1 af1969" labelled F), (2) the fight's own tasks (labelled F).
    A line placed before the newest one seen (or the first hidden line) starts a replay: everything from it on is
    run again. (2026-12-08: the old version compared raw frame numbers, so every bone-height draw made the next
    network-step line look like a replay and wiped that frame's draws: false wobbles in rb-run36/42/44.)"""
    rounds = []
    entries = None        # [(place, chain)] in place order
    newest = None
    was_hidden = False
    for line in open(path, errors='replace'):
        p = line.split()
        if len(p) < 3 or p[1] != 'm':
            continue
        label = p[0]
        hidden = label.endswith('h')
        try:
            f = int(label.rstrip('h'))
        except ValueError:
            continue
        if f < 1:                 # outside a fight
            was_hidden = hidden
            continue
        chain = ' '.join(p[4:])
        if '9258de' in p[4:]:
            place = (f + 1, 0)
        elif chain == '':
            place = (f, 1)
        elif '950481' in chain:
            place = (f + 1, 1)
        else:
            place = (f, 2)
        # A new round: frames start again. A replay's lines are hidden ("h"), a new round's are not, unless it is back
        # at the round's start (rb-run84: a slow PC made rewinds 30-62 frames deep, read as 57 new rounds before).
        if entries is None or (place[0] < newest[0] - 30 and (not hidden or place[0] <= 30)):
            entries = []
            rounds.append(entries)
            newest = place
        step = chain == '' or '950481' in chain
        # A network-step line only marks a replay's start (the first hidden line): after a replay the step's line can
        # come bare and labelled with the frame just replayed (rb-run44 A 3486), which would look like a step back.
        if (hidden and not was_hidden) or (not step and place < newest):  # a replay starts here
            while entries and entries[-1][0] >= place:
                entries.pop()
            newest = place
        was_hidden = hidden
        # the network step's draws differ per copy by its waiting steps and are accounted for separately (net_taken)
        if step:
            continue
        if place > newest:
            newest = place
        entries.append((place, chain))
    out = []
    for entries in rounds:
        final = {}
        for place, chain in entries:
            final.setdefault(place[0], []).append(chain)
        out.append(final)
    return out

run = sys.argv[1]
copies = sys.argv[2:] or ['A', 'B']   # every copy after the first against the first (four-player runs: B, C, D vs A)
first = copies[0]
ra = history(f'{run}/{first}/draws.txt')
for other in copies[1:]:
    rb = history(f'{run}/{other}/draws.txt')
    print(f"{run}: rounds {first} {len(ra)}, {other} {len(rb)}")
    for n, (a, b) in enumerate(zip(ra, rb), 1):
        frames = sorted(set(a) | set(b))
        last = min(max(a or [0]), max(b or [0])) - 12     # the newest frames may still be replayed
        bad = []
        for f in frames:
            if f > last:
                break
            if collections.Counter(a.get(f, [])) != collections.Counter(b.get(f, [])):
                bad.append(f)
        print(f"  round {n}: frames 1-{last}: {len(bad)} frames with different draws")
        for f in bad[:12]:
            ca, cb = collections.Counter(a.get(f, [])), collections.Counter(b.get(f, []))
            only_a = ca - cb; only_b = cb - ca
            print(f"    frame {f}: {first} only {sum(only_a.values())} {list(only_a)[:1]}  "
                  f"{other} only {sum(only_b.values())} {list(only_b)[:1]}")
