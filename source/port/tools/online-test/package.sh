#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The closed online test's zip (D:\EoH recomp\online-test-owner-guide.md, step 1): the normal player package
# (packaging/windows/package_eoh.sh: no game files) plus server.txt and the online sheet.
# First: EOH_VERSION=online-test-N bash build.sh --test   (the version names the build in every report zip)
# Then:  bash tools/online-test/package.sh OUT_DIR [TESTER_SHEET.md] [SERVER:31313]
# (SERVER goes into server.txt, which the launcher's Play Online reads; without it the player has to fill it in.)
set -euo pipefail
cd -- "$(dirname -- "$0")/../.."
out=${1:?usage: package.sh OUT_DIR [TESTER_SHEET.md]}
sheet=${2:-}
server=${3:-SERVER-ADDRESS-HERE:31313}
version=$(grep -aoE 'online-test-[0-9]+|v[0-9]+\.[0-9]+\.[0-9]+-beta\.[0-9]+' "out/Eyes of Heaven.exe" | head -1 || true)
[[ -n $version ]] || { echo 'Build with EOH_VERSION=online-test-N or vX.Y.Z-beta.N first (bash build.sh --test).' >&2; exit 1; }
# FSR 4's model is not in git (tools/fetch_fsr4_assets.sh downloads it): reuse the main checkout's copy.
if [[ ! -d fsr4_shaders && -d /c/eoh-pc/repo/port/fsr4_shaders ]]; then
    cp -r /c/eoh-pc/repo/port/fsr4_shaders .
fi
bash packaging/windows/package_eoh.sh
name=eoh-$version
stage=out/stage-online/$name
rm -rf -- out/stage-online
mkdir -p "$stage"
cp -r out/stage-eoh/eyes-of-heaven-windows/. "$stage/"
printf '%s\r\n' "$server" > "$stage/server.txt"
if [[ -n $sheet ]]; then
    awk '{sub(/\r$/,""); printf "%s\r\n", $0}' "$sheet" > "$stage/ONLINE PLAY - read me first.txt"
fi
forbidden=$(find "$stage" \( -iname eboot.bin -o -iname sce_module -o -iname sce_sys -o -iname user \
    -o -iname '*.log' -o -iname online.ini -o -iname spartanport.ini -o -iname '*.sprx' -o -iname '*.pkg' \) -print)
[[ -z $forbidden ]] || { echo "Package holds files that must not ship: $forbidden" >&2; exit 1; }
mkdir -p "$out"
rm -f "$out/$name.zip"
python -I packaging/windows/make_zip.py "$stage" "$out/$name.zip"
du -h "$out/$name.zip"
