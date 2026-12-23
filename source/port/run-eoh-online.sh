#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Starts Eyes of Heaven in online mode (Phase 2 tests: two copies on one PC, or one per PC on a LAN).
#
#   bash run-eoh-online.sh A        first copy  (player EoH-PlayerA, UDP port 3658)
#   bash run-eoh-online.sh B        second copy (player EoH-PlayerB, UDP port 3659)
#   bash run-eoh-online.sh C|D      third / fourth copy (UDP ports 3660 / 3661), for four-player Doubles tests;
#                                   their first start copies A's saves when A has a folder (no first-visit tips)
#
# A shadNet server must be running (SPARTAN_ONLINE_SERVER, default 127.0.0.1:31313; on a LAN give
# the server PC's address, e.g. 192.168.1.20:31313). Each copy has its own folders:
# out/eoh-online-<A|B> (prepared game, log last-run.txt) and out/eoh-online-<A|B>-user (saves,
# shader cache, the account file online.ini). On the first start, saves and caches are copied in
# from EOH_ONLINE_SAVES_FROM (default: the normal play folder out/eoh-user) so both copies have the
# same unlocks. Without SPARTAN_ONLINE=1 the game never goes online (run-eoh.sh).
#
# Testing distance on one PC: options right after A|B hold back or drop this copy's game packets.
# Give both copies the same; the round trip is then twice the delay, e.g.
#   bash run-eoh-online.sh A --delay 75 --jitter 15
#   bash run-eoh-online.sh B --delay 75 --jitter 15
# (--loss PERCENT drops packets; --full-wait brings back the game's own waiting rule, to compare; --rollback guesses late buttons and replays wrong guesses (input delay from the ping: one way + 10 ms, at least 1 frame; --input-delay FRAMES fixes it; --60fps plays at 60 FPS, both players must use it); --net-log info|debug logs the network and PSN libraries in detail.) The log's start says "Online: simulated network ON: ..." or
# "... off", so check it before playing. Use these options, not SPARTAN_NET_SIM_* variables set
# outside: once msys2-env.sh is on PATH, `bash` is MSYS2's, which does not get Git Bash's exported
# variables, and the 2026-12-02 delay test ran with no delay because of that.
set -euo pipefail
cd -- "$(dirname -- "$0")"
instance=${1:-}
case $instance in
A) port=3658 ;;
B) port=3659 ;;
C) port=3660 ;;
D) port=3661 ;;
*) echo "Usage: bash run-eoh-online.sh A|B|C|D [GAME_DIR] [extra probe options...]" >&2; exit 1 ;;
esac
shift
while [[ $# -gt 0 ]]; do
    case $1 in
    --delay) export SPARTAN_NET_SIM_DELAY_MS=${2:?--delay needs milliseconds}; shift 2 ;;
    --jitter) export SPARTAN_NET_SIM_JITTER_MS=${2:?--jitter needs milliseconds}; shift 2 ;;
    --loss) export SPARTAN_NET_SIM_LOSS_PERCENT=${2:?--loss needs a percentage}; shift 2 ;;
    --full-wait) export SPARTAN_NET_FULL_WAIT=1; shift ;;
    --rollback) export SPARTAN_NET_ROLLBACK=1; shift ;;
    --input-delay) export SPARTAN_NET_DELAY=${2:?--input-delay needs frames}; shift 2 ;;
    --60fps) export SPARTAN_EOH_FRAME_INTERVAL=1; shift ;;
    --net-log) export SPARTAN_NET_LOG=${2:?--net-log needs info or debug}; shift 2 ;;
    *) break ;;
    esac
done

out=out/eoh-online-$instance
user=out/eoh-online-$instance-user
from=${EOH_ONLINE_SAVES_FROM:-out/eoh-user}
if [[ $instance == [CD] && -z ${EOH_ONLINE_SAVES_FROM:-} && -d out/eoh-online-A-user/savedata ]]; then from=out/eoh-online-A-user; fi
if [[ ! -d $user ]]; then
    mkdir -p "$user"
    for item in savedata trophy trophies.dat shader cache; do
        if [[ -e $from/$item ]]; then cp -r -- "$from/$item" "$user/"; fi
    done
    echo "Online copy $instance: new folder $PWD/$user (saves copied from $from)"
fi

export SPARTAN_ONLINE=1
export SPARTAN_ONLINE_NAME=${SPARTAN_ONLINE_NAME:-EoH-Player$instance}
export SPARTAN_P2P_PORT=${SPARTAN_P2P_PORT:-$port}
export SPARTAN_ONLINE_UPNP=${SPARTAN_ONLINE_UPNP:-0} # LAN tests: no router port opening
export EOH_OUT_DIR=$out EOH_USER_DIR=$user
echo "Online copy $instance: player $SPARTAN_ONLINE_NAME, server ${SPARTAN_ONLINE_SERVER:-127.0.0.1:31313}, UDP port $SPARTAN_P2P_PORT"
if [[ -n ${SPARTAN_NET_SIM_DELAY_MS:-}${SPARTAN_NET_SIM_JITTER_MS:-}${SPARTAN_NET_SIM_LOSS_PERCENT:-} ]]; then
    echo "Online copy $instance: simulated network ${SPARTAN_NET_SIM_DELAY_MS:-0} ms delay each way, ${SPARTAN_NET_SIM_JITTER_MS:-0} ms jitter, ${SPARTAN_NET_SIM_LOSS_PERCENT:-0}% loss"
fi
exec bash run-eoh.sh "$@"
