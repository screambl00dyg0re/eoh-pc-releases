#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Checks that `spartanport-probe --prepare` (src/prepare_game.c) writes the same boot-linked.bin and
# content.bin as the reference Python scripts. Needs a game folder and Python; nothing is launched.
#   bash tests/prepare_compare.sh [GAME_DIR]
set -euo pipefail
cd -- "$(dirname -- "$0")/.."
game=${1:-${EOH_GAME_DIR:-/c/eoh-pc/game/CUSA04909}}
probe=out/spartanport-probe.exe
[[ -f $probe ]] || probe=out/spartanport-probe
case $(uname -s) in MINGW*|MSYS*) export PATH="/c/msys64/clang64/bin:$PATH" ;; esac
python=$(command -v python3 || command -v python)
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
mkdir -p "$work/python" "$work/c"
"$python" scripts/prepare.py "$game" --out "$work/python" >/dev/null
"$python" scripts/link_modules.py "$game" --out "$work/python" >/dev/null
"$python" scripts/content_profile.py "$game" --out "$work/python" >/dev/null
"$probe" --prepare "$game" "$work/c" >/dev/null
status=0
for file in boot-linked.bin content.bin; do
    if cmp -s "$work/python/$file" "$work/c/$file"; then echo "PASS: $file identical"; else echo "FAIL: $file differs"; status=1; fi
done
exit $status
