#!/bin/bash
# tools/online-test/run.sh RUN [options]: one online test of two copies on this PC, start to verdict in one command.
# Both copies start together; an autopilot inside each game (SPARTAN_AUTOPILOT, src/probe.c pilot_frame) goes
# title -> online menu -> room (A hosts, B joins) -> fighters -> matches, pressing each button the frame its screen is
# up. This script only watches two small status files, then closes both copies, compares the matches
# (roundcmp.py / drawcmp.py) and prints one VERDICT line. Nothing waits on a person.
# Options:
#   --a 30|60 --b 30|60       frame-rate setting of copy A / B (default 60 60); --c, --d the same for copies C / D
#   --players 2|4             2 (default): copies A and B; 4: copies A, B, C and D in one Doubles (2v2) room, A hosts,
#                             B, C, D join in turn, each human one fighter; every copy's matches compared with A's
#   --doubles                 a Doubles room with 2 players (the game's computer partners fight beside them)
#   --look                    capture every copy's screen at each room step (finding the menu path)
#   --matches N               matches (default 2)
#   --between rematch|leave   after each match: Rematch, or "Return to Online Menu" and a new room (default rematch)
#   --fight S                 short fights: every fighter cut to 1% health (and held there) at fight second S (default 20; 0 = full)
#   --net harsh|normal|clean  harsh (default): 40 ms + 15 jitter + 1% loss, forced rewinds and stand-stills;
#                             normal: 40 ms + 15 jitter; clean: no simulated network;
#                             DELAY:JITTER, such as 75:15: that many ms each way
#   --limit S                 time limit for the whole run (default 900). Not a verdict on the game: the test players only mash
#                             buttons, so a fight may run to its full in-game timer. While the fight still moves, the run
#                             gets up to 5 more minutes for each match; a fight that stands still for 60 s is a hang
#   --a-probe PATH            copy A runs this copy of spartanport-probe.exe (with its DLLs), e.g. one a VPN
#                             excludes by path (the internet match through Mullvad, 2026-12-14)
#   --b-probe PATH            the same for copy B (e.g. a released version against a new build)
#   --a-env "V=X ..." --b-env "V=X ..."   extra settings for copy A / B (e.g. SPARTAN_NET_TEST_VERSION=1,
#                             SPARTAN_EOH_ONLINE_60_ONLY=1)
#   --server ADDR             all copies sign in to this shadNet server (e.g. 161.35.189.165:31313, the
#                             DigitalOcean one) instead of the local one
#   --apart                   same-version matching: copy B says it has beta 6's online version (SPARTAN_NET_TEST_VERSION=2),
#                             so it signs in with another matching ID; A hosts, B tries Quick Match. PASS when B's
#                             search finds no room, neither copy reaches character select, and (local server) the
#                             server put them in different room pools
#   --invite                  invitations: B waits at the online menu; A hosts, picks "Invite a Friend": the invite
#                             list opens and answers itself after 4 s with EoH-PlayerB (SPARTAN_NET_TEST_INVITE_TO;
#                             typed when not listed); B's Join/Decline box opens and answers Join after 6 s
#                             (SPARTAN_NET_TEST_ACCEPT_INVITES=1), and B's game must join A's room by itself; then the
#                             usual match(es). Pictures: A's list (screen-3-A), B's box (B's first screen). PASS when the list
#                             and the box were shown, the invitation was sent and accepted and the matches are identical
#   --invite-from-main        as --invite, but B waits at the main menu (its box comes up there) instead of the
#                             online menu; the game's own invitation task must take B into network mode and the room
#   --friends                 A and B send each other a friend request at sign-in (SPARTAN_NET_TEST_FRIEND): they
#                             should become friends ("[friend new]" in both logs), and A's invite list shows B as one
#   --relay                   copy B drops every direct packet to and from the other copy, like a router that blocks
#                             them (SPARTAN_NET_TEST_NO_DIRECT=1), so the relay must carry the match. With the local
#                             server this script starts out/relay/eoh-relay.exe on 127.0.0.1:31316 (no firewall
#                             prompt) and stops it at the end; with --server the relay on that host is used.
#                             PASS also needs both copies' logs to show packets that came through the relay
#   --reject                  the server turns copy B away at sign-in (online version 99, refused by the local server's
#                             clientversions.cfg rule "deny regex -N99$"): B presses OK on the game's start-up boxes,
#                             picks Network and captures the screen: the game's own "offline" box and our "out of
#                             date" message. PASS when B was refused, the game's online check ran and no faults
#   --taken / --wrong-password / --no-server   as --reject, with another reason online is off for B: a new player
#                             whose name is already taken (B is a fresh EoH-PlayerA), a sign-in the server refuses
#                             (EoH-PlayerA with a wrong password), or no server at the address (127.0.0.1:31399).
#                             PASS when B's log has that "Online play is off" message (local server only)
#   --blocked                 copy B drops every direct packet (as --relay) but no relay answers: the two can't connect.
#                             Screens 4, 14 and 29 s after B's Quick Match search ends, then 30 s later. PASS when both
#                             copies told their player "Couldn't connect to ..." with a reason (local server only)
#   --server-drop S           S seconds into the fight this script stops the local shadNet server and starts it again
#                             10 s later; screens 3 s after the stop and when "Back online" comes. PASS when both copies
#                             said "Lost the online server" and then "Back online", with no faults (local server only)
#   --refuse                  the room must be refused: both copies stop after joining, wait until a copy refuses
#                             (the A side by default; B too with --refuse-both), capture the screen with its notice,
#                             then wait for the game's lost-connection screen. PASS when both reach it.
#   --trouble WHO:KIND:...    a bad connection on copy WHO (A or B; with --players 4, quit only, A-D) in the first fight (SPARTAN_NET_TEST_TROUBLE, probe.c):
#                             quit:S          WHO closes its window at fight second S (a player quits)
#                             drop:S          WHO's cable is pulled at second S (nothing in or out)
#                             stall:S:MS      what WHO sends from second S waits MS ms (a lag spike)
#                             slow:S:SECS:MS  WHO's frames take MS ms longer for SECS seconds (a slow PC)
#                             loss:S:SECS:BAD:GOOD  for SECS s nothing in or out of WHO for BAD ms, then GOOD ms
#                                             normal, again and again (GOOD 0: one outage); packets lost, not late
#                             unplug:S        WHO's whole connection, the shadNet server link too, is cut at second S
#                                             with clumsy (unplug.ps1; one Windows "Yes" for admin rights at the start)
#                                             and comes back once both fights are over
#                             desync:S        WHO's first fighter loses 1% health at second S on WHO only: the two games
#                                             differ; PASS when both copies' live checks ("Online check: ... differs")
#                                             stop the match and both reach the lost-connection screen and the menu
#                             quit, drop and unplug: one match; PASS when the copies left reach the game's lost-connection
#                             screen, get back to the online menu and its next screen opens, with no fault or hang.
#                             stall, slow and loss: PASS as usual (the matches identical on both copies).
#                             quit and drop also capture both windows 5 and 15 s into the trouble.
#   --zip FILE                the check before a release: the finished zip, used as a player uses it. Unpacked fresh for each
#                             copy; its own "Eyes of Heaven.exe" --play-online starts the game, with nothing of this build
#                             folder on PATH and no server named by the test: the copies meet on the server its server.txt
#                             names. Full fights, no simulated network and the zip's own first settings unless --fight, --net,
#                             --a or --b say otherwise. PASS also needs: signed in to that server (encrypted when the
#                             game has its key), and both launchers saw their game close without an error. Ends with a
#                             picture of the zip's launcher (launcher.png). Beta 6 went out without server.txt because
#                             every online test named the server itself (2026-12-25). Each verdict goes into
#                             out/zip-checks.txt with the zip's SHA-256: publish_release.sh takes only a zip that passed
#   --new-players             with --zip: two names the server has never seen (it keeps them; so not for every run)
# (Always with rollback: the autopilot runs from the frame hook only rollback installs, so without it nothing moves.)
# Start it from a plain Git Bash, not the MSYS2 build shell. Results: out/RUN/{A,B}/ (log.txt, prints, draws),
# out/RUN/ap/ (autopilot steps and status), out/RUN/*.png (only when something failed).
set -u
here=$(cd "$(dirname "$0")" && pwd)
port=$(cd "$here/../.." && pwd)
R=${1:?usage: run.sh RUN [options]}; shift
A_FPS=60 B_FPS=60 C_FPS=60 D_FPS=60 MATCHES=2 BETWEEN=rematch FIGHT=20 NET=harsh LIMIT=900 A_ENV="" B_ENV="" C_ENV="" D_ENV=""
REFUSE="" TROUBLE="" A_PROBE="" B_PROBE="" PLAYERS=2 DOUBLES="" LOOK="" SERVER="" APART="" REJECT="" INVITE="" INVITE_MAIN="" FRIENDS="" RELAY=""
OFF_KIND="" BLOCKED="" SDROP="" ZIP="" NEW="" GIVEN=" $* "
while [ $# -gt 0 ]; do
  case $1 in
    --a) A_FPS=$2; shift 2 ;; --b) B_FPS=$2; shift 2 ;; --c) C_FPS=$2; shift 2 ;; --d) D_FPS=$2; shift 2 ;;
    --matches) MATCHES=$2; shift 2 ;;
    --between) BETWEEN=$2; shift 2 ;; --fight) FIGHT=$2; shift 2 ;; --net) NET=$2; shift 2 ;;
    --limit) LIMIT=$2; shift 2 ;; --a-env) A_ENV=$2; shift 2 ;; --b-env) B_ENV=$2; shift 2 ;;
    --c-env) C_ENV=$2; shift 2 ;; --d-env) D_ENV=$2; shift 2 ;;
    --players) PLAYERS=$2; shift 2 ;; --server) SERVER=$2; shift 2 ;; --doubles) DOUBLES=1; shift ;; --look) LOOK=1; shift ;;
    --apart) APART=1; shift ;; --invite) INVITE=1; shift ;; --invite-from-main) INVITE=1; INVITE_MAIN=1; shift ;; --friends) FRIENDS=1; shift ;; --relay) RELAY=1; shift ;; --reject) APART=1; REJECT=1; OFF_KIND=reject; shift ;;
    --taken) APART=1; REJECT=1; OFF_KIND=taken; shift ;; --wrong-password) APART=1; REJECT=1; OFF_KIND=password; shift ;;
    --no-server) APART=1; REJECT=1; OFF_KIND=noserver; shift ;; --blocked) BLOCKED=1; shift ;; --server-drop) SDROP=$2; shift 2 ;; --refuse) REFUSE=A; shift ;; --refuse-both) REFUSE=AB; shift ;; --trouble) TROUBLE=$2; shift 2 ;; --a-probe) A_PROBE=$2; shift 2 ;; --b-probe) B_PROBE=$2; shift 2 ;;
    --zip) ZIP=$2; shift 2 ;; --new-players) NEW=1; shift ;;
    *) echo "run.sh: unknown option $1"; exit 2 ;;
  esac
