#!/bin/bash
# tools/server/build-shadnet-linux.sh: runs ON the rented Linux server (Ubuntu 24.04, x86-64) after
# install-shadnet.sh --prepare has put Qt there. Builds shadNet release a53dad5 with our patch
# shadnet-eoh.patch (players behind one home router get each other's home-network address, as RPCN
# does; a player's address can only be set by that player and asked for by the players in the room;
# packets that crashed the server; limits per address, src/abuse_limits.h), attacks the result as a
# trial on other ports (trial-server.sh), and only when it withstands that writes
# ~/eoh-server-files/shadnet-linux64.tar.gz, which install-shadnet.sh then installs.
# One build job only: the server has 1 GB of memory (plus 1 GB swap). Takes a while (protobuf).
set -euo pipefail
QT_DIR=/opt/Qt/6.11.3/gcc_64
FILES=$HOME/eoh-server-files
SRC=$HOME/shadnet-new   # its own folder: the build remembers the Qt it was made with
REV=a53dad5
say() { echo "== $*"; }

say "build tools"
sudo DEBIAN_FRONTEND=noninteractive apt-get -o DPkg::Lock::Timeout=600 install -y -q \
    build-essential cmake ninja-build git libgl-dev >/dev/null

if [ ! -d "$SRC/.git" ]; then
  say "shadNet source"
  git clone -q https://github.com/shadps4-emu/shadNet "$SRC"
fi
cd "$SRC"
git fetch -q origin || true
git checkout -q -f "$REV"
git clean -q -f src
git submodule update -q --init --recursive
git apply "$FILES/shadnet-eoh.patch"

say "configure"
cmake -G Ninja -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$QT_DIR" \
      -DCMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE=OFF >build-configure.log 2>&1 \
  || { tail -30 build-configure.log; exit 1; }

say "build (one job; protobuf takes the longest)"
nice -n 19 ninja -C build -j1 shadnet >build.log 2>&1 || { tail -40 build.log; exit 1; }

say "trial on ports 31413-31415 (the live server is not touched)"
bash "$FILES/trial-server.sh" "$SRC/build/shadnet"

say "package"
tmp=$(mktemp -d); cp build/shadnet "$tmp/shadnet"; strip "$tmp/shadnet"
tar -czf "$FILES/shadnet-linux64.tar.gz" -C "$tmp" shadnet; rm -rf "$tmp"
ls -l "$FILES/shadnet-linux64.tar.gz"
say "done"
