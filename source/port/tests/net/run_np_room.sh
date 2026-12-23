#!/usr/bin/env bash
# spartanport: runs the two-copy room test (test_np_room.cpp) against a shadNet server that is
# already running (default 127.0.0.1:31313; set SPARTAN_ONLINE_SERVER for another).
#   bash tests/net/run_np_room.sh [work dir]
# Host on UDP 3658, joiner on 3659. Each copy keeps its account file in the work dir, so a second
# run signs in again instead of creating new accounts. Exit 0 when both copies print PASS.
set -uo pipefail
cd -- "$(dirname -- "$0")/../.."
source ./msys2-env.sh >/dev/null
ninja -C out/gpu np-room-test >/dev/null || exit 1
exe=$PWD/out/gpu/np-room-test.exe
work=${1:-$PWD/out/np-room-test}
mkdir -p "$work/host" "$work/join"

# Started directly (no timeout wrapper: MSYS2's timeout.exe drops variables set in Git Bash).
(cd "$work/host" && SPARTAN_P2P_PORT=3658 "$exe" host . > out.txt 2>&1) &
host_pid=$!
sleep 3
(cd "$work/join" && SPARTAN_P2P_PORT=3659 "$exe" join . > out.txt 2>&1) &
join_pid=$!

# Watchdog: the test's own waits add up to about 2 minutes at most.
(sleep 150; taskkill //F //IM np-room-test.exe >/dev/null 2>&1) &
watchdog=$!
wait $host_pid; host_rc=$?
wait $join_pid; join_rc=$?
kill $watchdog 2>/dev/null

for side in host join; do
    echo "== $side"
    grep -E "^(ok|FAIL|PASS)|peer|SPARTAN_P2P_PORT|game traffic" "$work/$side/out.txt"
done
if [[ $host_rc -eq 0 && $join_rc -eq 0 ]]; then
    echo "PASS: two-copy room test"
    exit 0
fi
echo "FAIL: two-copy room test (host $host_rc, join $join_rc; logs in $work)"
exit 1
