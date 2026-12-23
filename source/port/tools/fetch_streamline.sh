#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Downloads NVIDIA Streamline 2.14.16 (MIT; DLSS itself under NVIDIA's licence) from NVIDIA's own
# GitHub release and keeps only the files the port ships (package_eoh.sh), each checked against
# the SHA-256 of the copy tested on the owner's PC. For release builds (.github/workflows).
#   bash tools/fetch_streamline.sh DEST    (then STREAMLINE_BIN=DEST)
set -euo pipefail
dest=${1:?usage: fetch_streamline.sh DEST}
url=https://github.com/NVIDIA-RTX/Streamline/releases/download/v2.14.16/streamline-sdk-v2.14.16.zip
declare -A want=(
    [sl.interposer.dll]=b1d7395aebd7b9722841d64dcf7433680020b6a8e421f851c16d5ba0c2182edf
    [sl.common.dll]=38eea3b4209afc455636ea372b5933d65fcc13becec6c84d101dcfc4d8648f75
    [sl.dlss.dll]=18871eea87c90345da97d8109faa81ea7d5840e8d99b51b55b0e46cfa177f84e
    [nvngx_dlss.dll]=d00b5b0ab29c3ca101b70c3a5ecb3a01b7ef33766a3383a28a18623083e6123e
    [NvLowLatencyVk.dll]=2a77dc3e1c724b7eea5755be0ae7423752e79a2459fae72181a9f00e3507e5d6
    [nvngx_dlss.license.txt]=3027f23ca5a46dd9cb8183fbd522983a86f64d7daac5982912bf9f214671f294
    [reflex.license.txt]=ebf83c07fb3b2939908c3795d887afde3161c89a28ba391724efc784ce1bdabe
)
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
curl -fsSL --retry 3 -o "$work/sdk.zip" "$url"
mkdir -p "$dest" "$work/x"
unzip -q "$work/sdk.zip" -d "$work/x"
for f in "${!want[@]}"; do
    src=$(find "$work/x" -path '*bin/x64/*' -name "$f" -not -path '*development*' | head -1)
    [[ -n $src ]] || { echo "Streamline: $f not in the SDK zip" >&2; exit 1; }
    got=$(sha256sum "$src" | cut -d' ' -f1)
    [[ $got == "${want[$f]}" ]] || { echo "Streamline: $f has SHA-256 $got, expected ${want[$f]}" >&2; exit 1; }
    cp "$src" "$dest/$f"
done
echo "Streamline: ${#want[@]} files checked into $dest"
