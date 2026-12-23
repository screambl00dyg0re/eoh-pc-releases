#!/bin/bash
# press.sh BUTTON [hold_seconds] [after_seconds]: holds BUTTON(s) (space-separated in quotes), releases, waits.
P=/c/eoh-pc/work/drive/pad.txt
echo "$1" > $P; timeout ${2:-0.3} tail -f /dev/null; : > $P; timeout ${3:-1} tail -f /dev/null; exit 0
