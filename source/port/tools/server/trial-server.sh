#!/bin/bash
# tools/server/trial-server.sh PROGRAM: runs ON the server. Starts PROGRAM (a built shadnet) as a trial on ports
# 31413/31414/31415 (encrypted: 31417/31418, with a throwaway key) with an empty database, next to the live one, and
# attacks it with test-server-safety.py: once plain, once encrypted.
# --old after PROGRAM: only shows which holes are open. --keep: leaves the trial running (stop: --stop).
set -euo pipefail
T=/var/tmp/shadnet-trial
stop() { pkill -KILL -f "^$T/shadnet" 2>/dev/null || true; }
if [ "$1" = --stop ]; then stop; rm -rf "$T"; exit 0; fi
PROGRAM=$1
start() {
stop; sleep 1; rm -rf "$T"; mkdir -p "$T/tls"
install -m 755 "$PROGRAM" "$T/shadnet"
S=/opt/shadnet; [ -f $S/shadnet.cfg ] || S=$HOME/eoh-server-files   # before the first install
cp $S/worlds.cfg $S/scoreboards.cfg "$T/"
sed -e 's/^UnsecuredPort=.*/UnsecuredPort=31413/' -e 's/^MatchingUdpPort=.*/MatchingUdpPort=31414/' \
    -e 's/^WebApiPort=.*/WebApiPort=31415/' -e 's/^AdminApiEnabled=.*/AdminApiEnabled=false/' \
    -e 's/^ClientVersionRulesFile=.*/ClientVersionRulesFile=/' -e '/^Tls/d' $S/shadnet.cfg > "$T/shadnet.cfg"
printf 'TlsPort=31417\nTlsWebApiPort=31418\n' >> "$T/shadnet.cfg"
openssl req -new -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -days 2 -subj /CN=trial \
    -keyout "$T/tls/server.key" -out "$T/tls/server.crt" 2>/dev/null
id shadnet >/dev/null 2>&1 || useradd --system --home /opt/shadnet --shell /usr/sbin/nologin shadnet
chown -R shadnet:shadnet "$T"
QT=${EOH_QT:-/opt/Qt/6.11.3/gcc_64}
(cd "$T"; LD_LIBRARY_PATH=$QT/lib QT_PLUGIN_PATH=$QT/plugins setsid nohup systemd-run --quiet --scope -p MemoryMax=300M nice -n 10 \
    setpriv --reuid shadnet --regid shadnet --clear-groups "$T/shadnet" >"$T/console.log" 2>&1 &)
sleep 3
}
ips=($(ip -4 -o addr show scope global | awk '{split($4,a,"/"); print a[1]}'))
status=0
modes=(plain --tls); [ "${2:-}" != --old ] || modes=(--old)
for mode in "${modes[@]}"; do   # a new start each time: the first round uses up the limits
  start
  echo "== $mode"
  timeout 120 python3 "$(dirname "$0")/test-server-safety.py" 31413 31414 "$T/shadnet.log" "${ips[0]}" "${ips[-1]}" ${mode#plain} || status=$?
  grep -E "CRIT|FATAL" "$T/shadnet.log" | head -5 || true
done
[ "${2:-}" = --keep ] || { stop; rm -rf "$T"; }
exit $status
