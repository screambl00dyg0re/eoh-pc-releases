#!/bin/bash
# tools/server/deploy.sh IP [KEY]: installs or updates the shadNet server on a rented Linux server
# (Ubuntu 24.04: DigitalOcean logs in as "root", the default; Oracle as "ubuntu": EOH_SERVER_USER=ubuntu.
# Guides: D:\EoH recomp\digitalocean-server-guide.md, oracle-server-signup-guide.md)
# and checks from this PC that its three ports answer.
#   IP    the server's public address
#   KEY   its SSH key (default C:\Users\<you>\.ssh\eoh-server.key)
# Settings come from the local test server (D:\eoh-online-server\shadnet) with these changes for a
# public server: Host=0.0.0.0, statistics page off. The admin side stays on the server's own
# 127.0.0.1. build-shadnet-linux.sh builds shadNet on the server with shadnet-eoh.patch and attacks it as a
# trial; only that program is ever installed. shadNet's own build never goes live, not even for the first hour.
set -euo pipefail
IP=${1:?usage: deploy.sh IP [KEY]}
KEY=${2:-$HOME/.ssh/eoh-server.key}
WHO=${EOH_SERVER_USER:-root}
LOCAL=/d/eoh-online-server/shadnet
here=$(cd "$(dirname "$0")" && pwd)
stage=$(cd "$here/../.." && pwd)/out/server
SSH=(ssh -i "$KEY" -o StrictHostKeyChecking=accept-new -o ConnectTimeout=15 "$WHO@$IP")

[ -f "$KEY" ] || { echo "deploy.sh: no key file $KEY"; exit 2; }
mkdir -p "$stage/files"
for f in worlds.cfg scoreboards.cfg clientversions.cfg; do cp "$LOCAL/$f" "$stage/files/$f"; done
sed -e 's/^Host=.*/Host=0.0.0.0/' -e 's/^StatsEnabled=.*/StatsEnabled=false/' \
    "$LOCAL/shadnet.cfg" | tr -d '\r' > "$stage/files/shadnet.cfg"
grep -E '^(Host|StatsEnabled|AdminApiHost|Matching2Enabled)=' "$stage/files/shadnet.cfg"

echo "== copying to $IP"
timeout 60 "${SSH[@]}" 'mkdir -p ~/eoh-server-files'
timeout 300 scp -i "$KEY" -o ConnectTimeout=15 "$stage/files/"*.cfg "$here/install-shadnet.sh" \
    "$here/build-shadnet-linux.sh" "$here/shadnet-eoh.patch" "$here/trial-server.sh" "$here/test-server-safety.py" "$WHO@$IP:eoh-server-files/"
echo "== packages and Qt (several minutes the first time)"
timeout 1500 "${SSH[@]}" 'bash ~/eoh-server-files/install-shadnet.sh --prepare'
# Our patch needs shadNet built on the server: about an hour the first time
# on a 1 GB server, a few minutes after that. Then the patched program is installed.
echo "== building shadNet with our patch"
timeout 5400 "${SSH[@]}" 'bash ~/eoh-server-files/build-shadnet-linux.sh && bash ~/eoh-server-files/install-shadnet.sh'

echo "== the relay (players whose routers block each other)"
bash "$here/deploy-relay.sh" "$IP" "$KEY"

echo "== from this PC"
for p in 31313 31315; do
  if timeout 10 bash -c "exec 3<>/dev/tcp/$IP/$p" 2>/dev/null; then echo "TCP $p: open"; else echo "TCP $p: NO ANSWER"; fi
done
echo "UDP 31314 is checked by a game copy (it gets its outside address back from the server)."
