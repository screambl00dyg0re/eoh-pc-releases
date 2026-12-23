#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Starts Eyes of Heaven (CUSA04909) on the native loader. run.py is still the God of War III
# launcher (patches, mods, glyphs, pause menu); this script does only what Eyes of Heaven needs:
# link the game image and the content profile (probe --prepare), start the probe.
#
#   bash run-eoh.sh [GAME_DIR] [extra probe options...]
#
# GAME_DIR defaults to $EOH_GAME_DIR, then C:\eoh-pc\game\CUSA04909. The game folder is only
# read. Prepared files go to out/eoh, saves and GPU caches to out/eoh-user, the log to
# out/eoh/last-run.txt (the run before it is kept as out/eoh/previous-run.txt).
# EOH_OUT_DIR / EOH_USER_DIR use other folders for those (run-eoh-online.sh runs two copies).
# EOH_TIMEOUT=<seconds> closes the game after that long (tests).
set -euo pipefail
cd -- "$(dirname -- "$0")"
game=${EOH_GAME_DIR:-/c/eoh-pc/game/CUSA04909}
if [[ $# -gt 0 && $1 != --* ]]; then game=$1; shift; fi
[[ -f $game/eboot.bin ]] || { echo "No eboot.bin in $game (pass the game folder)." >&2; exit 1; }
out=${EOH_OUT_DIR:-out/eoh}
user=${EOH_USER_DIR:-out/eoh-user}   # tests can point this at a copy of the player's folder (out/eoh-user-test)
mkdir -p "$out" "$user"
# EOH_PROBE: another copy of the program (tools/online-test/run.sh --a-probe: a VPN can exclude it by its path).
probe=${EOH_PROBE:-out/spartanport-probe.exe}
[[ -f $probe ]] || probe=out/spartanport-probe
[[ -f $probe ]] || { echo 'Build the loader first: bash build.sh' >&2; exit 1; }
case $(uname -s) in MINGW*|MSYS*) export PATH="/c/msys64/clang64/bin:$PATH" ;; esac
# The game image is linked by the probe itself, as the launcher does (no Python): the same bytes as
# scripts/prepare.py + link_modules.py + content_profile.py (tests/prepare_compare.sh checks that).
"$probe" --prepare "$game" "$out"
export SPARTAN_VBLANK_HZ=${SPARTAN_VBLANK_HZ:-60}
# The upscalers are God of War III's (its scene, camera and HUD passes): off for Eyes of Heaven.
export SPARTAN_UPSCALER=${SPARTAN_UPSCALER:-none}
export SPARTAN_GPU_USER_DIR=${SPARTAN_GPU_USER_DIR:-$PWD/$user}
# A hang that keeps the screen drawing (a loading animation) is not caught by the stall report:
# creating this file (touch out/eoh/report-now) prints where every thread is, before a restart.
export SPARTAN_THREAD_REPORT_TRIGGER=${SPARTAN_THREAD_REPORT_TRIGGER:-$PWD/$out/report-now}
# Blocking calls note what they wait on, so the reports name it (play-eoh.bat and the launcher set 60 too).
export SPARTAN_HANG_REPORT=${SPARTAN_HANG_REPORT:-60}
command=("$probe" "$out/boot-linked.bin" --content-profile "$out/content.bin" --app0 "$game" --user "$user" "$@")
# Keep the previous run's log (a frozen launch is often followed straight away by a relaunch).
if [[ -s $out/last-run.txt ]]; then mv -f -- "$out/last-run.txt" "$out/previous-run.txt"; fi
echo "Starting Eyes of Heaven (log: $PWD/$out/last-run.txt, the one before: previous-run.txt)"
status=0
if [[ -n ${EOH_TIMEOUT:-} ]]; then
    timeout -k 5 "$EOH_TIMEOUT" "${command[@]}" > "$out/last-run.txt" 2>&1 || status=$?
else
    "${command[@]}" > "$out/last-run.txt" 2>&1 || status=$?
fi
grep -A3 '^STOP' "$out/last-run.txt" || true
exit $status