done
if [ -n "$ZIP" ]; then
  [ "$PLAYERS" = 2 ] && [ -z "$DOUBLES$SERVER$A_PROBE$B_PROBE$REFUSE$TROUBLE$APART$INVITE$FRIENDS$RELAY$BLOCKED$SDROP" ] ||
    { echo "run.sh: --zip is a plain two-copy test on the zip's own server"; exit 2; }
  [ -f "$ZIP" ] || { echo "run.sh: --zip: no file $ZIP"; exit 2; }
  case $GIVEN in *" --fight "*) ;; *) FIGHT=0 ;; esac
  case $GIVEN in *" --net "*) ;; *) NET=clean ;; esac
  case $GIVEN in *" --a "*) ;; *) A_FPS=own ;; esac
  case $GIVEN in *" --b "*) ;; *) B_FPS=own ;; esac
  zip_top=$(unzip -Z1 "$ZIP" | head -1 | cut -d/ -f1)
  zip_server=$(unzip -p "$ZIP" "$zip_top/server.txt" 2>/dev/null | head -1 | tr -d '\r')
  zip_sha=$(sha256sum < "$ZIP" | cut -c1-64)
  echo "zip: $ZIP, SHA-256 $zip_sha, server.txt: ${zip_server:-MISSING}"
  case $zip_server in
    ""|SERVER-ADDRESS-HERE*|localhost*|127.*|10.*|192.168.*)
      echo "VERDICT $R: FAIL - the zip's server.txt is '${zip_server:-missing}': nobody could play online with it"; exit 1 ;;
  esac
fi
case $PLAYERS in 2) COPIES="A B" ;; 4) COPIES="A B C D"; DOUBLES=1 ;; *) echo "run.sh: --players 2|4"; exit 2 ;; esac
LAST=${COPIES##* }   # the copy that joins last
if [ "$PLAYERS" = 4 ] && [ -n "$REFUSE$APART" ]; then echo "run.sh: --refuse and --apart are two-copy tests"; exit 2; fi
if [ -n "$INVITE" ]; then
  [ -n "$REFUSE$TROUBLE$APART" ] || [ "$PLAYERS" != 2 ] && { echo "run.sh: --invite is a plain two-copy test"; exit 2; }
  A_ENV="$A_ENV SPARTAN_NET_TEST_INVITE_TO=${INVITE_TO:-EoH-PlayerB}"; B_ENV="$B_ENV SPARTAN_NET_TEST_ACCEPT_INVITES=1"
fi
if [ -n "$FRIENDS" ]; then   # the two copies ask each other to be friends at sign-in (SPARTAN_NET_TEST_FRIEND)
  A_ENV="$A_ENV SPARTAN_NET_TEST_FRIEND=EoH-PlayerB"; B_ENV="$B_ENV SPARTAN_NET_TEST_FRIEND=EoH-PlayerA"
fi
if [ -n "$RELAY" ]; then   # B's router blocks every direct packet: the relay must carry the match
  [ "$PLAYERS" = 2 ] || { echo "run.sh: --relay is a two-copy test"; exit 2; }
  B_ENV="$B_ENV SPARTAN_NET_TEST_NO_DIRECT=1"
fi
if [ -n "$APART" ]; then
  [ -n "$REFUSE$TROUBLE" ] && { echo "run.sh: --apart goes with neither --refuse nor --trouble"; exit 2; }
  # --reject: B signs in with its own account (EoH-PlayerOld): the server keeps an account it turned away out for 120 s
  # (ClientVersionCooldownSeconds), and with B's usual account the next test's B was refused at start-up (apart2)
  # --taken, --wrong-password, --no-server: other reasons online is off for B (connection-messages-2026-12-17.md)
  if [ -n "$REJECT" ]; then
    [ "$OFF_KIND" = reject ] || [ -z "$SERVER" ] || { echo "run.sh: --$OFF_KIND is for the local server"; exit 2; }
    acc=$(cd "$port" && pwd -W)/out
    case $OFF_KIND in
      reject) B_ENV="$B_ENV SPARTAN_NET_TEST_VERSION=99 SPARTAN_ONLINE_NAME=EoH-PlayerOld SPARTAN_ONLINE_ACCOUNT=$acc/reject-account.ini" ;;
      taken) rm -f "$port/out/taken-account.ini"   # a new player who picked A's name
             B_ENV="$B_ENV SPARTAN_ONLINE_NAME=EoH-PlayerA SPARTAN_ONLINE_ACCOUNT=$acc/taken-account.ini" ;;
      password) printf '[online]\nname=EoH-PlayerA\npassword=NotThisAccountsPassword1\nservers=127.0.0.1:31313\n' > "$port/out/wrong-account.ini"
                B_ENV="$B_ENV SPARTAN_ONLINE_NAME=EoH-PlayerA SPARTAN_ONLINE_ACCOUNT=$acc/wrong-account.ini" ;;
      noserver) B_ENV="$B_ENV SPARTAN_ONLINE_SERVER=127.0.0.1:31399" ;;
    esac
  else B_ENV="$B_ENV SPARTAN_NET_TEST_VERSION=2"; fi
  MATCHES=1
fi
if [ -n "$BLOCKED$SDROP" ]; then   # --blocked: no direct path and no relay; --server-drop: the local server goes away
  [ "$PLAYERS" = 2 ] && [ -z "$RELAY$REFUSE$TROUBLE$APART$INVITE$SERVER" ] && [ -z "$BLOCKED" -o -z "$SDROP" ] ||
    { echo "run.sh: --blocked and --server-drop are plain two-copy tests with the local server"; exit 2; }
  [ -n "$BLOCKED" ] && B_ENV="$B_ENV SPARTAN_NET_TEST_NO_DIRECT=1"
  MATCHES=1
fi
if [ "$PLAYERS" = 4 ] && [ -n "$TROUBLE" ] && [[ "$TROUBLE" != [ABCD]:quit:* ]]; then   # four copies: quit only
  echo "run.sh: with --players 4 only --trouble A|B|C|D:quit:S"; exit 2; fi
T_WHO="" T_SPEC="" T_KIND="" ENDS=""   # ENDS: the trouble ends the match (quit, drop)
if [ -n "$TROUBLE" ]; then
  T_WHO=${TROUBLE%%:*}; T_SPEC=${TROUBLE#*:}; T_KIND=${T_SPEC%%:*}
  case "$T_WHO:$T_KIND" in [ABCD]:quit|[AB]:drop|[AB]:unplug|[AB]:desync) ENDS=1; MATCHES=1 ;; [AB]:stall|[AB]:slow|[AB]:loss) ;;
    *) echo "run.sh: --trouble A|B:quit:S|drop:S|stall:S:MS|slow:S:SECS:MS|loss:S:SECS:BAD:GOOD"; exit 2 ;; esac
  [ -n "$REFUSE" ] && { echo "run.sh: --trouble and --refuse do not go together"; exit 2; }
  case $T_WHO in A) A_ENV="$A_ENV SPARTAN_NET_TEST_TROUBLE=$T_SPEC" ;; B) B_ENV="$B_ENV SPARTAN_NET_TEST_TROUBLE=$T_SPEC" ;;
    C) C_ENV="$C_ENV SPARTAN_NET_TEST_TROUBLE=$T_SPEC" ;; D) D_ENV="$D_ENV SPARTAN_NET_TEST_TROUBLE=$T_SPEC" ;; esac
