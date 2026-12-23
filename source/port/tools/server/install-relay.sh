#!/bin/bash
# tools/server/install-relay.sh: run ON the server (deploy-relay.sh copies it there with eoh-relay.cpp).
# Builds the relay (tools/relay/eoh-relay.cpp) with the server's own compiler, puts it in /opt/eoh-relay,
# runs it as a systemd service that restarts by itself, and opens UDP 31316 in Ubuntu's firewall.
# The relay carries a match only for two players whose routers block each other (notes:
# D:\EoH recomp\relay-2026-12-17.md). It needs no settings.
set -euo pipefail
FILES=$HOME/eoh-server-files
say() { echo "== $*"; }

say "building the relay"
command -v g++ >/dev/null || sudo DEBIAN_FRONTEND=noninteractive apt-get -o DPkg::Lock::Timeout=600 install -y -q g++
g++ -O2 -std=c++17 -Wall -o "$FILES/eoh-relay" "$FILES/eoh-relay.cpp"

say "installing"
id eohrelay >/dev/null 2>&1 || sudo useradd --system --no-create-home --shell /usr/sbin/nologin eohrelay
sudo mkdir -p /opt/eoh-relay
sudo systemctl stop eoh-relay 2>/dev/null || true
sudo install -m 755 "$FILES/eoh-relay" /opt/eoh-relay/eoh-relay

say "service"
sudo tee /etc/systemd/system/eoh-relay.service >/dev/null <<EOF
[Unit]
Description=Eyes of Heaven relay (players whose routers block each other)
After=network-online.target
Wants=network-online.target

[Service]
User=eohrelay
ExecStart=/opt/eoh-relay/eoh-relay --port 31316 --stats 300
Restart=always
RestartSec=5
NoNewPrivileges=true
ProtectSystem=strict
ProtectHome=true
PrivateTmp=true
# If it is ever broken into: it sees no accounts and can do nothing but pass packets.
InaccessiblePaths=-/opt/shadnet -/opt/shadnet-backups -/opt/Qt
PrivateDevices=true
ProtectKernelTunables=true
ProtectKernelModules=true
ProtectKernelLogs=true
ProtectControlGroups=true
ProtectClock=true
ProtectHostname=true
ProtectProc=invisible
RestrictAddressFamilies=AF_INET AF_INET6
RestrictNamespaces=true
RestrictRealtime=true
RestrictSUIDSGID=true
LockPersonality=true
MemoryDenyWriteExecute=true
SystemCallFilter=@system-service
SystemCallErrorNumber=EPERM
CapabilityBoundingSet=
MemoryMax=200M
TasksMax=16

[Install]
WantedBy=multi-user.target
EOF
sudo systemctl daemon-reload
sudo systemctl enable --now eoh-relay

say "Ubuntu firewall: UDP 31316"
if ! sudo iptables -C INPUT -p udp --dport 31316 -j ACCEPT 2>/dev/null; then
  reject=$(sudo iptables -L INPUT --line-numbers -n | awk '$2=="REJECT"{print $1; exit}')
  if [ -n "$reject" ]; then sudo iptables -I INPUT "$reject" -p udp --dport 31316 -j ACCEPT
  else sudo iptables -A INPUT -p udp --dport 31316 -j ACCEPT; fi
  command -v netfilter-persistent >/dev/null && sudo netfilter-persistent save >/dev/null
fi

sleep 2
say "check"
systemctl is-active eoh-relay
sudo ss -ulpn | grep -E ':31316 ' || { echo "the relay is not listening:"; sudo journalctl -u eoh-relay -n 30 --no-pager; exit 1; }
sudo journalctl -u eoh-relay -n 3 --no-pager
say "done"
