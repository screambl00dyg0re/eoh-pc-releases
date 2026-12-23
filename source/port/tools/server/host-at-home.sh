#!/bin/bash
# tools/server/host-at-home.sh on|off|status: the shadNet server on this PC, open to the internet for a test day
# (closed online test, 2026-12-14; the steps that passed inet-run6). Start it from Git Bash.
#   on:  server listens on all addresses (shadnet.cfg Host=0.0.0.0, the old file kept), firewall rules for it
#        (Windows asks once for admin rights: click Yes), Mullvad excludes it if Mullvad is installed, the server
#        starts, and the router opens TCP 31313/31315 and UDP 31314 for HOURS (default 8) with PCP (portmap.cpp).
#        Prints the address for testers' server.txt.
#   off: server stopped, shadnet.cfg back to this PC only, firewall rules and the Mullvad exclusion removed.
#        The router entries end by themselves (some routers refuse to delete PCP entries).
# Settings: SHADNET_DIR (default D:\eoh-online-server\shadnet), HOURS.
set -u
here=$(cd "$(dirname "$0")" && pwd)
port=$(cd "$here/../.." && pwd)
S=${SHADNET_DIR:-/d/eoh-online-server/shadnet}
M="/c/Program Files/Mullvad VPN/resources/mullvad.exe"
SRV_W=$(cygpath -w "$S/shadnet.exe")
pm=$port/out/portmap.exe
fw() {   # add | remove, elevated (one Windows "Yes")
  local log; log=$(cygpath -w "$port/out/host-at-home-fw.log"); rm -f "$port/out/host-at-home-fw.log"
  powershell -NoProfile -Command "Start-Process powershell -Verb RunAs -Wait -WindowStyle Hidden -ArgumentList '-NoProfile -ExecutionPolicy Bypass -File \"$(cygpath -w "$here/firewall.ps1")\" -Mode $1 -Server \"$SRV_W\" -Log \"$log\"'"
  cat "$port/out/host-at-home-fw.log" 2>/dev/null || echo "firewall: no result (was the Windows prompt accepted?)"
}
case ${1:-} in
on)
  [ -f "$S/shadnet.exe" ] || { echo "no server at $S"; exit 1; }
  [ -f "$S/shadnet.cfg.before-home" ] || cp "$S/shadnet.cfg" "$S/shadnet.cfg.before-home"
  sed -i 's/^Host=.*$/Host=0.0.0.0\r/' "$S/shadnet.cfg"; grep '^Host=' "$S/shadnet.cfg"
  fw add
  [ -x "$M" ] && timeout 15 "$M" split-tunnel app add "$SRV_W" && echo "Mullvad: server excluded from the VPN"
  taskkill //IM shadnet.exe //F >/dev/null 2>&1
  powershell -NoProfile -Command "Start-Process -FilePath '$SRV_W' -WorkingDirectory '$(cygpath -w "$S")' -WindowStyle Minimized"
  sleep 3; tasklist //FI "IMAGENAME eq shadnet.exe" | grep -qi shadnet && echo "server running" || echo "SERVER DID NOT START"
  if [ ! -f "$pm" ]; then
    PATH="/c/msys64/clang64/bin:$PATH" clang++ -std=c++20 -O1 -I"$port/gpu/shadps4" -I"$port/gpu/shim" -o "$pm" \
      "$here/portmap.cpp" "$port/gpu/shadps4/core/net/port_map.cpp" -lws2_32 -liphlpapi || exit 1
  fi
  "$pm" $(( ${HOURS:-8} * 3600 )) || echo "router: not every port opened as asked (see above)"
  ip=$(curl -s -m 10 https://api.ipify.org)
  echo "Testers' server.txt: ${ip:-<your public address>}:31313"
  ;;
off)
  taskkill //IM shadnet.exe //F >/dev/null 2>&1 && echo "server stopped"
  [ -f "$S/shadnet.cfg.before-home" ] && mv -f "$S/shadnet.cfg.before-home" "$S/shadnet.cfg"; grep '^Host=' "$S/shadnet.cfg"
  fw remove
  [ -x "$M" ] && timeout 15 "$M" split-tunnel app remove "$SRV_W" && echo "Mullvad: exclusion removed"
  ;;
status)
  grep '^Host=' "$S/shadnet.cfg"; tasklist //FI "IMAGENAME eq shadnet.exe" | grep -i shadnet || echo "server not running"
  powershell -NoProfile -Command "@(Get-NetFirewallRule -DisplayName 'EoH online server*' -ErrorAction SilentlyContinue).Count" | sed 's/^/firewall rules: /'
  ;;
*) echo "usage: host-at-home.sh on|off|status"; exit 2 ;;
esac