fi
say() {
  echo "$(date +%T) +$((SECONDS))s $*"
  # what tools/check_release_zip.py reads before a release: which exact zip, how, and the verdict
  if [ -n "$ZIP" ] && [[ $* == VERDICT* ]]; then
    echo "$(date '+%F %T') zip=$zip_sha net=$NET size=$(grep -m1 -o 'draws at [0-9]*x[0-9]*' "$out/A/log.txt" 2>/dev/null | cut -d' ' -f3) $*" >> "$port/out/zip-checks.txt"
  fi
}
case "${MSYSTEM:-}" in MINGW64|"") ;; *) echo "run.sh: start it from a plain Git Bash, not the $MSYSTEM build shell"; exit 2 ;; esac
exe_w=$(cd "$port/out" && pwd -W)/spartanport-probe.exe
a_exe_w=$exe_w b_exe_w=$exe_w   # full paths: the running copies are counted by them
if [ -n "$A_PROBE" ]; then
  [ -f "$A_PROBE" ] || { echo "run.sh: --a-probe: no file $A_PROBE"; exit 2; }
  a_exe_w=$(cygpath -wa "$A_PROBE"); A_ENV="$A_ENV EOH_PROBE=$(cygpath -ua "$A_PROBE")"
fi
if [ -n "$B_PROBE" ]; then
  [ -f "$B_PROBE" ] || { echo "run.sh: --b-probe: no file $B_PROBE"; exit 2; }
  b_exe_w=$(cygpath -wa "$B_PROBE"); B_ENV="$B_ENV EOH_PROBE=$(cygpath -ua "$B_PROBE")"
fi
zip_dir_w=$(cd "$port/out" && pwd -W)/$R   # --zip: each copy's own folder, out/RUN/A/pc and out/RUN/B/pc
[ -z "$ZIP" ] || { a_exe_w="$zip_dir_w/A/pc/$zip_top/bin/Eyes of Heaven Game.exe"; b_exe_w="$zip_dir_w/B/pc/$zip_top/bin/Eyes of Heaven Game.exe"; }
declare -A EXE=([A]=${a_exe_w//\//\\} [B]=${b_exe_w//\//\\} [C]=${exe_w//\//\\} [D]=${exe_w//\//\\}) LOG=()
for c in A B C D; do LOG[$c]=$port/out/eoh-online-$c/last-run.txt; [ -z "$ZIP" ] || LOG[$c]=$port/out/$R/$c/pc/$zip_top/user/last-run.txt; done
match="\$_.Path -eq '${EXE[A]}' -or \$_.Path -eq '${EXE[B]}' -or \$_.Path -eq '${EXE[C]}'"
ours() { powershell -NoProfile -Command "@(Get-Process spartanport-probe,'Eyes of Heaven Game' -ErrorAction SilentlyContinue | Where-Object { $match }).Count" | tr -d '\r'; }
[ "$(ours)" = 0 ] || { echo "run.sh: copies of this build are already running; close them first"; exit 2; }
if [ -n "$ZIP" ]; then :   # the server is the zip's business
elif [ -n "$SERVER" ]; then
  A_ENV="$A_ENV SPARTAN_ONLINE_SERVER=$SERVER"; B_ENV="$B_ENV SPARTAN_ONLINE_SERVER=$SERVER"
  C_ENV="$C_ENV SPARTAN_ONLINE_SERVER=$SERVER"; D_ENV="$D_ENV SPARTAN_ONLINE_SERVER=$SERVER"
else
  tasklist //FI "IMAGENAME eq shadnet.exe" | grep -qi shadnet || { echo "run.sh: the shadnet server is not running"; exit 2; }
fi
out=$port/out/$R; ap=$out/ap
rm -rf "$out"; mkdir -p "$ap"; for c in $COPIES; do mkdir -p "$out/$c/shots"; done
out_w=$(cd "$out" && pwd -W)
relay_started=""
if [ -n "$BLOCKED" ] && tasklist //FI "IMAGENAME eq eoh-relay.exe" | grep -qi eoh-relay; then
  echo "run.sh: --blocked needs no relay answering, but one is running; close it first"; exit 2
fi
if [ -n "$RELAY" ] && [ -z "$SERVER" ]; then   # --relay on this PC: our own relay next to the local server
  relay_exe=$port/out/relay/eoh-relay.exe
  [ -f "$relay_exe" ] || { echo "run.sh: --relay needs $relay_exe (tools/relay/eoh-relay.cpp)"; exit 2; }
  if tasklist //FI "IMAGENAME eq eoh-relay.exe" | grep -qi eoh-relay; then
    echo "run.sh: a relay is already running; close it first"; exit 2
  fi
  "$relay_exe" --bind 127.0.0.1 --stats 10 > "$out/relay.txt" 2>&1 &
  relay_started=1
  trap '[ -n "$relay_started" ] && taskkill //F //IM eoh-relay.exe >/dev/null 2>&1' EXIT
  sleep 1
  grep -q "listening" "$out/relay.txt" || { echo "run.sh: the relay did not start: $(cat "$out/relay.txt")"; exit 2; }
fi

# The autopilot steps (src/probe.c, "SPARTAN_AUTOPILOT"). Room menus have no scene of their own: those presses keep
# the waits the old scripts proved, every other step waits for its scene. Signals line the copies up in the room:
# A hosts, then B, C, D join one after another (each waits for the one before), and nobody presses Ready before
# the last has joined.
n=0
look() { [ -n "$LOOK" ] && echo "screen"; return 0; }
room() {
  n=$((n+1))
  local c=$1 before=""
  for x in $COPIES; do [ "$x" = "$c" ] && break; before=$x; done
  echo "wait 2000"; echo "press cross"                      # Online battle: the PS Plus check scene follows
  echo "scene ccSceneNetCheckPsPlus 20"; echo "ended ccSceneNetCheckPsPlus 20"
  echo "wait 2500"; echo "press cross"                      # Player Match
  if [ -n "$DOUBLES" ]; then
    echo "wait 3500"; look; echo "press down"; echo "wait 1000"; look; echo "press cross"; echo "wait 3500"   # Doubles
  else
    echo "wait 3500"; echo "press cross"; echo "wait 3500"  # Singles
  fi
  look
  if [ "$c" = A ]; then
    echo "press down"; echo "wait 1000"; echo "press down"; echo "wait 1500"
    look; echo "press cross"; echo "wait 6000"              # Host Match: the room settings
    if [ -n "$DOUBLES" ]; then   # Team Setup, Session Type, Time Limit: the limit from 99 down to 30 s (four test bots
      echo "press down"; echo "wait 600"; echo "press down"; echo "wait 600"   # seldom land the last hit: four-look1 ran
      echo "press left"; echo "wait 600"; echo "press left"; echo "wait 600"   # to the 99 s timer, 3 minutes)
    fi
    look; echo "press cross"; echo "wait 7000"              # the room is made
    look; echo "signal hosting-$n"; echo "waitfor joined-$n-$LAST $((PLAYERS*60))"
    if [ -n "$DOUBLES" ] && [ "$PLAYERS" = 2 ]; then   # a 2/4 Doubles room only starts when the host picks Start
      echo "wait 3000"; look                           # Now; the game's computer partners fill the room. The host's
      echo "press cross"; echo "wait 2500"; look       # menu: Ready, Player Info, Kick Out, Invite, Leave; once ready:
      echo "press down"; echo "wait 700"; echo "press down"; echo "wait 700"   # Player Info, Kick Out, Start Now
      look; echo "press cross"; echo "wait 2000"; look   # (a four-human room starts by itself; dbl1/dbl2, 2026-12-15)
    fi
  else
    if [ "$before" = A ]; then echo "waitfor hosting-$n 180"; else echo "waitfor joined-$n-$before $((PLAYERS*60))"; fi
    echo "wait 1000"
    echo "press cross"; echo "wait 16000"                   # Quick Match: joins A's room
    look; echo "signal joined-$n-$c"
    [ "$c" != "$LAST" ] && echo "waitfor joined-$n-$LAST $((PLAYERS*60))"
  fi
  echo "mash cross ccSceneNetworkBattleSelectChar 40 8000"  # Ready (all at once; again every 8 s)
  echo "wait 1500"
  look
  [ "$n" = 1 ] && [ "$c" = A ] && [ -z "$LOOK" ] && echo "screen"   # the frame-rate notice, if any
  case $c in B) r=1 ;; C) r=2 ;; D) r=3 ;; *) r=0 ;; esac   # each copy a different fighter
  for i in $(seq 1 $r); do echo "press right"; echo "wait 700"; done
  echo "mash cross,right ccSceneBattleLoading 90 900"       # fighters and stage
}
steps() {
  local c=$1 p=a; case $c in B|D) p=b ;; esac
  # (--invite: an accepted invitation takes the game out of its menus through that scene: inv2, 2026-12-15)
  [ -n "$REFUSE$ENDS$APART$INVITE$BLOCKED$SDROP" ] || echo "abort ccSceneNetworkDisconnectDetection"
  # OK on any box before the title, as a player would: with online off (server down, this version turned away, the
  # account held back) the game's start-up online check shows "Failed to transmit data." and waits for OK (apart2:
  # a copy that only waited for the title sat on that box for 150 s)
  echo "mash cross ccSceneTitle 150 3000"
  echo "mash cross ccSceneModeSelect 60 3000"
  echo "wait 3500"; echo "press right"; echo "wait 2000"; echo "press cross"; echo "wait 3000"   # introduction pages
  echo "press right"; echo "wait 1500"; echo "press right"; echo "wait 1500"
  if [ -n "$INVITE_MAIN" ] && [ "$c" = B ]; then   # --invite-from-main: B stays at the main menu; its Join/Decline box
    # comes up there and the game's own invitation task must take it into network mode and A's room
    echo "wait 1500"; echo "signal at-menu-B"; echo "waitfor invited-1 240"
    echo "wait 500"; echo "screen"
    echo "scene ccSceneNetworkMenu 60"; echo "wait 12000"; echo "screen"; echo "signal joined-1-B"
    room B | sed -n '/mash cross ccSceneNetworkBattleSelectChar/,$p'
    for m in $(seq 1 "$MATCHES"); do
      echo "mark match $m"; echo "mash cross ccSceneBattleRoundMain 150 700"
      echo "fight $p ccSceneNetworkPlayerBattleEnd 600"; echo "mash cross ccSceneNetworkPlayerBattleEndMenu 90 1400"
      echo "wait 1500"; [ "$m" -ge "$MATCHES" ] && break
      echo "press cross"; echo "scene ccSceneBattleLoadRetry 40"
    done
    echo "done"; return
  fi
  if [ -n "$REJECT" ] && [ "$c" = B ]; then   # online is off: the game checks, says so in its own box, and stays put
    echo "press cross"; echo "scene ccSceneNetOnlineCheck 30"
  else
    echo "press cross"; echo "scene ccSceneNetworkMenu 40"   # Network
  fi
  if [ -n "$REJECT" ]; then   # B was turned away: its online menu says why; Online battle shows the game's own box
    if [ "$c" = B ]; then
      echo "wait 1500"; echo "screen"; echo "wait 4000"; echo "screen"   # the game's box and our message
      echo "press cross"; echo "wait 3000"; echo "screen"               # OK: back at the mode select
    fi
    echo "done"; return
  fi
  if [ -n "$APART" ]; then   # another online version: B's Quick Match must find no room
    if [ "$c" = A ]; then
      room A | sed '/signal hosting-1/q'
      echo "waitfor searched-1 180"; echo "wait 1000"; echo "screen"; echo "done"
    else
      echo "wait 1500"; echo "screen"   # the online menu (a copy the server turned away says so here)
      room B | sed '/wait 16000/q'   # up to Quick Match and its 16 s search
      echo "screen"; echo "signal searched-1"
      echo "wait 15000"; echo "screen"; echo "done"   # time to land in a room if the search wrongly found one
    fi
    return
  fi
  if [ -n "$BLOCKED" ]; then   # the two can't connect: our "Couldn't connect" notice, then whatever the game shows
    # (fixed waits, no scene: what the game does here is what this test finds out)
    if [ "$c" = A ]; then room A | sed '/^waitfor joined-1-B/q'; else room B | sed '/^signal joined-1-B/q'; fi
    echo "wait 4000"; echo "screen"; echo "wait 10000"; echo "screen"; echo "wait 15000"; echo "screen"
    echo "wait 30000"; echo "screen"; echo "done"
    return
  fi
  if [ -n "$REFUSE" ]; then   # the room is refused: no fight; the notice, then the game's lost-connection screen
    room "$c" | sed '1,/ccSceneNetworkBattleSelectChar/!d'
    case $REFUSE in *$c*) echo "refused 90"; echo "wait 1200"; echo "screen"; echo "wait 25000"; echo "screen" ;; esac
    echo "scene ccSceneNetworkDisconnectDetection 150"; echo "wait 2500"; echo "screen"; echo "done"
    return
  fi
  # host, then Invite a Friend (Ready, Player Info, Kick Out, Invite); after the invite the cursor stays on the
  # greyed Invite a Friend (inv5 screen-3-A) and one "up" moves exactly one row (inv5: onto Kick Out), so THREE ups
  # after B is in reach Ready. (inv3's three ups, pressed while the invite screen was still closing, moved only two.)
  if [ -n "$INVITE" ] && [ "$c" = A ]; then
    room A | awk '{ print } /^signal hosting-1$/ { print "waitfor at-menu-B 180"; print "wait 2000"; print "screen";
      print "press down"; print "wait 700"; print "press down"; print "wait 700"; print "press down"; print "wait 700";
      print "screen"; print "wait 3000"; print "press cross"; print "wait 500"; print "screen"; print "wait 4500";
      print "signal invited-1";
      print "wait 2000"; print "screen" }
      /^waitfor joined-1-B / { print "wait 1000"; print "press up"; print "wait 700"; print "press up"; print "wait 700";
        print "press up"; print "wait 700"; print "screen" }'
  elif [ -n "$INVITE" ]; then   # B: waits at the online menu; the accepted invitation takes its game into A's room
    # The room lobby has no scene of its own (B stays in ccSceneNetworkMenu), so B waits for A's "invited" signal
    # and gives the game 10 s to leave its menu, read the invitation and join (about 2.5 s in inv3/inv4; the server
    # log shows "Room N "EoH-PlayerB" joined", A's picture "EoH-PlayerB entered the room")
    echo "wait 1500"; echo "signal at-menu-B"; echo "waitfor invited-1 240"
    echo "wait 500"; echo "screen"; echo "wait 12000"; echo "screen"; echo "signal joined-1-B"
    room B | sed -n '/mash cross ccSceneNetworkBattleSelectChar/,$p'
  else
    room "$c"
  fi
  if [ -n "$ENDS" ]; then   # quit / drop: the fight ends in the game's lost-connection screen, then the online menu
    echo "mark match 1"
    echo "mash cross ccSceneBattleRoundMain 150 700"
    echo "fight $p ccSceneNetworkDisconnectDetection 120"    # (the copy that quits closes itself in this step)
    echo "wait 2000"; echo "screen"
    echo "ended ccSceneNetworkPlayerBattleRoot 40 4000"      # the screen goes by itself; cross every 4 s if it stays
    echo "wait 2500"; echo "press cross"                     # Online battle: the menu still answers
    echo "scene ccSceneNetCheckPsPlus 20"; echo "wait 1500"; echo "screen"
    echo "done"
    return
  fi
  for m in $(seq 1 "$MATCHES"); do
    echo "mark match $m"
    echo "mash cross ccSceneBattleRoundMain 150 700"         # loading and the intro (skipped where the game lets it)
    echo "fight $p ccSceneNetworkPlayerBattleEnd 600"
    echo "mash cross ccSceneNetworkPlayerBattleEndMenu 90 1400"
    echo "wait 1500"
    [ "$m" -ge "$MATCHES" ] && break
    if [ "$BETWEEN" = leave ]; then                          # Return to Online Menu (3rd), then Yes (above No)
      echo "press down"; echo "wait 600"; echo "press down"; echo "wait 600"; echo "press cross"; echo "wait 1200"
      echo "press up"; echo "wait 600"; echo "press cross"
      echo "ended ccSceneNetworkPlayerBattleRoot 40 4000"; echo "wait 2500"   # cross every 4 s: "opponent left" box
      room "$c"
    else
      echo "press cross"; echo "scene ccSceneBattleLoadRetry 40"   # Rematch
    fi
  done
  echo "done"
}
for c in $COPIES; do n=0; steps $c > "$ap/$c.txt"; done

