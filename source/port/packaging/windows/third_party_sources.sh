#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Names the MSYS2 package behind every DLL in a package's bin folder (package, version, source
# package, licence), and with --fetch downloads those packages' source archives from MSYS2.
# Many of these DLLs are GPL or LGPL (FFmpeg is built with x264 and x265), and those licences ask
# whoever passes the DLLs on to offer their source too. The release publishes the fetched folder
# as the "third-party sources" download (see README-EoH.txt, Licences).
#
#   bash packaging/windows/third_party_sources.sh BIN_DIR LIST_FILE [--fetch SOURCE_DIR]
#   bash packaging/windows/third_party_sources.sh --from LIST_FILE --fetch SOURCE_DIR
#
# --from takes a list made earlier: tools/publish_release.sh uses the one inside the finished player zip,
# so the sources are those of the DLLs GitHub built with, whatever is installed here.
# DLLs that are not MSYS2's (NVIDIA's, ours) are skipped. Needs the MSYS2 install the build used
# (MSYS2_ROOT, default C:\msys64): the list must match the DLLs that were really copied.
set -euo pipefail
[[ $# == 2 || ($# == 4 && ${3:-} == --fetch) ]] ||
    { echo "Usage: $0 BIN_DIR LIST_FILE [--fetch SOURCE_DIR] | --from LIST_FILE --fetch SOURCE_DIR" >&2; exit 2; }
bin=$1 list=$2 fetch=${4:-}
mirror=https://repo.msys2.org/mingw/sources
rows=()
if [[ $bin == --from ]]; then
    [[ -n $fetch ]] || { echo "--from needs --fetch SOURCE_DIR" >&2; exit 2; }
    while read -r p ver base lic; do rows+=("$p|$ver|$base|$lic"); done \
        < <(tr -d '\r' <"$list" | awk 'table && NF {print} /^Package +Version/ {table = 1}')
    (( ${#rows[@]} )) || { echo "No packages in $list" >&2; exit 1; }
else
msys=${MSYS2_ROOT:-/c/msys64}
# Inside an MSYS2 shell, that MSYS2 (as in msys2-env.sh): GitHub's is not at C:\msys64.
if [[ -z ${MSYS2_ROOT:-} && -x /clang64/bin/clang.exe ]]; then msys=""; fi
pacman=$msys/usr/bin/pacman.exe
db=$msys/var/lib/pacman/local

owned=()
for dll in "$bin"/*.dll; do
    f=${dll##*/}
    [[ -f $msys/clang64/bin/$f ]] && owned+=("/clang64/bin/$f")
done
(( ${#owned[@]} )) || { echo "No MSYS2 DLLs in $bin" >&2; exit 1; }
mapfile -t pkgs < <("$pacman" -Qqo "${owned[@]}" | sort -u)

# One pacman call for all (one call per package took 85 s on the owner's PC).
while IFS='|' read -r p ver lic; do
    base=$(awk '/^%BASE%$/ {getline; print; exit}' "$db/$p-$ver/desc")
    rows+=("$p|$ver|$base|$lic")
done < <("$pacman" -Qi "${pkgs[@]}" | awk -F' *: ' '
    /^Name /     {n = $2}
    /^Version /  {v = $2}
    /^Licenses / {l = $2; gsub(/spdx:/, "", l); print n "|" v "|" l}')

{
    echo "MSYS2 (CLANG64) packages behind the DLLs in bin, $(date -u +%Y-%m-%d)."
    echo "Source of each: $mirror/<source package>-<version>.src.tar.zst"
    echo "(also in this release's \"third-party sources\" download)."
    echo
    printf '%-44s %-30s %-28s %s\n' Package Version 'Source package' Licence
    for r in "${rows[@]}"; do
        IFS='|' read -r p ver base lic <<<"$r"
        printf '%-44s %-30s %-28s %s\n' "$p" "$ver" "$base" "$lic"
    done
} >"$list"
echo "$list: ${#rows[@]} packages for ${#owned[@]} DLLs"
fi

[[ -n $fetch ]] || exit 0
mkdir -p "$fetch"
# Only the licences that ask for the source (GPL, LGPL, MPL): 36 archives, ~140 MB on 2026-12-10.
# THIRD_PARTY_ALL=1 takes every package (739 MB, mostly LLVM's whole source twice for libc++ and
# OpenMP). One source archive can serve several packages.
mapfile -t archives < <(for r in "${rows[@]}"; do
    IFS='|' read -r _ ver base lic <<<"$r"
    # x264 is GPL-2.0-or-later, but MSYS2 labels it "custom" (it is also sold under a commercial
    # licence). The other "custom" ones (bzip2, fontconfig, gsm, libpng, libvorbis) are permissive.
    [[ ${THIRD_PARTY_ALL:-0} == 1 || $lic =~ GPL|MPL || $base == mingw-w64-x264 ]] &&
        echo "$base-$ver.src.tar.zst"
done | sort -u)
for a in "${archives[@]}"; do
    if [[ -s $fetch/$a ]]; then continue; fi
    echo "Fetching $a"
    curl -fsSL --retry 3 --connect-timeout 20 -o "$fetch/$a.part" "$mirror/$a"
    mv "$fetch/$a.part" "$fetch/$a"
done
(( ${#archives[@]} )) || { echo "No GPL, LGPL or MPL package in $list: is it the right list?" >&2; exit 1; }
cp "$list" "$fetch/msys2-packages.txt"
(cd "$fetch" && sha256sum -- *.src.tar.zst >SHA256SUMS.txt)
echo "$fetch: ${#archives[@]} source archives, $(du -sh "$fetch" | cut -f1)"
