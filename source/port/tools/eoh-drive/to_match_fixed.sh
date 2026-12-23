#!/bin/bash
# to_match.sh with fixed fighters (no random select): the four characters right of the cursor's
# start, so a 30 FPS and a 60 FPS audit run fight the same match-up on the same stage.
cd /c/eoh-pc/work/drive
w() { timeout "$1" tail -f /dev/null; }
w 25; ./shot.sh m01 >/dev/null
./press.sh cross 0.3 3; ./shot.sh m02 >/dev/null
./press.sh cross 0.3 3
./press.sh cross 0.3 5; ./shot.sh m03 >/dev/null
./press.sh right 0.15 2; ./press.sh cross 0.3 3; ./shot.sh m04 >/dev/null
./press.sh right 0.15 2; ./shot.sh m05 >/dev/null
./press.sh cross 0.3 4; ./press.sh down 0.15 1.5; ./shot.sh m06 >/dev/null
./press.sh cross 0.3 5; ./shot.sh m07 >/dev/null      # character select
./press.sh cross 0.2 3; ./shot.sh p1 >/dev/null
./press.sh right 0.15 1; ./press.sh cross 0.2 3; ./shot.sh p2 >/dev/null
./press.sh right 0.15 1; ./press.sh cross 0.2 3; ./shot.sh p3 >/dev/null
./press.sh right 0.15 1; ./press.sh cross 0.2 4; ./shot.sh p4 >/dev/null
./press.sh cross 0.2 6; ./shot.sh m08 >/dev/null
./press.sh cross 0.2 20; ./shot.sh m09 >/dev/null
w "${1:-90}"; ./shot.sh m10 >/dev/null