case $NET in
  harsh) netargs="--delay 40 --jitter 15 --loss 1" ;; normal) netargs="--delay 40 --jitter 15" ;;
  clean) netargs="" ;;
  [0-9]*:[0-9]*) netargs="--delay ${NET%%:*} --jitter ${NET##*:}" ;;
  *) echo "run.sh: --net harsh|normal|clean|DELAY:JITTER"; exit 2 ;;
esac
start_zip() {   # A|B FPS STILL REWIND ENV: the zip's launcher, as a player's Play Online
  local c=$1 v names=() set=()
  local pc=$out/$c/pc/$zip_top
  while read -r v; do names+=(-u "$v"); done < <(compgen -e | grep '^SPARTAN_\|^EOH_')   # nothing of this shell gets in
  [ "$2" = own ] || set+=("SPARTAN_EOH_FRAME_INTERVAL=$([ "$2" = 60 ] && echo 1 || echo 2)")
  [ "$FIGHT" = 0 ] || set+=("SPARTAN_NET_TEST_FIGHT=$FIGHT")
  case $NET in
    harsh) set+=(SPARTAN_NET_SIM_DELAY_MS=40 SPARTAN_NET_SIM_JITTER_MS=15 SPARTAN_NET_SIM_LOSS_PERCENT=1
                 SPARTAN_NET_TEST_DEPTH=8 SPARTAN_NET_TEST_GAUGE=300 "SPARTAN_NET_TEST_STILL=$3" "SPARTAN_NET_TEST_REWIND=$4") ;;
    normal) set+=(SPARTAN_NET_SIM_DELAY_MS=40 SPARTAN_NET_SIM_JITTER_MS=15) ;;
    *:*) set+=("SPARTAN_NET_SIM_DELAY_MS=${NET%%:*}" "SPARTAN_NET_SIM_JITTER_MS=${NET##*:}") ;;
  esac
  # PATH: Windows only, so a DLL missing in the zip is missing here too
  ( cd "$pc" && env "${names[@]}" PATH=/c/Windows/System32:/c/Windows "SPARTAN_AUTOPILOT=$out_w/ap/$c.txt" "SPARTAN_AUTOPILOT_DIR=$out_w/ap" \
      SPARTAN_AUTOPILOT_NAME=$c SPARTAN_EOH_SCENE_LOG=1 "${set[@]}" $5 "$pc/Eyes of Heaven.exe" --play-online --game "$zip_game" \
      > "$out/$c/console.txt" 2>&1; echo "launcher exit code $?" >> "$out/$c/console.txt" ) &
}
start_copy() {   # A|B|C|D FPS STILL REWIND ENV
  [ -z "$ZIP" ] || { start_zip "$@"; return; }
  local c=$1 fi=2; [ "$2" = 60 ] && fi=1
  local tests=""
  [ "$NET" = harsh ] && tests="SPARTAN_NET_TEST_DEPTH=8 SPARTAN_NET_TEST_GAUGE=300 SPARTAN_NET_TEST_STILL=$3 SPARTAN_NET_TEST_REWIND=$4"
  ( cd "$port" && env SPARTAN_EOH_FRAME_INTERVAL=$fi SPARTAN_GUEST_COMMIT_ON_MAP=1 SPARTAN_NET_TEST_FIGHT=$FIGHT \
      SPARTAN_AUTOPILOT="$out_w/ap/$c.txt" SPARTAN_AUTOPILOT_DIR="$out_w/ap" SPARTAN_AUTOPILOT_NAME=$c \
      SPARTAN_FRAME_DUMP_TRIGGER="$out_w/$c/shots/trigger" SPARTAN_DUMP_DIR="$out_w/$c/shots" \
      SPARTAN_EOH_SCENE_LOG=1 SPARTAN_ANISOTROPY=16 SPARTAN_EOH_AA=dlss SPARTAN_NET_DETAIL=1 \
      SPARTAN_NET_PRINTS="$out_w/$c/prints.txt" SPARTAN_NET_DRAWS="$out_w/$c/draws.txt" SPARTAN_NET_INPUTS="$out_w/$c/inputs.txt" \
      $tests $5 bash run-eoh-online.sh "$c" --rollback $netargs > "$out/$c/console.txt" 2>&1 ) &
}
zip_game=$(cygpath -w "${EOH_GAME_DIR:-/c/eoh-pc/game/CUSA04909}") zip_names=$port/out/zip-check-players
if [ -n "$ZIP" ]; then   # two fresh installs: only saves (so there are no first-visit tips) and an online name are put in
  # A save that has been online: on a save's first visit the game shows its licence agreement, which no script accepts
  # here, and stays there (zip2, 2026-12-25).
  saves=${EOH_ONLINE_SAVES_FROM:-$port/out/eoh-online-A-user}; [ -d "$saves/savedata" ] || saves=/d/eoh-pc-online/port/out/eoh-online-A-user
  [ -d "$saves/savedata" ] || { echo "run.sh: --zip: no savedata in $saves (EOH_ONLINE_SAVES_FROM)"; exit 2; }
  mkdir -p "$zip_names"; id=$((RANDOM%9000+1000))
  for c in A B; do
    mkdir -p "$out/$c/pc"; unzip -q "$ZIP" -d "$out/$c/pc" || { echo "VERDICT $R: FAIL - the zip can't be unpacked"; exit 1; }
    user=$out/$c/pc/$zip_top/user
    [ -e "$user" ] && { echo "VERDICT $R: FAIL - the zip holds a user folder"; exit 1; }
    mkdir -p "$user"; cp -r "$saves/savedata" "$user/"
    if [ -n "$NEW" ]; then printf 'EoHnew%s%s\r\n' "$id" "$c" > "$user/online-name.txt"
    else printf 'EoHcheck%s\r\n' "$c" > "$user/online-name.txt"; [ -f "$zip_names/$c.ini" ] && cp "$zip_names/$c.ini" "$user/online.ini"; fi
  done
