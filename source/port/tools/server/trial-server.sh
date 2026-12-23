#!/bin/bash
# tools/server/trial-server.sh PROGRAM: runs ON the server. Starts PROGRAM (a built shadnet) as a trial on ports
# 31413/31414/31415 with an empty database, next to the live one, and attacks it with test-server-safety.py.
# --old after PROGRAM: only shows which holes are open. --keep: leaves the trial running (stop: --stop).
set -euo pipefail
T=/var/tmp/shadnet-trial
stop() { pkill -KILL -f "^$T/shadnet" 2>/dev/null || true; }
if [ "$1" = --stop ]; then stop; rm -rf "$T"; exit 0; fi
stop; sleep 1; rm -rf "$T"; mkdir -p "$T"
install -m 755 "$1" "$T/shadnet"
S=/opt/shadnet; [ -f $S/shadnet.cfg ] || S=$HOME/eoh-server-files   # before the first install
cp $S/worlds.cfg $S/scoreboards.cfg "$T/"
sed -e 's/^UnsecuredPort=.*/UnsecuredPort=31413/' -e 's/^MatchingUdpPort=.*/MatchingUdpPort=31414/' \
    -e 's/^WebApiPort=.*/WebApiPort=31415/' -e 's/^AdminApiEnabled=.*/AdminApiEnabled=false/' \
    -e 's/^ClientVersionRulesFile=.*/ClientVersionRulesFile=/' $S/shadnet.cfg > "$T/shadnet.cfg"
id shadnet >/dev/null 2>&1 || useradd --system --home /opt/shadnet --shell /usr/sbin/nologin shadnet
chown -R shadnet:shadnet "$T"
QT=${EOH_QT:-/opt/Qt/6.11.3/gcc_64}
(cd "$T"; LD_LIBRARY_PATH=$QT/lib QT_PLUGIN_PATH=$QT/plugins setsid nohup systemd-run --quiet --scope -p MemoryMax=300M nice -n 10 \
    setpriv --reuid shadnet --regid shadnet --clear-groups "$T/shadnet" >"$T/console.log" 2>&1 &)
sleep 3
ips=($(ip -4 -o addr show scope global | awk '{split($4,a,"/"); print a[1]}'))
status=0
timeout 90 python3 "$(dirname "$0")/test-server-safety.py" 31413 31414 "$T/shadnet.log" "${ips[0]}" "${ips[-1]}" ${2:+$([ "$2" = --old ] && echo --old)} || status=$?
grep -E "CRIT|FATAL" "$T/shadnet.log" | head -5 || true
[ "${2:-}" = --keep ] || { stop; rm -rf "$T"; }
exit $status
