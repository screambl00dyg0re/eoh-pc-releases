#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# r2_run.sh NAME [SECONDS] [MODE]: one unattended rollback test (src/runtime_r2.c; MODE 2: the fast mode). Starts the game, reaches a
# COM vs COM match by itself (the same menu steps as to_match_fixed.sh), fights for SECONDS (default
# 150), closes the game. Results: out/NAME (folder), log out/NAME/log.txt, screenshots out/NAME/shots.
cd -- "$(dirname -- "$0")/../.." || exit 1
name=${1:?name}; seconds=${2:-150}; port=$(pwd -W); run=$port/out/$name
mkdir -p "$run/shots"; pad=$run/pad.txt; : > "$pad"
log=out/eoh/last-run.txt
export SPARTAN_R0=$run SPARTAN_R0_REPLAY=0 SPARTAN_R2=${3:-1} SPARTAN_EOH_SCENE_LOG=1 \
       SPARTAN_PAD_FILE=$pad SPARTAN_FRAME_DUMP_TRIGGER=$run/shots/trigger SPARTAN_DUMP_DIR=$run/shots
w() { timeout "$1" tail -f /dev/null; }
running() { [ -z "$done_file" ] || [ ! -e "$done_file" ]; }
p() { running || return; echo "$1" > "$pad"; w "$2"; : > "$pad"; w "$3"; }
scene() { for _ in $(seq 1 $((${2:-60}*4))); do grep -q "^Scene+: [0-9]* $1 " $log 2>/dev/null && return 0; running || return 1; w 0.25; done; echo "no $1 after ${2:-60} s"; return 1; }
shot() { running && touch "$run/shots/trigger" && w 0.5; }
done_file=$run/done; rm -f "$done_file"
( bash run-eoh.sh > "$run/launch.txt" 2>&1; echo "exit $?" > "$done_file" ) &
w 3
drive() {
    scene ccSceneNetOnlineCheck 60 && w 4
    for _ in 1 2 3 4 5 6; do grep -q "^Scene+: [0-9]* ccSceneTitle " $log && break; p cross 0.3 3; done   # the offline notice
    scene ccSceneTitle 20 || { shot; return; }
    w 2
    for _ in 1 2 3 4; do grep -q "^Scene+: [0-9]* ccSceneModeSelect " $log && break; p cross 0.3 4; done
    scene ccSceneModeSelect 20 || return
    w 5; shot
    p right 0.15 2; p cross 0.3 3; shot
    p right 0.15 2; shot; p cross 0.3 4; [ -n "$SPARTAN_R2_GUESS" ] || p down 0.15 1.5; shot   # 1P vs COM, COM vs COM
    p cross 0.3 5; shot
    scene ccSceneBattleSelectChar 10 || return
    # Each fighter takes two confirmations (character, customization), then the stage.
    for k in $(seq 1 24); do
        grep -q "^Scene+: [0-9]* ccSceneBattleLoading " $log && break
        [ $((k%2)) = 1 ] && p right 0.15 0.7
        p cross 0.2 2
    done
    shot
    scene ccSceneBattleLoading 20 && scene ccSceneBattleRoundMain 90 || return
    for _ in $(seq 1 "$seconds"); do running || return; w 1; done
    shot
}
drive
powershell -NoProfile -Command "\$p=Get-Process spartanport-probe -ErrorAction SilentlyContinue | Where-Object { \$_.Path -eq '$(cygpath -w "$port/out/spartanport-probe.exe")' }; if (\$p) { \$p.CloseMainWindow() | Out-Null; Start-Sleep 8; \$p.Refresh(); if (-not \$p.HasExited) { \$p | Stop-Process -Force } }"
wait
cp $log "$run/log.txt"
py -3 -I - "$run/shots" <<'P'
import glob, os, sys
from PIL import Image
for i, f in enumerate(sorted(glob.glob(sys.argv[1] + '/display_*.raw'), key=os.path.getmtime)):
    try: Image.frombytes('RGBA', (1920, 1080), open(f, 'rb').read(), 'raw', 'BGRA').convert('RGB').resize((960, 540)).save(f'{sys.argv[1]}/{i:02}.png')
    except ValueError as e: print(f, e)
    os.remove(f)
P
cat "$done_file"; grep "^R2\|^STOP\|^R0: fight" "$run/log.txt" | cut -c1-260