fi
free=$(powershell -NoProfile -Command "[math]::Round((Get-CimInstance Win32_OperatingSystem).FreeVirtualMemory/1MB,1)" | tr -d '\r')
echo "free commit memory at start: ${free} GB" > "$out/memory.txt"
rates="A at $A_FPS FPS, B at $B_FPS"; [ "$PLAYERS" = 4 ] && rates="$rates, C at $C_FPS, D at $D_FPS"
say "$R: ${PLAYERS} players${DOUBLES:+ in Doubles}, $rates, $MATCHES matches ($BETWEEN), fights cut at ${FIGHT}s, network $NET${TROUBLE:+, trouble on copy $T_WHO: $T_SPEC}; free commit memory ${free} GB"
if [ "$T_KIND" = unplug ]; then   # clumsy needs admin rights: unplug.ps1 asks once (a Windows "Yes"), then waits
  say "unplug: asking Windows for admin rights for tools/online-test/unplug.ps1 (click Yes)"
  powershell -NoProfile -Command "Start-Process powershell -Verb RunAs -WindowStyle Hidden -ArgumentList '-NoProfile -ExecutionPolicy Bypass -File \"$(cd "$here" && pwd -W)/unplug.ps1\" -Ap \"$out_w/ap\"'" >/dev/null 2>&1
  for i in $(seq 1 120); do [ -e "$ap/unplug-ready" ] && break; sleep 1; done
  [ -e "$ap/unplug-ready" ] || { say "VERDICT $R: NOT RUN - no admin rights for clumsy (the Windows prompt was not accepted within 2 minutes)"; exit 2; }
  say "unplug: ready ($(cat "$ap/unplug-ready" | tr -d '\r'))"
fi
srvlog=/d/eoh-online-server/shadnet/shadnet.log srvlog_at=0   # --apart: the local server's log from here on
[ -z "$SERVER" ] && [ -f "$srvlog" ] && srvlog_at=$(stat -c %s "$srvlog")
start_copy A "$A_FPS" 97 41 "$A_ENV"; sleep 3; start_copy B "$B_FPS" 89 37 "$B_ENV"
if [ "$PLAYERS" = 4 ]; then sleep 3; start_copy C "$C_FPS" 83 31 "$C_ENV"; sleep 3; start_copy D "$D_FPS" 79 29 "$D_ENV"; fi
shot=0

