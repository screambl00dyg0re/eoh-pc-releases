#!/bin/bash
# tools/server/trial-pc.sh PROGRAM FOLDER [--tls | --serve]: the same attacks as trial-server.sh, on the owner's PC and
# before the rented server sees the program. Everything stays on 127.0.0.2, so nothing is reachable from outside and
# Windows asks nothing. PROGRAM is shadnet.exe built with MSYS2's Qt 6 from a53dad5 plus shadnet-eoh.patch, with
# AbuseLimits::Own and ::Private changed so that 127.x counts like any other address (that copy only).
# FOLDER: a new one. Two at once: another PORT (default 31413) for each. --serve: only starts it, for the game;
# plain on PORT, encrypted on PORT + 4 (web: + 5).
set -euo pipefail
PROGRAM=$1; T=$2; MODE=${3:-}; PORT=${PORT:-31413}
here=$(cd "$(dirname "$0")" && pwd); LOCAL=/d/eoh-online-server/shadnet
mkdir -p "$T"; [ ! -e "$T/db" ] || { echo "$T was used before; give a new folder"; exit 2; }
mkdir "$T/tls"
cp "$PROGRAM" "$T/shadnet-trial-$PORT.exe"; cp $LOCAL/worlds.cfg $LOCAL/scoreboards.cfg "$T/"
sed -e "s/^Host=.*/Host=127.0.0.2/" -e "s/^UnsecuredPort=.*/UnsecuredPort=$PORT/" -e "s/^MatchingUdpPort=.*/MatchingUdpPort=$((PORT+1))/" \
    -e "s/^WebApiPort=.*/WebApiPort=$((PORT+2))/" -e 's/^AdminApiEnabled=.*/AdminApiEnabled=false/' -e 's/^StatsEnabled=.*/StatsEnabled=false/' \
    -e 's/^ClientVersionRulesFile=.*/ClientVersionRulesFile=/' -e '/^Tls/d' $LOCAL/shadnet.cfg | tr -d '\r' > "$T/shadnet.cfg"
printf 'TlsPort=%d\nTlsWebApiPort=%d\n' $((PORT+4)) $((PORT+5)) >> "$T/shadnet.cfg"
MSYS2_ARG_CONV_EXCL=/CN= openssl req -new -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -days 2 -subj /CN=trial \
    -keyout "$T/tls/server.key" -out "$T/tls/server.crt" 2>/dev/null
export PATH=/c/msys64/clang64/bin:$PATH QT_PLUGIN_PATH='C:\msys64\clang64\share\qt6\plugins'
(cd "$T"; exec ./shadnet-trial-$PORT.exe > console.log 2>&1) &
server=$!
trap 'kill $server 2>/dev/null || true' EXIT
sleep 2
grep -E "listen|ncrypted|CRIT" "$T/shadnet.log" || true
if [ "$MODE" = --serve ]; then wait $server; exit; fi
python "$here/test-server-safety.py" "$PORT" $((PORT+1)) "$(cygpath -m "$T/shadnet.log")" 127.0.0.2 127.0.0.3 $MODE
