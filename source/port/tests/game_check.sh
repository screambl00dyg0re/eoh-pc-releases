#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Checks `spartanport-probe --check-game` (src/prepare_game.c, the launcher's first-run check) on
# the player's game folder and on altered copies made in out/game-check-work (git-ignored, deleted
# afterwards; a relative path, so Git Bash's and MSYS2's tools and the probe all find the same
# folder, which a /tmp path does not guarantee):
#   the real folder -> ok; another title id -> error; another version -> error;
#   one changed byte in the game code -> warning;
#   with EOH_DLC_EBOOT (an eboot.bin carrying the dlcldr DLC-loader patch) -> ok, repaired, and
#   --prepare writes the same boot-linked.bin as from the clean folder.
#   bash tests/game_check.sh [GAME_DIR]
set -euo pipefail
cd -- "$(dirname -- "$0")/.."
game=${1:-${EOH_GAME_DIR:-/c/eoh-pc/game/CUSA04909}}
dlc_eboot=${EOH_DLC_EBOOT:-/d/eoh-pc-backup/CUSA04909-original/eboot.bin}
probe=$PWD/out/spartanport-probe.exe
[[ -f $probe ]] || probe=$PWD/out/spartanport-probe
case $(uname -s) in MINGW*|MSYS*) export PATH="/c/msys64/clang64/bin:$PATH" ;; esac
python=$(command -v python3 || command -v python)
work=out/game-check-work
rm -rf -- "$work"
mkdir -p "$work"
trap 'rm -rf -- "$work"' EXIT
status=0

copy() {  # copy NAME [eboot]: a game folder in $work with sce_sys, sce_module and an eboot.bin
    mkdir -p "$work/$1"
    cp -r "$game/sce_sys" "$game/sce_module" "$work/$1/"
    cp "${2:-$game/eboot.bin}" "$work/$1/eboot.bin"
}
expect() {  # expect LABEL EXIT RESULT FOLDER [extra grep]
    local out code=0
    out=$("$probe" --check-game "$4") || code=$?
    if [[ $code == "$2" ]] && grep -qx "result: $3" <<<"$out" && { [[ -z ${5:-} ]] || grep -q "$5" <<<"$out"; }; then
        echo "PASS: $1 ($3)"
    else
        echo "FAIL: $1: exit $code, wanted $2 / $3"; echo "$out" | sed 's/^/    /'; status=1
    fi
}
# Same-length byte replacements in a copied file (Python, isolated mode).
replace() { "$python" -I -c '
import sys
p, old, new = sys.argv[1], sys.argv[2].encode(), sys.argv[3].encode()
d = open(p, "rb").read()
assert old in d and len(old) == len(new)
open(p, "wb").write(d.replace(old, new))' "$@"; }

expect "your game folder" 0 ok "$game" "^dlc-loader-patch: none"

copy region
replace "$work/region/sce_sys/param.sfo" CUSA04909 CUSA00000
expect "another title id" 1 error "$work/region" "CUSA00000"

copy version
replace "$work/version/sce_sys/param.sfo" 01.00 01.04
expect "another version" 1 error "$work/version" "version 01.04"

copy changed
"$python" -I -c '
import struct, sys
p = sys.argv[1]
d = bytearray(open(p, "rb").read())
for i in range(struct.unpack_from("<H", d, 24)[0]):
    flags, off = struct.unpack_from("<QQ", d, 32 + i * 32)
    if flags & 0x800 and (flags >> 20) & 4095 == 0:
        d[off + 0x100000] ^= 1
        break
else:
    sys.exit("no code segment")
open(p, "wb").write(d)' "$work/changed/eboot.bin"
expect "one changed code byte" 2 warning "$work/changed"

if [[ -f $dlc_eboot ]]; then
    copy dlc "$dlc_eboot"
    expect "DLC-loader patch" 0 ok "$work/dlc" "^dlc-loader-patch: found"
    mkdir -p "$work/out-clean" "$work/out-dlc"
    "$probe" --prepare "$game" "$work/out-clean" >/dev/null
    "$probe" --prepare "$work/dlc" "$work/out-dlc" | grep -q '^Repaired:' || { echo "FAIL: no Repaired line"; status=1; }
    if [[ $(sha256sum < "$work/out-clean/boot-linked.bin") == "$(sha256sum < "$work/out-dlc/boot-linked.bin")" ]]; then
        echo "PASS: repaired game prepares identical to the clean one"
    else
        echo "FAIL: repaired boot-linked.bin differs"; status=1
    fi
else
    echo "SKIP: DLC-loader patch (no patched eboot at $dlc_eboot; set EOH_DLC_EBOOT)"
fi
exit $status
