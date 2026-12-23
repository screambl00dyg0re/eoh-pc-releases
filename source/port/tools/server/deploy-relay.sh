#!/bin/bash
# tools/server/deploy-relay.sh IP [KEY]: installs or updates the relay on the online server (same host as
# shadNet, UDP 31316). Copies tools/relay/eoh-relay.cpp and install-relay.sh, builds and starts it there.
# deploy.sh runs this too after installing shadNet.
#   IP    the server's public address      KEY   its SSH key (default C:\Users\<you>\.ssh\eoh-server.key)
set -euo pipefail
IP=${1:?usage: deploy-relay.sh IP [KEY]}
KEY=${2:-$HOME/.ssh/eoh-server.key}
WHO=${EOH_SERVER_USER:-root}
here=$(cd "$(dirname "$0")" && pwd)
SSH=(ssh -i "$KEY" -o StrictHostKeyChecking=accept-new -o ConnectTimeout=15 "$WHO@$IP")
[ -f "$KEY" ] || { echo "deploy-relay.sh: no key file $KEY"; exit 2; }
echo "== copying the relay to $IP"
timeout 60 "${SSH[@]}" 'mkdir -p ~/eoh-server-files'
timeout 120 scp -i "$KEY" -o ConnectTimeout=15 "$here/../relay/eoh-relay.cpp" "$here/install-relay.sh" \
    "$WHO@$IP:eoh-server-files/"
echo "== building and starting it"
timeout 600 "${SSH[@]}" 'bash ~/eoh-server-files/install-relay.sh'
echo "== UDP 31316 is checked by a game copy (relay tests: tools/online-test/run.sh --relay --server $IP:31313)"
