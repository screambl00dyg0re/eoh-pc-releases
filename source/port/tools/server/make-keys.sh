#!/bin/bash
# tools/server/make-keys.sh HOST [FOLDER]: makes the two keys for encrypted sign-in, once, on the owner's PC, and prints
# the line for gpu/netshim/spartanport_server_keys.h (public halves only). Never makes new ones over old ones.
#   server.key/.crt  in use; deploy.sh puts them on the server
#   spare.key/.crt   stays here, never on the server. Lost or stolen server.key: rename spare to server and deploy;
#                    every copy of the game accepts it already. Then make a new spare for the next release.
# Lose both and every released game is locked out of the server: keep a copy of the folder somewhere else too.
set -euo pipefail
HOST=${1:?usage: make-keys.sh HOST [FOLDER]}
DIR=${2:-/d/EoH server keys}
export MSYS2_ARG_CONV_EXCL='/CN='
umask 077
mkdir -p "$DIR"; cd "$DIR"
hash_of() { openssl x509 -in "$1" -noout -pubkey | openssl pkey -pubin -outform DER | openssl dgst -sha256 -r | cut -c1-64; }
for name in server spare; do
  if [ ! -f $name.key ]; then
    openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 -out $name.key
  fi
  if [ ! -f $name.crt ]; then
    # The date does not matter to the game, which knows the key itself.
    openssl req -new -x509 -key $name.key -sha256 -days 7300 -subj "/CN=eoh-online" -out $name.crt
  fi
done
in_use=$(hash_of server.crt); spare=$(hash_of spare.crt)
[ ${#in_use} = 64 ] && [ ${#spare} = 64 ] || { echo "make-keys.sh: a certificate in $DIR can't be read"; exit 1; }
echo "    {\"$HOST\", 31313, \"31317:31318:$in_use,$spare\"},"
