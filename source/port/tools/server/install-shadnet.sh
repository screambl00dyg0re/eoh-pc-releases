#!/bin/bash
# tools/server/install-shadnet.sh: runs ON the rented Linux server (Ubuntu 24.04, x86-64, sudo),
# started by tools/server/deploy.sh, which first copies these files to ~/eoh-server-files/:
#   shadnet-linux64.tar.gz   shadNet with our patch (build-shadnet-linux.sh makes it; never shadNet's own build)
#   shadnet.cfg worlds.cfg scoreboards.cfg clientversions.cfg
#   server.key server.crt    for encrypted sign-in (make-keys.sh); moved to /opt/shadnet/tls
# --prepare: only the packages, the swap file and Qt, which the build needs. Nothing is started.
# Installs Qt 6.11.3 (6.10 has CVE-2026-110944, web requests that eat the memory; Ubuntu 24.04 ships 6.4)
# with aqtinstall as shadNet's own CI does, puts shadNet in /opt/shadnet under its own user, runs it as a systemd service that
# restarts by itself, and opens TCP 31313, 31315, 31317, 31318 and UDP 31314 in Ubuntu's firewall (Oracle's
# Ubuntu images end the INPUT chain with a REJECT, so ACCEPT lines go above it).
# Safe to run again: it updates the program and settings and keeps the account database.
set -euo pipefail
QT_VERSION=6.11.3
QT_DIR=/opt/Qt/$QT_VERSION/gcc_64
FILES=$HOME/eoh-server-files
say() { echo "== $*"; }

say "packages"
sudo cloud-init status --wait >/dev/null 2>&1 || true   # a new machine finishes its first-boot setup first
sudo DEBIAN_FRONTEND=noninteractive apt-get -o DPkg::Lock::Timeout=600 update -q
sudo DEBIAN_FRONTEND=noninteractive apt-get -o DPkg::Lock::Timeout=600 install -y -q python3-venv iptables-persistent \
    libglib2.0-0t64 libgssapi-krb5-2 libdbus-1-3 zlib1g libssl3t64 >/dev/null

if [ ! -e /swapfile ]; then   # 1 GB of memory: a little swap for the Qt download and unpacking
  say "1 GB swap file"
  sudo fallocate -l 1G /swapfile && sudo chmod 600 /swapfile && sudo mkswap /swapfile >/dev/null
  sudo swapon /swapfile && echo '/swapfile none swap sw 0 0' | sudo tee -a /etc/fstab >/dev/null
fi

if [ ! -e "$QT_DIR/lib/libQt6HttpServer.so.6" ]; then
  say "Qt $QT_VERSION (aqtinstall; a few minutes)"
  sudo python3 -m venv /opt/aqt-venv
  sudo /opt/aqt-venv/bin/pip install -q aqtinstall
  sudo /opt/aqt-venv/bin/aqt install-qt linux desktop "$QT_VERSION" linux_gcc_64 \
       -m qthttpserver qtwebsockets --outputdir /opt/Qt >/dev/null
fi

[ "${1:-}" != --prepare ] || { say "prepared"; exit 0; }