verdict=""; checked=$SECONDS
moved=$SECONDS moved_to="" longer="" unfinished=""   # when a copy last got further (a new step, or its fight's frame reports)
idx() { local i=0 x; for x in $COPIES; do [ $x = "$1" ] && break; [ "${EXE[$x]}" = "${EXE[$1]}" ] && i=$((i+1)); done; echo $i; }   # winshot.ps1: copies of one program in start order
declare -A st=() last=() talks=()
declare -A fought=() fight_over=() shot_at=(); t_trouble=""   # --trouble: when it started and when each copy's fight ended (s)
while :; do
  failed="" alldone=1 nostatus=""
  for c in $COPIES; do
    now=$(cat "$ap/status-$c.txt" 2>/dev/null)
    st[$c]=${now:-${last[$c]:-}}   # empty for a moment while the game rewrites it: keep the last one (b6-final1)
    [ "${st[$c]}" != "${last[$c]:-}" ] && { say "$c ${st[$c]}"; last[$c]=${st[$c]}; }
    case "${st[$c]}" in FAILED*) [ -z "$failed" ] && failed="$c ${st[$c]}" ;; esac
    [[ "${st[$c]}" == DONE* ]] || alldone=""
    [ -z "${st[$c]}" ] && nostatus="$nostatus$c"
  done
  sa=${st[A]} sb=${st[B]}
  if [ -n "$SDROP" ]; then   # --server-drop: stop the local server S s into the fight, start it again 10 s later
    case "$sa" in *": fight "*) [ -z "${sd_fight:-}" ] && { sd_fight=$SECONDS; say "server-drop: A's fight started"; } ;; esac
    if [ -n "${sd_fight:-}" ] && [ -z "${sd_stop:-}" ] && [ $((SECONDS-sd_fight)) -ge "$SDROP" ]; then
      sd_stop=$SECONDS; taskkill //F //IM shadnet.exe >/dev/null 2>&1; say "server-drop: the local shadNet server is stopped"
    fi
    if [ -n "${sd_stop:-}" ] && [ -z "${sd_shot:-}" ] && [ $((SECONDS-sd_stop)) -ge 3 ]; then
      sd_shot=1
      for c in A B; do
        png=$(cd "$out" && pwd -W)/server-lost-$c.png
        powershell -NoProfile -ExecutionPolicy Bypass -File "$(cd "$here" && pwd -W)/winshot.ps1" "${EXE[$c]}" "$(idx $c)" "$png" >/dev/null 2>&1
        say "screen captured 3 s after the stop: $png"
      done
    fi
    if [ -n "${sd_stop:-}" ] && [ -z "${sd_start:-}" ] && [ $((SECONDS-sd_stop)) -ge 10 ]; then
      sd_start=$SECONDS
      powershell -NoProfile -Command "Start-Process -FilePath 'D:\eoh-online-server\shadnet\shadnet.exe' -WorkingDirectory 'D:\eoh-online-server\shadnet' -WindowStyle Hidden" >/dev/null 2>&1
      say "server-drop: the local shadNet server is started again"
    fi
    if [ -n "${sd_start:-}" ] && [ -z "${sd_back:-}" ] &&
       grep -q "^Online: \[info\] Back online" "${LOG[A]}" 2>/dev/null; then
      sd_back=$SECONDS
      for c in A B; do
        png=$(cd "$out" && pwd -W)/server-back-$c.png
        powershell -NoProfile -ExecutionPolicy Bypass -File "$(cd "$here" && pwd -W)/winshot.ps1" "${EXE[$c]}" "$(idx $c)" "$png" >/dev/null 2>&1
        say "screen captured at A's \"Back online\" ($((sd_back-sd_stop)) s after the stop): $png"
      done
    fi
    # the game may stop the match when the server goes: keep watching until "Back online" (or 60 s)
    [ -n "$failed" ] && [ -n "${sd_stop:-}" ] && [ -z "${sd_back:-}" ] && [ $((SECONDS-sd_stop)) -lt 60 ] && failed=""
  fi
  [ -n "$failed" ] && { verdict=$failed; break; }
  for f in "$ap"/screen-?; do   # an autopilot "screen" step: the whole screen, notices included
    [ -e "$f" ] || continue
    shot=$((shot+1)); rm -f "$f"
    png=$(cd "$out" && pwd -W)/screen-$shot-${f##*-}.png
    powershell -NoProfile -ExecutionPolicy Bypass -File "$(cd "$here" && pwd -W)/winshot.ps1" "${EXE[${f##*-}]}" "$(idx "${f##*-}")" "$png" >/dev/null 2>&1
    say "screen captured: $png"
  done
  if [ -n "$TROUBLE" ]; then
    # (only once WHO is in its fight: before that its live log can still be the last run's)
    if [ -z "$t_trouble" ] && [ -n "${fought[$T_WHO]:-}" ] && { [[ "${st[$T_WHO]}" == "DONE quit"* ]] ||
        tail -c 400000 "${LOG[$T_WHO]}" 2>/dev/null | grep -q "^Online test: fight frame [0-9]* at [0-9]* ms:"; }; then
      t_trouble=$SECONDS; say "copy $T_WHO: the trouble starts ($T_SPEC)"
      [ "$T_KIND" = unplug ] && echo "$T_WHO" > "$ap/unplug-now"
    fi
    if [ "$T_KIND" = unplug ] && [ -e "$ap/unplug-started" ] && [ -z "${unplug_told:-}" ]; then
      unplug_told=1; say "unplug: clumsy started: $(cat "$ap/unplug-started" | tr -d '\r')"
    fi
    # the internet comes back once both fights are over (B still has to get back to its menus)
    [ "$T_KIND" = unplug ] && [ -n "${fight_over[A]:-}" ] && [ -n "${fight_over[B]:-}" ] && [ ! -e "$ap/unplug-end" ] &&
      { touch "$ap/unplug-end"; say "unplug: the internet comes back (both fights are over)"; }
    if [ -n "$ENDS" ] && [ -n "$t_trouble" ]; then   # what the players see while the game decides: 5 and 15 s in
      for at in 5 15; do
        [ $((SECONDS-t_trouble)) -ge $at ] && [ -z "${shot_at[$at]:-}" ] || continue
        shot_at[$at]=1
        for c in $COPIES; do
          [ "$T_KIND" = quit ] && [ $c = "$T_WHO" ] && continue
          [ -n "${fight_over[$c]:-}" ] && continue
          png=$(cd "$out" && pwd -W)/trouble-${at}s-$c.png
          powershell -NoProfile -ExecutionPolicy Bypass -File "$(cd "$here" && pwd -W)/winshot.ps1" "${EXE[$c]}" "$(idx $c)" "$png" >/dev/null 2>&1
          say "screen captured ${at} s into the trouble: $png"
        done
      done
    fi
    for c in $COPIES; do
      s=${st[$c]}
      case "$s" in
        *": fight "*) fought[$c]=1 ;;
        *) if [ -n "${fought[$c]:-}" ] && [ -z "${fight_over[$c]:-}" ]; then fight_over[$c]=$SECONDS; say "copy $c: its fight is over"; fi ;;
      esac
    done
  fi
  [ -n "$alldone" ] && break
  if [ $((SECONDS-checked)) -ge 5 ] && [ "$SECONDS" -ge 25 ]; then
    checked=$SECONDS
    want=$PLAYERS   # --trouble quit: the quitting copy closes itself once its autopilot says "DONE quit"
    [ "$T_KIND" = quit ] && [[ "${st[$T_WHO]}" == "DONE quit"* ]] && want=$((PLAYERS-1))
    if [ -n "$ZIP" ]; then   # which server the running games really talk to
      for c in A B; do
        [ -n "${talks[$c]:-}" ] || talks[$c]=$(powershell -NoProfile -Command "\$p=Get-Process 'Eyes of Heaven Game' -ErrorAction SilentlyContinue | Where-Object { \$_.Path -eq '${EXE[$c]}' }; if (\$p) { (Get-NetTCPConnection -OwningProcess \$p.Id -State Established -ErrorAction SilentlyContinue | Where-Object RemoteAddress -eq '${zip_server%:*}').RemotePort }" | tr -d '\r' | tr '\n' ' ')
      done
    fi
    [ "$(ours)" -lt $want ] && { verdict="a copy closed by itself"; break; }
  fi
  started_by=$((90+30*(PLAYERS-2)))   # rb-run82: no status after 90 s (four copies: 150) = no autopilot
  [ "$SECONDS" -ge "$started_by" ] && [ -n "$nostatus" ] &&
    { verdict="the autopilot never started on copy $nostatus (no status after $started_by s)"; break; }
  if [ $((SECONDS%5)) = 0 ]; then
    at=""; for c in $COPIES; do at="$at|${st[$c]}|$(grep -c '^Online fight: frame' "${LOG[$c]}" 2>/dev/null)"; done   # the live log: out/RUN/c/log.txt comes after the run
    [ "$at" != "$moved_to" ] && { moved_to=$at; moved=$SECONDS; }
  fi
  still=$((SECONDS-moved))
  if [ -z "$T_KIND$SDROP" ] && [ "$still" -ge 60 ] && [[ "$sa" == *": fight "* ]] && [[ "$sb" == *": fight "* ]]; then
    verdict="the fight stood still for $still s (a hang)"; break
  fi
  if [ "$SECONDS" -ge "$LIMIT" ]; then
    [ "$still" -ge 60 ] && { verdict="time limit (${LIMIT}s), and nothing moved for the last $still s"; break; }
    [ "$SECONDS" -ge $((LIMIT+300*MATCHES)) ] && { unfinished=1; verdict="out of time (${SECONDS}s) while still moving"; break; }
    [ -z "$longer" ] && { longer=1; say "past ${LIMIT}s but still moving: long fights, not a hang; up to $((300*MATCHES)) s more"; }
  fi
  sleep 1
done
[ -n "$verdict" ] && sleep 2   # the failed copy's one screenshot
if [ -n "$verdict$ZIP" ]; then   # and what each player sees at the end
  for c in $COPIES; do powershell -NoProfile -ExecutionPolicy Bypass -File "$(cd "$here" && pwd -W)/winshot.ps1" "${EXE[$c]}" "$(idx $c)" "$out_w/end-$c.png"; done
fi
if [ -n "${sd_stop:-}" ] && [ -z "${sd_start:-}" ]; then   # --server-drop ended early: the server must come back
  powershell -NoProfile -Command "Start-Process -FilePath 'D:\eoh-online-server\shadnet\shadnet.exe' -WorkingDirectory 'D:\eoh-online-server\shadnet' -WindowStyle Hidden" >/dev/null 2>&1
  say "server-drop: the local shadNet server is started again (the run ended early)"
fi
running_at_end=$(ours)          # --trouble quit: PLAYERS-1, the quitting copy has closed
if [ "$T_KIND" = unplug ]; then  # clumsy always closes at the end
  touch "$ap/unplug-end"
  for i in $(seq 1 20); do [ -e "$ap/unplug-stopped" ] && break; sleep 0.5; done
  say "unplug: $(cat "$ap/unplug-stopped" 2>/dev/null | tr -d '\r' || echo 'NO STOP NOTE: check that clumsy is closed')"
