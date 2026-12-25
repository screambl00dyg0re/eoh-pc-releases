#!/usr/bin/env bash
# The settings menu follows the player's own controller buttons (Controls > Button mapping), and never locks him out.
# test_menu_buttons.sh overlay-preview.exe FOLDER: starts on Controls, first row ("Button mapping", page 6 when it opens).
set -uo pipefail
exe=$1 dir=$2; mkdir -p "$dir"
export SPARTAN_PREVIEW_EOH=1 SPARTAN_PREVIEW_PAD=1 SPARTAN_PREVIEW_PAGE=3 SPARTAN_PREVIEW_ROW=0
check() { # name, map, presses, "page/row/open" after each of them
    SPARTAN_PREVIEW_PADMAP=$2 SPARTAN_PREVIEW_INPUT=$3 "$exe" "$dir/$1.bmp" menu 1280 720 > "$dir/$1.txt" 2>&1
    local got; got=$(tr -d '\r' < "$dir/$1.txt" | sed -n 's/^pad:[^ ]* *open \([01]\) page \([0-9]*\) row \([0-9]*\) .*/\2\/\3\/\1/p' | tr '\n' ' ')
    [[ "$got" == "$4 " ]] || { echo "FAIL menu buttons, $1: '$got' instead of '$4 '" > "$dir/$1.bad"; }
}
rm -f "$dir"/*.bad
check standard ""                            "pad:a pad:b"                                        "6/0/1 3/0/1" &
check swapped  "cross=b,circle=a"            "pad:b pad:a"                                        "6/0/1 3/0/1" &
check shoulder "cross=leftshoulder,l1=a"     "pad:leftshoulder pad:b pad:a"                       "6/0/1 3/0/1 2/0/1" &
check trigger  "cross=lefttrigger,l2=a"      "pad:a pad:lefttrigger pad:b"                        "3/0/1 6/0/1 3/0/1" &
check dpad     "up=dpdown,down=dpup"         "pad:dpup pad:dpdown"                                "3/1/1 3/0/1" &
check no_yes   "cross=None"                  "pad:a pad:b"                                        "6/0/1 3/0/1" &
check no_back  "circle=None"                 "pad:a pad:b"                                        "6/0/1 3/0/1" &
check stick    "cross=rightstick,r3=a"       "pad:a pad:b"                                        "6/0/1 3/0/1" &
check both     "circle=a"                    "pad:a pad:b"                                        "6/0/1 3/0/1" &
wait
if cat "$dir"/*.bad 2>/dev/null; then exit 1; fi
echo "Menu buttons test: PASS"