say "shadNet in /opt/shadnet"
id shadnet >/dev/null 2>&1 || sudo useradd --system --home /opt/shadnet --shell /usr/sbin/nologin shadnet
sudo mkdir -p /opt/shadnet
tmp=$(mktemp -d); tar -xzf "$FILES/shadnet-linux64.tar.gz" -C "$tmp"
online=$(sudo ss -tnH state established '( sport = :31313 or sport = :31317 )' | wc -l)
[ "$online" = 0 ] || [ -n "${EOH_FORCE:-}" ] || { echo "$online connections: players are online. Later, or EOH_FORCE=1."; exit 1; }
sudo systemctl stop shadnet 2>/dev/null || true
if [ -f /opt/shadnet/db/shadnet.db ]; then   # the accounts and the program before this update, the last five
  sudo mkdir -p -m 700 /opt/shadnet-backups
  sudo tar -czf "/opt/shadnet-backups/$(date +%Y%m%d-%H%M%S).tar.gz" -C /opt/shadnet shadnet shadnet.cfg db \
    -C /etc/systemd/system shadnet.service   # it names the Qt that program needs
  sudo ls -1t /opt/shadnet-backups/*.tar.gz | tail -n +6 | sudo xargs -r rm --
fi
sudo install -m 755 "$tmp/shadnet" /opt/shadnet/shadnet; rm -rf "$tmp"
for f in shadnet.cfg worlds.cfg scoreboards.cfg clientversions.cfg; do
  sudo install -m 644 "$FILES/$f" "/opt/shadnet/$f"
done
if [ -f "$FILES/server.key" ]; then
  sudo mkdir -p -m 700 /opt/shadnet/tls
  sudo install -m 600 "$FILES/server.key" "$FILES/server.crt" /opt/shadnet/tls/
  rm -f "$FILES/server.key"
fi
sudo chown -R shadnet:shadnet /opt/shadnet
sudo chmod 700 /opt/shadnet   # the accounts: for shadNet only, not for the relay or anything else here

say "libraries the program needs"
missing=$(LD_LIBRARY_PATH=$QT_DIR/lib ldd /opt/shadnet/shadnet | grep 'not found' || true)
[ -z "$missing" ] || { echo "MISSING LIBRARIES:"; echo "$missing"; exit 1; }

say "service"
sudo tee /etc/systemd/system/shadnet.service >/dev/null <<EOF
[Unit]
Description=shadNet server for Eyes of Heaven online play
After=network-online.target
Wants=network-online.target

[Service]
User=shadnet
WorkingDirectory=/opt/shadnet
Environment=LD_LIBRARY_PATH=$QT_DIR/lib
Environment=QT_PLUGIN_PATH=$QT_DIR/plugins
ExecStart=/opt/shadnet/shadnet
Restart=always
RestartSec=5
# If the program is ever broken into: it can write only its own folder, and gain nothing.
NoNewPrivileges=true
ProtectSystem=strict
ReadWritePaths=/opt/shadnet
ProtectHome=true
PrivateTmp=true
PrivateDevices=true
ProtectKernelTunables=true
ProtectKernelModules=true
ProtectControlGroups=true
RestrictSUIDSGID=true
RestrictNamespaces=true
LockPersonality=true
UMask=0077
CapabilityBoundingSet=
MemoryMax=600M
TasksMax=1000
LimitNOFILE=8192

[Install]
WantedBy=multi-user.target
EOF
sudo systemctl daemon-reload
sudo systemctl enable --now shadnet

say "Ubuntu firewall: TCP 31313, 31315, 31317, 31318 and UDP 31314"
open_port() {  # $1 tcp|udp, $2 port: ACCEPT above the image's REJECT, once
  sudo iptables -C INPUT -p "$1" --dport "$2" -j ACCEPT 2>/dev/null && return
  local reject
  reject=$(sudo iptables -L INPUT --line-numbers -n | awk '$2=="REJECT"{print $1; exit}')
  if [ -n "$reject" ]; then sudo iptables -I INPUT "$reject" -p "$1" --dport "$2" -j ACCEPT
  else sudo iptables -A INPUT -p "$1" --dport "$2" -j ACCEPT; fi
}
for p in 31313 31315 31317 31318; do open_port tcp $p; done; open_port udp 31314
# Before those: floods from one address are dropped here, before the program sees them. A player's game sends one
# address message in some seconds and opens a few connections; a home with several players stays far below.
sudo iptables -N EOH-LIMITS 2>/dev/null || sudo iptables -F EOH-LIMITS
sudo iptables -C INPUT -j EOH-LIMITS 2>/dev/null || sudo iptables -I INPUT 1 -j EOH-LIMITS
sudo iptables -A EOH-LIMITS -i lo -j RETURN
sudo iptables -A EOH-LIMITS -p udp --dport 31314 -m hashlimit --hashlimit-name eoh-udp --hashlimit-mode srcip \
     --hashlimit-above 30/second --hashlimit-burst 120 -j DROP
sudo iptables -A EOH-LIMITS -p tcp -m multiport --dports 31313,31315,31317,31318 --syn -m hashlimit --hashlimit-name eoh-tcp \
     --hashlimit-mode srcip --hashlimit-above 10/second --hashlimit-burst 60 -j DROP
for p in 31315 31318; do
  sudo iptables -A EOH-LIMITS -p tcp --dport $p --syn -m connlimit --connlimit-above 48 --connlimit-mask 32 -j DROP
done
# Everything else is closed, also for a program that opens a new port (a trial server on 31413-31415 for example).
# IPv6 has only SSH: the servers listen on IPv4.
for table in iptables ip6tables; do
  icmp=icmp; [ $table = iptables ] || icmp=ipv6-icmp
  sudo $table -N EOH-CLOSED 2>/dev/null || sudo $table -F EOH-CLOSED
  sudo $table -A EOH-CLOSED -i lo -j RETURN
  sudo $table -A EOH-CLOSED -m conntrack --ctstate ESTABLISHED,RELATED -j RETURN
  sudo $table -A EOH-CLOSED -p $icmp -j RETURN
  sudo $table -A EOH-CLOSED -p tcp --dport 22 -j RETURN
  if [ $table = iptables ]; then
    sudo $table -A EOH-CLOSED -p tcp -m multiport --dports 31313,31315,31317,31318 -j RETURN
    sudo $table -A EOH-CLOSED -p udp -m multiport --dports 31314,31316 -j RETURN
  fi
  sudo $table -A EOH-CLOSED -j DROP
  sudo $table -C INPUT -j EOH-CLOSED 2>/dev/null || sudo $table -I INPUT 1 -j EOH-CLOSED
done
sudo netfilter-persistent save >/dev/null

say "SSH: keys only"
printf 'PasswordAuthentication no\nKbdInteractiveAuthentication no\nPermitRootLogin prohibit-password\nX11Forwarding no\n' |
  sudo tee /etc/ssh/sshd_config.d/10-eoh.conf >/dev/null
sudo sshd -t && sudo systemctl reload ssh

sleep 3
say "check"
systemctl is-active shadnet
sudo ss -tulpn | grep -E ':3131[34578] ' || { echo "shadNet is not listening:"; sudo journalctl -u shadnet -n 30 --no-pager; exit 1; }
sudo tail -n 5 /opt/shadnet/shadnet.log 2>/dev/null || true
say "done"
