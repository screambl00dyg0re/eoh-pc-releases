#!/bin/bash
# Drives a fresh boot to a COM vs COM match (timings from the first manual run), then waits.
cd /c/eoh-pc/work/drive
w() { timeout "$1" tail -f /dev/null; }
w 25; ./shot.sh m01 >/dev/null
./press.sh cross 0.3 3; ./shot.sh m02 >/dev/null      # offline notice -> title
./press.sh cross 0.3 3                                  # second notice if any
./press.sh cross 0.3 5; ./shot.sh m03 >/dev/null      # title -> mode intro
./press.sh right 0.15 2; ./press.sh cross 0.3 3; ./shot.sh m04 >/dev/null
./press.sh right 0.15 2; ./shot.sh m05 >/dev/null     # Free Battle
./press.sh cross 0.3 4; ./press.sh down 0.15 1.5; ./shot.sh m06 >/dev/null
./press.sh cross 0.3 5; ./shot.sh m07 >/dev/null      # character select
./press.sh options 0.2 3; ./press.sh up 0.15 1; ./press.sh cross 0.2 6; ./shot.sh m08 >/dev/null
./press.sh cross 0.2 20; ./shot.sh m09 >/dev/null     # stage -> loading -> match
w "${1:-90}"; ./shot.sh m10 >/dev/null