fi
powershell -NoProfile -Command "\$p=@(Get-Process spartanport-probe,'Eyes of Heaven Game' -ErrorAction SilentlyContinue | Where-Object { $match }); \$p | ForEach-Object { \$_.CloseMainWindow() | Out-Null }; foreach (\$i in 1..10) { if (-not (\$p | Where-Object { -not \$_.HasExited })) { break }; Start-Sleep -Milliseconds 500; \$p | ForEach-Object { \$_.Refresh() } }; \$p | Where-Object { -not \$_.HasExited } | Stop-Process -Force" >/dev/null 2>&1
for c in $COPIES; do cp "${LOG[$c]}" "$out/$c/log.txt" 2>/dev/null; done
say "copies closed"
zip_bad=""
if [ -n "$ZIP" ]; then
  sleep 2; secure=$(grep -F "{\"${zip_server%:*}\", " "$port/gpu/netshim/spartanport_server_keys.h" | cut -d'"' -f4 | cut -d: -f1)
  for c in A B; do
    pc=$out/$c/pc/$zip_top
    cp "$pc/user/fight-prints.txt" "$out/$c/prints.txt" 2>/dev/null
    [ -n "$NEW" ] || cp "$pc/user/online.ini" "$zip_names/$c.ini" 2>/dev/null
    # The line can be torn apart by another thread's (fix4busy60, fix2busy60). Then the connection seen to that address counts.
    if ! grep -qF "Online: server $zip_server, player " "$out/$c/log.txt"; then
      if [ -z "${talks[$c]:-}" ] || grep -qE "Online: server [^ ]+, player " "$out/$c/log.txt"; then zip_bad="$zip_bad copy $c did not use the zip's server;"
      else say "copy $c: its server line is torn in the log; its connection to $zip_server was seen"; fi
    fi
    grep -q "Scene+: [0-9]* ccSceneNetworkMenu" "$out/$c/log.txt" || zip_bad="$zip_bad copy $c never reached the online menu;"
    grep -q "Online: \[online off\]" "$out/$c/log.txt" && zip_bad="$zip_bad copy $c: $(grep -m1 -o 'Online: \[online off\].*' "$out/$c/log.txt");"
    other=$(tr -d '\r\n' < "$out/$([ $c = A ] && echo B || echo A)/pc/$zip_top/user/online-name.txt")   # met over the server
    grep -q "Online: .*$other answered" "$out/$c/log.txt" || zip_bad="$zip_bad copy $c never met $other;"
    [ -z "$secure" ] || [[ " ${talks[$c]:-}" == *" $secure "* ]] || zip_bad="$zip_bad copy $c's encrypted connection (port $secure) was not seen (ports: ${talks[$c]:-none});"
    f=$(grep -c '^Fault\|^STOP' "$out/$c/log.txt"); [ "$f" = 0 ] || zip_bad="$zip_bad copy $c had $f faults;"
    grep -q "launcher exit code 0" "$out/$c/console.txt" || zip_bad="$zip_bad copy $c's launcher did not end well ($(tail -1 "$out/$c/console.txt" 2>/dev/null));"
    say "zip copy $c: $(grep -m1 -o 'Online: server .*, account' "$out/$c/log.txt"); ports on the server: ${talks[$c]:-none}; $(tail -1 "$out/$c/console.txt" 2>/dev/null)"
  done
  # a launcher still open shows its player an error: picture, then close
  left="Get-Process 'Eyes of Heaven' -ErrorAction SilentlyContinue | Where-Object { \$_.Path -like '${zip_dir_w//\//\\}\\*' }"
  for c in A B; do
    l="${zip_dir_w//\//\\}\\$c\\pc\\$zip_top\\Eyes of Heaven.exe"
    powershell -NoProfile -ExecutionPolicy Bypass -File "$(cd "$here" && pwd -W)/winshot.ps1" "$l" 0 "$out_w/launcher-error-$c.png" | grep -q saved && zip_bad="$zip_bad copy $c's launcher shows an error (launcher-error-$c.png);"
  done
  powershell -NoProfile -Command "$left | Stop-Process -Force" >/dev/null 2>&1
  # the zip's launcher as the player sees it next time: it should say the server is online
  ( cd "$out/A/pc/$zip_top" && env -u SPARTAN_ONLINE_SERVER PATH=/c/Windows/System32:/c/Windows "./Eyes of Heaven.exe" --window >/dev/null 2>&1 ) & sleep 9
  powershell -NoProfile -ExecutionPolicy Bypass -File "$(cd "$here" && pwd -W)/winshot.ps1" "${zip_dir_w//\//\\}\\A\\pc\\$zip_top\\Eyes of Heaven.exe" 0 "$out_w/launcher.png"
  powershell -NoProfile -Command "$left | Stop-Process -Force" >/dev/null 2>&1
fi

