#!/usr/bin/env bash
# Every page of the settings menu, in one sitting, drawn by the graphics card as in the game: no picture may be left
# without a place (kPictureSlots, spartanport_overlay.cpp). Before 2026-12-25 there were 200 places: the mouse on
# Controls showed other pictures and the whole menu fell apart while scrolling.
# test_menu_pictures.sh overlay-preview.exe FOLDER [PLACES, to see it fail with fewer]. Without a Vulkan card (a build server) only the menu's input runs: SKIP.
# No `timeout` here: MSYS2's drops the exported settings.
set -uo pipefail
exe=$1 dir=$2; mkdir -p "$dir"; rm -f "$dir"/*.txt "$dir"/*.bad "$dir"/*.ini*
[[ -n ${3:-} ]] && export SPARTAN_PREVIEW_SLOTS=$3
export SPARTAN_PREVIEW_EOH=1 SPARTAN_PREVIEW_VULKAN=1 SPARTAN_KEY_LAYOUT=mouse SPARTAN_PREVIEW_PAGE=13 SPARTAN_PREVIEW_FRIENDS=1 # from Friends, 15 pages in all
down() { local i; for ((i = 0; i < $1; i++)); do printf 'Down '; done; }
# The six tabs (Graphics row by row, for its examples), Controls > Button mapping and > Mouse to their ends, then every
# page behind a row of Extras.
rows="Down Escape E E $(down 14)E $(down 6)E E "
deep="Q Q $(down 1)Return $(down 14)Escape Up Return $(down 20)Escape E E "
behind=""; for ((r = 0; r < 8; r++)); do behind+="Return Down Down Escape Down "; done
tour() { # name, xbox, language, size
    SPARTAN_PREVIEW_PAD=0 SPARTAN_PREVIEW_XBOX=$2 SPARTAN_PREVIEW_LANG=$3 SPARTAN_PREVIEW_HELD=1 SPARTAN_PREVIEW_MODS="$dir" SPARTAN_CONFIG="$dir/$1.ini" \
        SPARTAN_PREVIEW_INPUT="$rows $deep Q Q pad:dpdown pad:dpup Down E E $behind" \
        "$exe" "$dir/$1.bmp" menu $4 > "$dir/$1.txt" 2>&1
    local code=$? line used places errors
    [[ $code == 3 ]] && return
    line=$(tr -d '\r' < "$dir/$1.txt" | grep 'pictures in use'); read -r used places errors < <(sed -E 's/.*, ([0-9]+) pictures in use, ([0-9]+) places, ([0-9]+) errors/\1 \2 \3/' <<< "$line")
    local pages; pages=$(grep -aoE 'open 1 page [0-9]+' "$dir/$1.txt" | sort -u | wc -l)
    if [[ $code != 0 || $pages != 15 || ${errors:-1} != 0 ]] || ((used * 2 > places)); then echo "FAIL menu pictures, $1 (exit $code, $pages of 15 pages): ${line:-no result}" > "$dir/$1.bad"; fi
}
tour en 0 en "1280 720" &
tour xbox 1 de "2560 1440" &
tour ru 0 ru "3840 2160" &
wait
if ls "$dir"/*.bad > /dev/null 2>&1; then cat "$dir"/*.bad; exit 1; fi
if grep -q 'no Vulkan 1.3' "$dir"/*.txt; then echo 'SKIP: menu pictures (no Vulkan graphics card here)'; exit 0; fi
echo "PASS: menu pictures ($(grep -ohE '[0-9]+ pictures in use, [0-9]+ places' "$dir"/*.txt | sort -rn | head -1))"
