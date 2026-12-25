#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Builds dist/eyes-of-heaven-windows/ (and the .zip): "Eyes of Heaven.exe" (packaging/windows/eoh_launcher.c),
# bin/Eyes of Heaven Game.exe (the build's spartanport-probe.exe) and every MSYS2 CLANG64 DLL it loads, NVIDIA DLSS (Streamline DLLs from
# STREAMLINE_BIN), AMD FSR 4's model (fsr4_shaders, tools/fetch_fsr4_assets.sh), README.txt and the
# licences. No Python, no Git Bash, no game files.
# server.txt: the online server the launcher's Play Online signs in to. Without an argument it is the first one of
# gpu/netshim/spartanport_server_keys.h. Beta 6 went out without this file and nobody could play online (2026-12-25).
# Usage, after `bash build.sh`: package_eoh.sh [SERVER:PORT]. The player's data (user/: saves, settings, caches, logs) is kept when the
# folder is refreshed.
set -euo pipefail
cd -- "$(dirname -- "$0")/../.."
source ./msys2-env.sh
[[ -f out/spartanport-probe.exe && -f "out/Eyes of Heaven.exe" ]] || { echo 'Build first: bash build.sh' >&2; exit 1; }

keys=$(tr -d '\r' < gpu/netshim/spartanport_server_keys.h)
server=${1:-$(sed -nE 's/^ *\{"([^"]+)", ([0-9]+), ".*/\1:\2/p' <<< "$keys" | head -1)}
[[ $server =~ ^[A-Za-z0-9.-]+(:[0-9]+)?$ ]] || { echo "package_eoh.sh: no online server for server.txt ('$server')." >&2; exit 1; }
# A public server whose key the game doesn't know is signed in to unencrypted, without a word: never by accident.
known=
case ${server%:*} in
SERVER-ADDRESS-HERE | localhost | 127.* | 10.* | 192.168.* | 172.1[6-9].* | 172.2[0-9].* | 172.3[01].*) ;;
*)
    port=31313; [[ $server != *:* ]] || port=${server##*:}
    known=$(grep -F "{\"${server%:*}\", $port, \"" <<< "$keys" | cut -d'"' -f4 || true)
    if [[ -z $known && ${EOH_PLAIN_SIGNIN:-} != 1 ]]; then
        echo "package_eoh.sh: $server has no line in gpu/netshim/spartanport_server_keys.h (tools/server/make-keys.sh prints it)." >&2
        echo "Players would sign in unencrypted. If that is meant: EOH_PLAIN_SIGNIN=1" >&2
        exit 1
    fi ;;
esac

name=eyes-of-heaven-windows
dest=out/stage-eoh/$name
rm -rf -- out/stage-eoh
mkdir -p "$dest/bin"
llvm-strip -o "$dest/Eyes of Heaven.exe" "out/Eyes of Heaven.exe"
llvm-strip --strip-debug -o "$dest/bin/Eyes of Heaven Game.exe" out/spartanport-probe.exe
ldd "$dest/bin/Eyes of Heaven Game.exe" | awk '/\/clang64\/bin\// {print $3}' | sort -u | while read -r dll; do
    cp -u "$dll" "$dest/bin/"
done
if [[ -n $known ]] && ! grep -qaF -- "$known" "$dest/bin/Eyes of Heaven Game.exe"; then # built before the line was added
    echo "package_eoh.sh: the built game doesn't know the key of $server. Build it again first." >&2; exit 1
fi
printf '%s\r\n' "$server" > "$dest/server.txt"
cp LICENSE "$dest/"
cp packaging/windows/README-EoH.txt "$dest/README.txt"
# How RecompLauncher sets the game up and starts it (its docs/DEVELOPERS.md); it reads only the file in the release.
cp packaging/windows/recomplauncher.json "$dest/"
# An empty mods folder with its how-to (eoh_mods_install in src/probe.c reads it).
mkdir -p "$dest/mods"
cp packaging/windows/README-mods.txt "$dest/mods/README.txt"
# NVIDIA DLSS (Streamline) and AMD FSR 4's open model ship with the port (owner's decision,
# 2026-11-17; notices in README.txt and licenses\). A package without them would quietly lose two
# anti-aliasing choices, so their absence stops the build.
streamline=${STREAMLINE_BIN:-/c/eoh-pc/deps/streamline/bin/x64}
dlss_files=(sl.interposer.dll sl.common.dll sl.dlss.dll nvngx_dlss.dll NvLowLatencyVk.dll)
for f in "${dlss_files[@]}" nvngx_dlss.license.txt reflex.license.txt; do
    [[ -f $streamline/$f ]] || { echo "Missing $streamline/$f: get the Streamline SDK (set STREAMLINE_BIN)." >&2; exit 1; }
done
for f in "${dlss_files[@]}"; do cp "$streamline/$f" "$dest/bin/"; done
[[ -f fsr4_shaders/LICENSE-FSR4-v07.txt ]] || { echo 'Missing fsr4_shaders: run bash tools/fetch_fsr4_assets.sh' >&2; exit 1; }
# The fixed and faster passes (one removes a data race) that vk_fsr4.cpp prefers.
[[ $(find fsr4_shaders/opt -name '*.spv' 2>/dev/null | wc -l) -ge 24 ]] ||
    { echo 'Missing fsr4_shaders/opt: run bash tools/fsr4_optimize.sh' >&2; exit 1; }
cp -r fsr4_shaders "$dest/"
# The shader list (which shaders and pipelines to prepare on the first start; no game code), beside the game program.
# A list this build would refuse makes every player build shaders while fighting: stop here instead.
[[ -f shaders/CUSA04909.spm ]] || { echo 'Missing shaders/CUSA04909.spm (gpu/tools/shader_manifest.cpp builds it)' >&2; exit 1; }
ninja -C out/gpu shader-manifest >/dev/null
out/gpu/shader-manifest.exe info shaders/CUSA04909.spm
mkdir -p "$dest/bin/shaders"
cp shaders/CUSA04909.spm "$dest/bin/shaders/"
mkdir -p "$dest/licenses"
cp "$streamline/nvngx_dlss.license.txt" "$streamline/reflex.license.txt" "$dest/licenses/"
cp gpu/third_party/streamline/LICENSE.txt "$dest/licenses/streamline.txt"
cp gpu/third_party/fsr-vulkan/LICENSE.txt "$dest/licenses/fidelityfx-fsr.txt"
cp gpu/shadps4/video_core/host_shaders/smaa/LICENSE.txt "$dest/licenses/smaa.txt"
cp third_party/LibAtrac9/LICENSE "$dest/licenses/libatrac9.txt"
cp gpu/third_party/imgui/LICENSE.txt "$dest/licenses/imgui.txt"
cp gpu/third_party/g7221/COPYING "$dest/licenses/g7221.txt"
cp gpu/third_party/fonts/LICENSE-DejaVu.txt "$dest/licenses/dejavu-fonts.txt"
# Which MSYS2 package, version and licence each DLL in bin comes from. Their source archives are a
# separate release download: bash packaging/windows/third_party_sources.sh BIN LIST --fetch DIR.
bash packaging/windows/third_party_sources.sh "$dest/bin" "$dest/licenses/msys2-packages.txt"
# Nothing of the game and nothing a player made may ship: stop when one is found.
forbidden=$(find "$dest" \( -iname eboot.bin -o -iname sce_module -o -iname sce_sys -o -iname user -o -iname recompdata \
    -o -iname '*.log' -o -iname spartanport.ini -o -iname 'boot*.bin' -o -iname content.bin \
    -o -iname '*.py' -o -iname '*.sprx' -o -iname '*.prx' -o -iname '*.pkg' -o -iname '*.trp' \) -print)
if [[ -n $forbidden ]]; then
    echo "Package holds files that must not ship:" >&2
    echo "$forbidden" >&2
    exit 1
fi
mkdir -p dist
rm -f "dist/$name.zip"
# Python's zipfile, not PowerShell's Compress-Archive: that one stores folder\file with backslashes.
python -I packaging/windows/make_zip.py "out/stage-eoh/$name" "dist/$name.zip" server.txt
# Refresh dist/$name for testing, keeping user/ (only while nothing runs from it).
play=dist/$name
running=$(powershell -NoProfile -Command \
    "@(Get-Process | Where-Object { \$_.Path -like '$(cygpath -w "$PWD/$play")\\*' }).Count" | tr -d '\r')
if [[ ${running:-0} != 0 ]]; then
    echo "dist/$name is in use ($running processes): not refreshed; the zip is ready." >&2
else
    mkdir -p "$play"
    find "$play" -mindepth 1 -maxdepth 1 ! -name user -exec rm -rf {} +
    cp -r "$dest/." "$play/"
fi
du -sh "$dest" "dist/$name.zip"
