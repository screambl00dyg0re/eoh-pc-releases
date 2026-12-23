#!/bin/bash
# tools/online-test/owner.sh RUN [--you 60|30] [--bot 30|60] [--matches N]: the owner plays an online match on this PC.
# Copy A is a bot (autopilot, src/probe.c pilot_frame): it hosts the room, presses Ready, picks, fights every match,
# takes the Rematch, and after the last match waits until the owner leaves the room. Copy B is the owner's: no
# autopilot and no test switches. Both: rollback, full fights, a light network (15 ms + 5 jitter each way, as the
# owner's rb-run38), DLSS and 16x. The owner: Online battle -> Player Match -> Singles -> Quick Match.
# The bot closes itself when done; this script ends when the owner closes the game, then sums up both logs.
# Start it from a plain Git Bash. Results: out/RUN/{A,B}/log.txt, out/RUN/ap/ (the bot's steps and status).
set -u
here=$(cd "$(dirname "$0")" && pwd)
port=$(cd "$here/../.." && pwd)
R=${1:?usage: owner.sh RUN [--you 60|30] [--bot 30|60] [--matches N]}; shift
YOU=60 BOT=30 MATCHES=2 SELF=""
while [ $# -gt 0 ]; do
  case $1 in
    --you) YOU=$2; shift 2 ;; --bot) BOT=$2; shift 2 ;; --matches) MATCHES=$2; shift 2 ;;
    --self-test) SELF=1; shift ;;   # a second bot plays copy B (Quick Match, short fights, leaves at the end)
    *) echo "owner.sh: unknown option $1"; exit 2 ;;
  esac
done
say() { echo "$(date +%T) +$((SECONDS))s $*"; }
case "${MSYSTEM:-}" in MINGW64|"") ;; *) echo "owner.sh: start it from a plain Git Bash, not the $MSYSTEM build shell"; exit 2 ;; esac
copy_pid() {   # the running copy whose command line names out/eoh-online-<A|B>, or nothing
  powershell -NoProfile -Command "(Get-CimInstance Win32_Process -Filter \"Name='spartanport-probe.exe'\" | Where-Object { \$_.CommandLine -like '*eoh-online-$1*' } | Select-Object -First 1).ProcessId" | tr -d '\r'
}
[ -z "$(copy_pid A)$(copy_pid B)" ] || { echo "owner.sh: online copies are already running; close them first"; exit 2; }
tasklist //FI "IMAGENAME eq shadnet.exe" | grep -qi shadnet || { echo "owner.sh: the shadnet server is not running"; exit 2; }
out=$port/out/$R; ap=$out/ap
rm -rf "$out"; mkdir -p "$out/A" "$out/B" "$ap"
out_w=$(cd "$out" && pwd -W)

{ # the bot's steps (the room steps are run.sh's; the waits for the owner are long)
  echo "abort ccSceneNetworkDisconnectDetection"
  echo "scene ccSceneTitle 150"
  echo "mash cross ccSceneModeSelect 60 3000"
  echo "wait 3500"; echo "press right"; echo "wait 2000"; echo "press cross"; echo "wait 3000"
  echo "press right"; echo "wait 1500"; echo "press right"; echo "wait 1500"
  echo "press cross"; echo "scene ccSceneNetworkMenu 40"
  echo "wait 2000"; echo "press cross"
  echo "scene ccSceneNetCheckPsPlus 20"; echo "ended ccSceneNetCheckPsPlus 20"
  echo "wait 2500"; echo "press cross"
  echo "wait 3500"; echo "press cross"; echo "wait 3500"
  echo "press down"; echo "wait 1000"; echo "press down"; echo "wait 1500"
  echo "press cross"; echo "wait 6000"
  echo "press cross"; echo "wait 7000"
  echo "signal hosting"
  echo "mark room ready: waiting for the owner to join"
  echo "peer 1800"                                          # the owner's copy is in the room
  echo "mash cross ccSceneNetworkBattleSelectChar 900 8000" # Ready again every 8 s until both are ready
  echo "wait 1500"
  echo "mash cross,right ccSceneBattleLoading 900 900"      # the bot's fighter; waits for the owner's pick
  for m in $(seq 1 "$MATCHES"); do
    echo "mark match $m"
    echo "mash cross ccSceneBattleRoundMain 150 700"
    echo "fight a ccSceneNetworkPlayerBattleEnd 1500"
    echo "mash cross ccSceneNetworkPlayerBattleEndMenu 90 1400"
    echo "wait 1500"
    if [ "$m" -lt "$MATCHES" ]; then
      echo "press cross"; echo "scene ccSceneBattleLoadRetry 900"           # Rematch; waits for the owner's
    else
      echo "ended ccSceneNetworkPlayerBattleRoot 1800 4000"                  # Rematch, then "opponent left": OK
    fi
  done
  echo "done"
} > "$ap/A.txt"
if [ -n "$SELF" ]; then { # --self-test: what the owner does, scripted (run.sh's joining steps)
  echo "abort ccSceneNetworkDisconnectDetection"
  echo "scene ccSceneTitle 150"
  echo "mash cross ccSceneModeSelect 60 3000"
  echo "wait 3500"; echo "press right"; echo "wait 2000"; echo "press cross"; echo "wait 3000"
  echo "press right"; echo "wait 1500"; echo "press right"; echo "wait 1500"
  echo "press cross"; echo "scene ccSceneNetworkMenu 40"
  echo "wait 2000"; echo "press cross"
  echo "scene ccSceneNetCheckPsPlus 20"; echo "ended ccSceneNetCheckPsPlus 20"
  echo "wait 2500"; echo "press cross"
  echo "wait 3500"; echo "press cross"; echo "wait 3500"
  echo "waitfor hosting 180"; echo "wait 1000"
  echo "press cross"; echo "wait 16000"
  echo "mash cross ccSceneNetworkBattleSelectChar 40 8000"
  echo "wait 1500"; echo "press right"; echo "wait 700"
  echo "mash cross,right ccSceneBattleLoading 90 900"
  for m in $(seq 1 "$MATCHES"); do
    echo "mash cross ccSceneBattleRoundMain 150 700"
    echo "fight b ccSceneNetworkPlayerBattleEnd 600"
    echo "mash cross ccSceneNetworkPlayerBattleEndMenu 90 1400"
    echo "wait 1500"
    if [ "$m" -lt "$MATCHES" ]; then echo "press cross"; echo "scene ccSceneBattleLoadRetry 40"
    else
      echo "press down"; echo "wait 600"; echo "press down"; echo "wait 600"; echo "press cross"; echo "wait 1200"
      echo "press up"; echo "wait 600"; echo "press cross"
      echo "ended ccSceneNetworkPlayerBattleRoot 40 4000"; echo "wait 3000"
    fi
  done
  echo "done"
} > "$ap/B.txt"; fi

