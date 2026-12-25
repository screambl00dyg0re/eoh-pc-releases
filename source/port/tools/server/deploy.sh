#!/bin/bash
# tools/server/deploy.sh IP [KEY]: installs or updates the shadNet server on a rented Linux server
# (Ubuntu 24.04: DigitalOcean logs in as "root", the default; Oracle as "ubuntu": EOH_SERVER_USER=ubuntu.
# Guides: D:\EoH recomp\digitalocean-server-guide.md, oracle-server-signup-guide.md)
# and checks from this PC that its ports answer, the encrypted ones with our key.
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

TLS=${EOH_TLS_KEYS:-/d/EoH server keys}   # made once by make-keys.sh

[ -f "$KEY" ] || { echo "deploy.sh: no key file $KEY"; exit 2; }
# Never without: games that know the key sign in only encrypted, so they would all be locked out.
[ -f "$TLS/server.key" ] || { echo "deploy.sh: no $TLS/server.key; run make-keys.sh $IP once"; exit 2; }
public_key() { openssl x509 -noout -pubkey; }
# A key and a certificate of different pairs (only one of the two spare files renamed) would lock everyone out too.
half=$(openssl pkey -in "$TLS/server.key" -pubout 2>/dev/null || true)
[ -n "$half" ] && [ "$half" = "$(public_key < "$TLS/server.crt" 2>/dev/null)" ] || {
  echo "deploy.sh: $TLS/server.key and server.crt don't belong together. Nothing was changed."; exit 2; }
KEYS_IN_GAME=$here/../../gpu/netshim/spartanport_server_keys.h
if grep -qF "{\"$IP\"" "$KEYS_IN_GAME"; then
  hash=$(public_key < "$TLS/server.crt" | openssl pkey -pubin -outform DER | openssl dgst -sha256 -r | cut -c1-64)
  [ ${#hash} = 64 ] && grep -F "{\"$IP\"" "$KEYS_IN_GAME" | grep -qF "$hash" || {
    echo "deploy.sh: the game doesn't know the key in $TLS (spartanport_server_keys.h). Every player would be locked out."; exit 2; }
fi
mkdir -p "$stage/files"
for f in worlds.cfg scoreboards.cfg clientversions.cfg; do cp "$LOCAL/$f" "$stage/files/$f"; done
sed -e 's/^Host=.*/Host=0.0.0.0/' -e 's/^StatsEnabled=.*/StatsEnabled=false/' \
    -e '/^Tls/d' "$LOCAL/shadnet.cfg" | tr -d '\r' > "$stage/files/shadnet.cfg"
printf 'TlsPort=31317\nTlsWebApiPort=31318\n' >> "$stage/files/shadnet.cfg"
grep -E '^(Host|StatsEnabled|AdminApiHost|Matching2Enabled|Tls.*)=' "$stage/files/shadnet.cfg"

echo "== copying to $IP"
timeout 60 "${SSH[@]}" 'mkdir -p ~/eoh-server-files'
timeout 300 scp -i "$KEY" -o ConnectTimeout=15 "$stage/files/"*.cfg "$here/install-shadnet.sh" \
    "$here/build-shadnet-linux.sh" "$here/shadnet-eoh.patch" "$here/trial-server.sh" "$here/test-server-safety.py" "$WHO@$IP:eoh-server-files/"
echo "== packages and Qt (several minutes the first time)"
timeout 1500 "${SSH[@]}" 'bash ~/eoh-server-files/install-shadnet.sh --prepare'
# Our patch needs shadNet built on the server: about an hour the first time
# on a 1 GB server, a few minutes after that. Then the patched program is installed.
echo "== building shadNet with our patch"
timeout 5400 "${SSH[@]}" 'bash ~/eoh-server-files/build-shadnet-linux.sh'
# The key only now, and readable only for that login: a failed build leaves none behind.
timeout 60 "${SSH[@]}" 'umask 077; cat > ~/eoh-server-files/server.key' < "$TLS/server.key"
timeout 60 "${SSH[@]}" 'cat > ~/eoh-server-files/server.crt' < "$TLS/server.crt"
timeout 600 "${SSH[@]}" 'bash ~/eoh-server-files/install-shadnet.sh || { rm -f ~/eoh-server-files/server.key; exit 1; }'

echo "== the relay (players whose routers block each other)"
bash "$here/deploy-relay.sh" "$IP" "$KEY"

echo "== from this PC"
bad=0
for p in 31317 31318; do
  if [ "$(timeout 15 openssl s_client -connect "$IP:$p" -tls1_3 </dev/null 2>/dev/null | public_key 2>/dev/null)" = \
       "$(public_key < "$TLS/server.crt")" ]; then echo "TCP $p: encrypted, with our key"
  else echo "TCP $p: NOT ANSWERING WITH OUR KEY. Don't release a game that needs it"; bad=1; fi
done
for p in 31313 31315; do
  if timeout 10 bash -c "exec 3<>/dev/tcp/$IP/$p" 2>/dev/null; then echo "TCP $p: open"; else echo "TCP $p: NO ANSWER"; fi
done
echo "UDP 31314 is checked by a game copy (it gets its outside address back from the server)."
exit $bad
