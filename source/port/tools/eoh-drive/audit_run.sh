#!/bin/bash
# audit_run.sh RATE [SECONDS] [NAME]: one 60 FPS audit run. Boots with the frame interval for RATE
# (30 or 60), drives to a COM vs COM match (to_match.sh), lets it run SECONDS (default 150), closes
# the game and keeps the log as /c/eoh-pc/work/NAME.txt (default audit30 / audit60). Then compare:
#   python tools/eoh-drive/audit_compare.py /c/eoh-pc/work/audit30.txt /c/eoh-pc/work/audit60.txt
cd /c/eoh-pc/repo/port
rate=${1:?30 or 60}
case $rate in 30) interval=0 ;; 60) interval=1 ;; *) echo "RATE is 30 or 60" >&2; exit 1 ;; esac
export SPARTAN_EOH_FRAME_INTERVAL=$interval SPARTAN_EOH_AUDIT=1 SPARTAN_EOH_HEALTH_LOG=1 SPARTAN_EOH_VOICE_LOG=1
export SPARTAN_PAD_FILE="C:/eoh-pc/work/drive/pad.txt" SPARTAN_FRAME_DUMP_TRIGGER="C:/eoh-pc/work/drive/trigger" \
       SPARTAN_DUMP_DIR="C:/eoh-pc/work/drive/dump"
: > /c/eoh-pc/work/drive/pad.txt
# Only this checkout's game is closed (another copy, e.g. the online test, may be running).
mine="Get-Process spartanport-probe -ErrorAction SilentlyContinue | Where-Object { \$_.Path -eq 'C:\\eoh-pc\\repo\\port\\out\\spartanport-probe.exe' }"
( bash /c/eoh-pc/work/drive/${EOH_DRIVE:-to_match_fixed.sh} "${2:-150}"
  powershell -NoProfile -Command "$mine | ForEach-Object { \$_.CloseMainWindow() } | Out-Null"; timeout 25 tail -f /dev/null
  powershell -NoProfile -Command "$mine | Stop-Process" ) &
bash run-eoh.sh > /dev/null; wait
L=out/eoh/last-run.txt; cp $L "/c/eoh-pc/work/${3:-audit$rate}.txt"
grep -c "^Act: " $L; grep "60 FPS audit\|Eyes of Heaven at" $L