start_copy() {   # A|B FPS [autopilot]
  local c=$1 fi=2; [ "$2" = 60 ] && fi=1
  local pilot=""
  [ "$c" = A ] || [ -n "$SELF" ] && pilot="SPARTAN_AUTOPILOT=$out_w/ap/$c.txt SPARTAN_AUTOPILOT_DIR=$out_w/ap SPARTAN_AUTOPILOT_NAME=$c"
  [ -n "$SELF" ] && pilot="$pilot SPARTAN_NET_TEST_FIGHT=20"
  ( cd "$port" && env SPARTAN_EOH_FRAME_INTERVAL=$fi SPARTAN_GUEST_COMMIT_ON_MAP=1 SPARTAN_EOH_SCENE_LOG=1 \
      SPARTAN_ANISOTROPY=16 SPARTAN_EOH_AA=dlss $pilot \
      bash run-eoh-online.sh "$c" --rollback --delay 15 --jitter 5 > "$out/$c/console.txt" 2>&1 ) &
}
free=$(powershell -NoProfile -Command "[math]::Round((Get-CimInstance Win32_OperatingSystem).FreeVirtualMemory/1MB,1)" | tr -d '\r')
echo "free commit memory at start: ${free} GB" > "$out/memory.txt"
say "$R: the bot (copy A) at $BOT FPS hosts; you (copy B) at $YOU FPS join with Quick Match; $MATCHES matches; free commit memory ${free} GB"
start_copy A "$BOT"; sleep 3; start_copy B "$YOU"

last=""; bot_closed=0
while :; do
  s=$(cat "$ap/status-A.txt" 2>/dev/null)
  [ "$s" != "$last" ] && { say "bot: $s"; last=$s; }
  if [ "$bot_closed" = 0 ]; then
    case "$s" in DONE*|FAILED*)
      pid=$(copy_pid A)
      [ -n "$pid" ] && powershell -NoProfile -Command "\$p=Get-Process -Id $pid -ErrorAction SilentlyContinue; if (\$p) { \$p.CloseMainWindow() | Out-Null; if (-not \$p.WaitForExit(5000)) { \$p | Stop-Process -Force } }" >/dev/null 2>&1
      bot_closed=1; say "bot closed" ;;
    esac
  fi
  if [ -n "$SELF" ]; then
    sb=$(cat "$ap/status-B.txt" 2>/dev/null)
    [ "$sb" != "${lastb:-}" ] && { say "stand-in: $sb"; lastb=$sb; }
    case "$sb" in DONE*|FAILED*)
      if [ "$bot_closed" = 1 ] || case "$sb" in FAILED*) true ;; *) false ;; esac; then
        pid=$(copy_pid B); [ -n "$pid" ] && powershell -NoProfile -Command "Stop-Process -Id $pid -Force" >/dev/null 2>&1
      fi ;;
    esac
    [ "$SECONDS" -ge 1200 ] && { say "self-test time limit"; for c in A B; do pid=$(copy_pid $c); [ -n "$pid" ] && powershell -NoProfile -Command "Stop-Process -Id $pid -Force" >/dev/null 2>&1; done; }
  fi
  if [ "$SECONDS" -ge 20 ] && [ -z "$(copy_pid B)" ]; then say "your game is closed"; break; fi
  sleep 2
done
pid=$(copy_pid A)
[ -n "$pid" ] && { powershell -NoProfile -Command "Stop-Process -Id $pid -Force" >/dev/null 2>&1; say "bot closed (it was still running)"; }
sleep 1
for c in A B; do cp "$port/out/eoh-online-$c/last-run.txt" "$out/$c/log.txt" 2>/dev/null; done

cd "$out"
for c in A B; do
  l=$c/log.txt; [ -s "$l" ] || continue
  echo "== copy $c ($([ $c = A ] && echo bot || echo you)): faults $(grep -c '^Fault\|^STOP' "$l"), heap errors $(grep -c 'heap error' "$l"), disconnects $(grep -c 'Scene+: [0-9]* ccSceneNetworkDisconnectDetection' "$l"), CANNOT $(grep -c CANNOT "$l"), late frames $(grep -c 'was LATE' "$l")"
  grep -h "^Online FPS\|^Runtime: switched\|^R4: new threads no\|^Fault\|^STOP" "$l" | sort | uniq -c | sort -rn | head -8 | sed 's/^/    /'
  grep -h "^R2 fast: [0-9]* frames shown" "$l" | awk '{n++; if (match($0,/longest [0-9.]+/)) { v=substr($0,RSTART+8,RLENGTH-8)+0; if (v>w) w=v } } END { if (n) printf "    %d frame reports, longest frame %.1f ms\n", n, w }'
done
