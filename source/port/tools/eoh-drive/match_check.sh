#!/bin/bash
# match_check.sh [SECONDS] [NAME]: boots, drives to a COM vs COM match (to_match.sh), lets the
# match run SECONDS, closes the game and prints the audio decoder summary. The run log is kept as
# /c/eoh-pc/work/NAME.txt. Extra environment (e.g. SPARTAN_AJM_REUSE_IDS=1) passes through.
cd /c/eoh-pc/repo/port
export SPARTAN_PAD_FILE="C:/eoh-pc/work/drive/pad.txt" SPARTAN_FRAME_DUMP_TRIGGER="C:/eoh-pc/work/drive/trigger" \
       SPARTAN_DUMP_DIR="C:/eoh-pc/work/drive/dump"
: > /c/eoh-pc/work/drive/pad.txt
( bash /c/eoh-pc/work/drive/to_match.sh "${1:-90}"
  powershell -NoProfile -Command "(Get-Process spartanport-probe).CloseMainWindow() | Out-Null"; timeout 25 tail -f /dev/null
  powershell -NoProfile -Command "Stop-Process -Name spartanport-probe -ErrorAction SilentlyContinue" ) &
bash run-eoh.sh > /dev/null; wait
L=out/eoh/last-run.txt; cp $L "/c/eoh-pc/work/${2:-match}.txt"
grep "Runtime: Ajm" $L