cd "$port/out"
if ls "$R"/?/shots/*.raw >/dev/null 2>&1; then py -3 -I "$here/shots.py" "$out_w" $COPIES; fi
for c in $COPIES; do
  l=$R/$c/log.txt
  echo "$c: $(grep -m1 -o 'switched to [36]0 FPS' "$l" | tail -1) CANNOT $(grep -c CANNOT "$l") disconnects $(grep -c 'Scene+: [0-9]* ccSceneNetworkDisconnectDetection' "$l") faults $(grep -c '^Fault\|^STOP' "$l") out-of-step $(grep -c 'not stay in step' "$l")"
  grep -h "^Online FPS\|^Runtime: switched\|^Online test: fight\|^Fault\|^STOP" "$l" | sort | uniq -c | sort -rn | head -6 | sed 's/^/    /'
done
matched="" printed=1
for c in $COPIES; do [ -s "$R/$c/prints.txt" ] || printed=""; done
if [ -n "$printed" ]; then   # every other copy's matches against A's (one line per round and copy)
  rc=$(py -3 -I "$here/roundcmp.py" "$R" $COPIES 2>&1); dc=""; [ -n "$ZIP" ] || dc=$(py -3 -I "$here/drawcmp.py" "$R" $COPIES 2>&1)
  echo "$rc"; echo "$dc" | grep -v "^$" | head -$((8*(PLAYERS-1)))
  rounds=$(echo "$rc" | grep -c "first differences none"); bad=$(echo "$rc" | grep -c "first differences {")
  drawbad=$(echo "$dc" | grep -c "[1-9][0-9]* frames with different draws")
  matched="$rounds identical, $bad different, $drawbad with different draws"
fi
for c in $COPIES; do   # a run where rollback never started proves nothing: say so
  if grep -q "cannot start the undo log\|a save failed, off\|a rewind failed, off" "$R/$c/log.txt" 2>/dev/null; then
    verdict="${verdict:+$verdict; }copy $c: rollback did not start or stopped ($(grep -m1 -o 'cannot start the undo log\|a save failed, off\|a rewind failed, off' "$R/$c/log.txt"); free commit memory at start ${free} GB)"
  fi
done
if [ -n "$ENDS" ]; then   # quit / drop: PASS when the copies left reach the lost-connection screen and the menu, no faults
  need=""; for c in $COPIES; do [ $c = "$T_WHO" ] || need="$need${need:+ }$c"; done   # the copies left
  { [ "$T_KIND" = drop ] || [ "$T_KIND" = unplug ] || [ "$T_KIND" = desync ]; } && need="A B"
  problems=""
  if [ "$T_KIND" = desync ]; then   # both copies' live checks must see the difference and stop the match
    for c in A B; do grep -q "^Online check: fight frame [0-9]* differs" "$R/$c/log.txt" || problems="$problems copy $c's live check did not stop the match;"; done
  fi
  grep -q "^Online test: fight frame [0-9]* at [0-9]* ms:" "$R/$T_WHO/log.txt" || problems="$problems the trouble never started;"
  for c in $need; do
    d=$(grep -c "Scene+: [0-9]* ccSceneNetworkDisconnectDetection" "$R/$c/log.txt")
    [ "$d" -ge 1 ] || problems="$problems copy $c never showed the lost-connection screen;"
    grep -q "Scene+: [0-9]* ccSceneNetCheckPsPlus" <(sed -n '/Scene+: [0-9]* ccSceneNetworkDisconnectDetection/,$p' "$R/$c/log.txt") ||
      problems="$problems copy $c did not get back to a working online menu;"
  done
  for c in $COPIES; do f=$(grep -c '^Fault\|^STOP' "$R/$c/log.txt"); [ "$f" = 0 ] || problems="$problems copy $c had $f faults;"; done
  [ "$T_KIND" = quit ] && [ "$running_at_end" != $((PLAYERS-1)) ] && problems="$problems the quitting copy did not close ($running_at_end copies running at the end);"
  waits=""
  for c in $need; do
    [ -n "$t_trouble" ] && [ -n "${fight_over[$c]:-}" ] && waits="$waits copy $c's fight ended $(( ${fight_over[$c]} - t_trouble )) s after the trouble;"
  done
  if [ -z "$verdict" ] && [ -z "$problems" ]; then
    say "VERDICT $R: PASS - $T_SPEC on copy $T_WHO: lost-connection screen and back to the online menu on copy $need, no faults;$waits"
  else
    say "VERDICT $R: FAIL - ${verdict:+$verdict;}$problems$waits"
  fi
elif [ -n "$BLOCKED" ]; then   # the two could not connect: each player told who and why
  problems="" told=""
  for c in A B; do
    other=EoH-PlayerB; [ "$c" = B ] && other=EoH-PlayerA
    grep -qF "Online: [warning] Couldn't connect to $other: " "$R/$c/log.txt" || problems="$problems copy $c did not tell its player;"
    told="$told $c: $(grep -m1 -o 'relay: no answer from [^:]*: [^(]*' "$R/$c/log.txt" | sed 's/relay: //');"
    f=$(grep -c '^Fault\|^STOP' "$R/$c/log.txt"); [ "$f" = 0 ] || problems="$problems copy $c had $f faults;"
    told="$told game's lost-connection screen $(grep -c 'Scene+: [0-9]* ccSceneNetworkDisconnectDetection' "$R/$c/log.txt")x;"
  done
  if [ -z "$verdict" ] && [ -z "$problems" ]; then
    say "VERDICT $R: PASS - both players told they could not connect;$told check the screen pictures"
  else
    say "VERDICT $R: FAIL - ${verdict:+$verdict;}$problems$told"
  fi
elif [ -n "$SDROP" ]; then   # the server went away mid-fight and came back: told both times, no faults
  problems="" seen=""
  for c in A B; do
    grep -q "^Online: \[warning\] Lost the online server" "$R/$c/log.txt" || problems="$problems copy $c never said the server was lost;"
    grep -q "^Online: \[info\] Back online" "$R/$c/log.txt" || problems="$problems copy $c never said it was back online;"
    f=$(grep -c '^Fault\|^STOP' "$R/$c/log.txt"); [ "$f" = 0 ] || problems="$problems copy $c had $f faults;"
    seen="$seen $c: $(grep -c 'Scene+: [0-9]* ccSceneNetworkDisconnectDetection' "$R/$c/log.txt")x lost-connection screen, autopilot '${st[$c]}';"
  done
  [ -n "${sd_stop:-}" ] || problems="$problems the server was never stopped (no fight seen);"
  [[ "$verdict" == *"closed by itself"* ]] && problems="$problems a copy closed by itself;"
  if [ -z "$problems" ]; then
    say "VERDICT $R: PASS - server stopped $SDROP s into the fight; both copies said so and said \"Back online\" ($((${sd_back:-0}-${sd_stop:-0})) s after the stop on A), no faults;$seen check the screen pictures"
  else
    say "VERDICT $R: FAIL - ${verdict:+$verdict;}$problems$seen"
  fi
elif [ -n "$REJECT" ]; then   # B is offline from the start: turned away, its name taken, a refused sign-in, no server
  problems=""
  case $OFF_KIND in
    reject) want="Online: [online off] "
            grep -q "Server rejected this client" "$R/B/log.txt" || problems="$problems the server did not turn B away (is the -N99 rule in the local clientversions.cfg?);" ;;
    taken) want='Online: [online off] The name EoH-PlayerA is already taken on this server.' ;;
    password) want="Online: [online off] The server didn't accept the sign-in for EoH-PlayerA:" ;;
    noserver) want="Online: [online off] The online server didn't answer." ;;
  esac
  grep -qF "$want" "$R/B/log.txt" || problems="$problems no '$OFF_KIND' message for the player in B's log;"
  grep -q "Scene+: [0-9]* ccSceneNetOnlineCheck" <(sed -n '/Scene+: [0-9]* ccSceneModeSelect/,$p' "$R/B/log.txt") ||
    problems="$problems B never picked Network;"
  for c in A B; do f=$(grep -c '^Fault\|^STOP' "$R/$c/log.txt"); [ "$f" = 0 ] || problems="$problems copy $c had $f faults;"; done
  if [ -z "$verdict" ] && [ -z "$problems" ]; then
    say "VERDICT $R: PASS - B offline at sign-in, $OFF_KIND ($(grep -m1 -o "Online: \[online off\] [^.]*\." "$R/B/log.txt")), the game's online check ran, no faults; check the screen pictures"
  else
    say "VERDICT $R: FAIL - ${verdict:+$verdict;}$problems"
  fi
elif [ -n "$APART" ]; then   # another online version: never in one room
  ida=$(grep -m1 -o "matching ID [^ ]*" "$R/A/log.txt" | cut -d' ' -f3); idb=$(grep -m1 -o "matching ID [^ ]*" "$R/B/log.txt" | cut -d' ' -f3)
  problems=""
  [ -n "$ida" ] && [ -n "$idb" ] || problems="$problems a copy has no matching ID in its log (A '$ida', B '$idb');"
  [ -n "$ida" ] && [ "$ida" = "$idb" ] && problems="$problems both copies have the matching ID $ida;"
  for c in A B; do
    grep -q "Scene+: [0-9]* ccSceneNetworkBattleSelectChar" "$R/$c/log.txt" && problems="$problems copy $c reached character select;"
    f=$(grep -c '^Fault\|^STOP' "$R/$c/log.txt"); [ "$f" = 0 ] || problems="$problems copy $c had $f faults;"
  done
  pools=""
  if [ "$srvlog_at" -gt 0 ]; then   # the server's own lines: the room was made in one pool, B searched another
    tail -c +$((srvlog_at+1)) "$srvlog" | tr -d '\r' > "$out/server.txt"
    made=$(grep -m1 -o 'Room [0-9]* created by .*key= "[^"]*"' "$out/server.txt" | grep -o 'key= "[^"]*"')
    sought=$(grep 'SearchRoom: "EoH-PlayerB"' "$out/server.txt" | grep -o 'key= "[^"]*".*returned= [0-9]*' | sort -u | tr '\n' ' ')
    pools=" server: room made in $made, B searched $sought"
    [ -n "$made" ] || problems="$problems the server log shows no room made;"
    [ -n "$sought" ] || problems="$problems the server log shows no search by B;"
    echo "$sought" | grep -q 'returned= [1-9]' && problems="$problems B's search returned a room;"
  fi
  if [ -z "$verdict" ] && [ -z "$problems" ]; then
    say "VERDICT $R: PASS - A $ida and B $idb never met: no character select on either copy, no faults;$pools"
  else
    say "VERDICT $R: FAIL - ${verdict:+$verdict;}$problems$pools"
  fi
elif [ -n "$REFUSE" ]; then   # a refused room: PASS when the refusing side refused and both reached the lost-connection screen
  ra=$(grep -c "this room is refused" "$R/A/log.txt"); rb=$(grep -c "this room is refused" "$R/B/log.txt")
  da=$(grep -c "Scene+: [0-9]* ccSceneNetworkDisconnectDetection" "$R/A/log.txt"); db=$(grep -c "Scene+: [0-9]* ccSceneNetworkDisconnectDetection" "$R/B/log.txt")
  want_b=0; [ "$REFUSE" = AB ] && want_b=1
  if [ -z "$verdict" ] && [ "$ra" -ge 1 ] && [ "$rb" -ge "$want_b" ] && [ "$da" -ge 1 ] && [ "$db" -ge 1 ]; then
    say "VERDICT $R: PASS - refused (A $ra, B $rb), lost-connection screen on both (A $da, B $db)"
  else
    say "VERDICT $R: FAIL - ${verdict:-refused A $ra B $rb, lost-connection screen A $da B $db}"
  fi
elif [ -n "$INVITE" ] && ! { grep -q "^Runtime: InvitationDialog: the list shows" "$R/A/log.txt" &&
                             grep -q "^Online: invitation sent to EoH-PlayerB" "$R/A/log.txt" &&
                             grep -q "^Online: invitation from EoH-PlayerA shown" "$R/B/log.txt" &&
                             grep -q "^Online: invitation .* accepted" "$R/B/log.txt" &&
                             grep -q "^Runtime: system event 0x10000002" "$R/B/log.txt"; }; then
  say "VERDICT $R: FAIL - ${verdict:+$verdict; }invitation: A's list $(grep -c '^Runtime: InvitationDialog: the list shows' "$R/A/log.txt"), sent $(grep -c '^Online: invitation sent' "$R/A/log.txt"), B's box $(grep -c '^Online: invitation from EoH-PlayerA shown' "$R/B/log.txt"), accepted $(grep -c '^Online: invitation .* accepted' "$R/B/log.txt"), event to B's game $(grep -c '^Runtime: system event 0x10000002' "$R/B/log.txt")${matched:+ ($matched)}"
elif [ -n "$RELAY" ] && ! { grep -q "relay: first packet from EoH-PlayerB came through the relay" "$R/A/log.txt" &&
                            grep -q "relay: first packet from EoH-PlayerA came through the relay" "$R/B/log.txt"; }; then
  say "VERDICT $R: FAIL - ${verdict:+$verdict; }the relay did not carry the match: A got $(grep -c 'relay: first packet from' "$R/A/log.txt"), B got $(grep -c 'relay: first packet from' "$R/B/log.txt") relayed peers${matched:+ ($matched)}"
elif [ -n "$zip_bad" ]; then
  say "VERDICT $R: FAIL -${verdict:+ $verdict;}$zip_bad${matched:+ ($matched)}"
elif [ -z "$verdict" ] && [ -n "$matched" ] && [ "${bad:-1}" = 0 ] && [ "${drawbad:-1}" = 0 ] &&
     [ "${rounds:-0}" -ge $((MATCHES*(PLAYERS-1))) ]; then
  say "VERDICT $R: PASS - $PLAYERS players, $MATCHES matches, $matched$([ "$PLAYERS" = 4 ] && echo " (each of B, C, D against A)")$([ -n "$RELAY" ] && echo "; all through the relay")$([ -n "$ZIP" ] && echo "; the finished zip, started by its own launcher, on $zip_server")"
elif [ -n "$unfinished" ] && [ "${bad:-1}" = 0 ] && [ "${drawbad:-1}" = 0 ] && ! grep -q '^Fault\|^STOP' "$R"/?/log.txt; then
  say "VERDICT $R: NOT FINISHED (no fault found, not a failure) - $verdict${matched:+ ($matched)}"
else
  say "VERDICT $R: FAIL - ${verdict:-matches not identical}${matched:+ ($matched)}"
fi
