#!/bin/bash
# Boots the game for $1 seconds with thread reports on, requests a full report, closes it; prints a summary.
cd /c/eoh-pc/repo/port
export SPARTAN_HANG_REPORT=20 SPARTAN_THREAD_REPORT_TRIGGER="C:/eoh-pc/work/drive/report" SPARTAN_PAD_FILE="C:/eoh-pc/work/drive/pad.txt"
: > /c/eoh-pc/work/drive/pad.txt
( timeout "${1:-45}" tail -f /dev/null; touch /c/eoh-pc/work/drive/report; timeout 4 tail -f /dev/null
  powershell -NoProfile -Command "(Get-Process spartanport-probe).CloseMainWindow() | Out-Null"; timeout 25 tail -f /dev/null
  powershell -NoProfile -Command "Stop-Process -Name spartanport-probe -ErrorAction SilentlyContinue" ) &
bash run-eoh.sh > /dev/null; wait
L=out/eoh/last-run.txt; cp $L "/c/eoh-pc/work/${2:-boot}.txt"
echo "Xfbin reads: $(grep -c "guest thread 'Xfbin read' created" $L), read problems: $(grep -c 'Read problem' $L)"
grep 'Read problem' $L | head -5
grep "audio levels port 0" $L | head -3 | cut -c1-120
grep -A1 "Xfbin load request" $L | grep -v "^--" | tail -2 | cut -c1-200
