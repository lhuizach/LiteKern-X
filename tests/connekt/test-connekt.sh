#!/usr/bin/env bash
# LiteConnekt's networking, checked: real lkx-connektd processes on this
# computer's own network (127.0.0.1), each with tests/connekt/fakephone
# playing its shell, and tests/connekt/attacker as a hostile device.
# Needs gcc and OpenSSL's development files. Run from anywhere:
#
#   bash tests/connekt/test-connekt.sh
#
# It uses ports 47911-47926 and a temporary folder.
set -uo pipefail
repo=$(cd "$(dirname "$0")/../.." && pwd)
work=$(mktemp -d)
pids=()
cleanup() {
    for p in "${pids[@]:-}"; do kill "$p" 2>/dev/null; done
    wait 2>/dev/null
    rm -rf "$work"
}
trap cleanup EXIT

build() {   # NAME SOURCE...
    local name=$1
    shift
    ${CC:-gcc} -std=gnu11 -O2 -g -Wall -Wextra -Werror -I"$repo" "$@" -o "$work/$name" -lssl -lcrypto || exit 1
}
c=$repo/connekt
build lkx-connektd "$c/connektd.c" "$c/tls.c" "$c/pair.c"
build fakephone "$repo/tests/connekt/fakephone.c"
build attacker "$repo/tests/connekt/attacker.c" "$c/tls.c" "$c/pair.c"

failures=0 total=0
check() {   # NAME STATUS
    total=$((total + 1))
    if [ "$2" = 0 ]; then
        echo "PASS  $1"
    else
        echo "FAIL  $1"
        failures=$((failures + 1))
        for f in "$work"/*.log; do echo "  --- ${f##*/}"; tail -n 15 "$f" | sed 's/^/      /'; done
    fi
}

# device NAME FD PORT BEACON-IN BEACON-OUT [fakephone's options]
device() {
    local name=$1 fd=$2 port=$3 bin=$4 bout=$5
    shift 5
    mkdir -p "$work/$name"
    [ -p "$work/$name/in" ] || mkfifo "$work/$name/in"
    eval "exec $fd<>\"$work/$name/in\""
    "$work/fakephone" "$work/$name/sock" --save "$work/$name/saved" "$@" < "$work/$name/in" >> "$work/$name-shell.log" 2>&1 &
    pids+=($!)
    eval "shell_$name=$!"
    daemon "$name" "$port" "$bin" "$bout"
}
daemon() {
    LKX_CONNEKT_SOCKET=$work/$1/sock LKX_CONNEKT_STATE=$work/$1 LKX_CONNEKT_PORT=$2 \
        LKX_CONNEKT_BEACON=$3,127.0.0.1,$4 "$work/lkx-connektd" >> "$work/$1-daemon.log" 2>&1 &
    pids+=($!)
    eval "daemon_$1=$!"
}

# wait_for FILE REGEX [SECONDS]: until a line matches. Lines before `mark` don't count.
declare -A marks
mark() { local f; for f in "$work"/*.log; do marks[$f]=$(wc -l < "$f"); done; }
since() { tail -n +$((${marks[$1]:-0} + 1)) "$1"; }
wait_for() {
    local f=$1 re=$2 tries=$(( ${3:-12} * 10 ))
    while [ $tries -gt 0 ]; do
        since "$f" | grep -Eq -- "$re" && return 0
        sleep 0.1
        tries=$((tries - 1))
    done
    return 1
}
last_code() { since "$1" | sed -n 's/^pair code code=\([0-9]\{6\}\) .*/\1/p' | tail -n 1; }

pc=47911 phone=47912
mkdir -p "$work/pc-inbox" "$work/phone-inbox" "$work/victim-inbox"
device pc 3 $pc 47921 47922 --computer --name "Test PC" --battery -1 --inbox "$work/pc-inbox"
device phone 4 $phone 47922 47921 --name "Test phone" --battery 76 --inbox "$work/phone-inbox"
P=$work/pc-shell.log Q=$work/phone-shell.log
sleep 1
mark

(exec 9<>/dev/tcp/127.0.0.1/$phone) 2>/dev/null
check "nothing listens before it's turned on" $([ $? != 0 ]; echo $?)

echo on >&3; echo on >&4
wait_for "$P" "^listening 1" && wait_for "$Q" "^listening 1"
check "turned on, both listen" $?

"$work/attacker" "$work/bad.pem" $phone ask > "$work/attack.log" 2>&1
check "a request to pair is refused while pairing is closed" $?
"$work/attacker" "$work/bad.pem" $phone stranger >> "$work/attack.log" 2>&1
check "a stranger is told nothing, and is dropped" $?
check "a stranger never counts as connected" $(since "$Q" | grep -q '^link name=Attacker'; [ $? != 0 ]; echo $?)

echo pair >&4
for what in bad-reveal skip-reveal huge early garbage; do
    "$work/attacker" "$work/bad.pem" $phone $what >> "$work/attack.log" 2>&1
    check "refused: $what" $?
done
check "no code was shown for a bad reveal or none" $(since "$Q" | grep -q '^pair code'; [ $? != 0 ]; echo $?)
kill -0 "$daemon_phone" 2>/dev/null
check "lkx-connektd is still running" $?

# --- someone in the middle ---------------------------------------------------
echo close >&4; sleep 0.5; mark
echo pair >&3; echo pair >&4; sleep 0.5
"$work/attacker" "$work/bad.pem" 47913 middle $phone > "$work/middle.log" 2>&1 &
pids+=($!)
middle=$!
wait_for "$work/middle.log" "waiting" 5
echo "dial 127.0.0.1 47913" >&3
wait_for "$P" "^pair code" && wait_for "$Q" "^pair code"
a=$(last_code "$P") b=$(last_code "$Q")
check "with someone in the middle, the two codes differ ($a, $b)" $([ -n "$a" ] && [ -n "$b" ] && [ "$a" != "$b" ]; echo $?)
echo no >&3; echo no >&4
echo close >&3; echo close >&4
wait $middle 2>/dev/null
check "saying no saves nothing" $(grep -q '^saved' "$P" "$Q"; [ $? != 0 ]; echo $?)

# --- pairing properly --------------------------------------------------------
mark
echo pair >&3; echo pair >&4
wait_for "$P" "^found-one name=Test phone .*port=$phone"
check "the PC finds the phone by its beacon" $?
echo "dial 127.0.0.1 $phone" >&3
wait_for "$P" "^pair code" && wait_for "$Q" "^pair code"
a=$(last_code "$P") b=$(last_code "$Q")
check "both show the same code ($a, $b)" $([ -n "$a" ] && [ "$a" = "$b" ]; echo $?)

mark
echo yes >&3
wait_for "$P" "^pair waiting" 5
check "one yes isn't enough" $(sleep 1; since "$P" | grep -Eq '^(saved|pair done|link )'; [ $? != 0 ]; echo $?)
echo yes >&4
wait_for "$P" "^saved Test phone" && wait_for "$Q" "^saved Test PC"
check "after both say yes, each saves the other" $?
wait_for "$P" "^link name=Test phone battery=76" && wait_for "$Q" "^link name=Test PC battery=-1"
check "both show Connected, with the phone's battery" $?
mark
echo close >&3; echo close >&4
check "closing the pairing screen keeps the connection" $(sleep 6; since "$P" | grep -q '^links 0'; [ $? != 0 ]; echo $?)

mark
echo "battery 41" >&4
wait_for "$P" "^link name=Test phone battery=41"
check "a change of battery arrives" $?
echo lock >&4
wait_for "$P" "^link name=Test phone .*locked=1"
check "so does the phone locking" $?
check "an idle connection stays up past the silence limit" $(sleep 17; since "$P" | grep -q '^links 0'; [ $? != 0 ]; echo $?)

"$work/attacker" "$work/bad.pem" $phone stranger > "$work/attack.log" 2>&1
check "a stranger is still refused once something is paired" $?

# --- coming back -------------------------------------------------------------
mark
kill "$daemon_phone"; wait "$daemon_phone" 2>/dev/null
wait_for "$P" "^links 0" 20
check "the PC notices the phone has gone" $?
mark
daemon phone $phone 47922 47921
wait_for "$P" "^link name=Test phone" 20 && wait_for "$Q" "^link name=Test PC" 20
check "restarted, they connect again without pairing, with the same identity" $?

mark
echo off >&4
wait_for "$P" "^links 0" 20
check "turned off, the phone disconnects" $?
(exec 9<>/dev/tcp/127.0.0.1/$phone) 2>/dev/null
check "and stops listening" $([ $? != 0 ]; echo $?)
mark
echo on >&4
wait_for "$P" "^link name=Test phone" 20
check "turned on again, they reconnect" $?

# The phone restarted: both its programs, keeping only what a device keeps.
mark
kill "$shell_phone" "$daemon_phone"; wait "$shell_phone" "$daemon_phone" 2>/dev/null
wait_for "$P" "^links 0" 20
mark
device phone 4 $phone 47922 47921 --name "Test phone" --battery 76 --inbox "$work/phone-inbox"
wait_for "$P" "^link name=Test phone" 25 && wait_for "$Q" "^link name=Test PC" 25
check "after the phone restarts, they connect again by themselves" $?
check "without pairing again" $(since "$P" | grep -Eq '^(pair|saved)'; [ $? != 0 ]; echo $?)

# One side can't find the other: whichever it is, the other gets through. One
# of these two is the side that dials first. No beacons, which would tell it
# where to look.
for lost in 3 4; do
    mark
    kill "$daemon_pc" "$daemon_phone"; wait "$daemon_pc" "$daemon_phone" 2>/dev/null
    sleep 1
    echo badport >&$lost; sleep 0.3
    mark
    daemon pc $pc 47923 47925         # beacons sent where nobody listens
    daemon phone $phone 47924 47926
    wait_for "$P" "^link name=Test phone" 30 && wait_for "$Q" "^link name=Test PC" 30
    result=$?       # first: the $(...) in the name below would replace it
    who=$([ $lost = 3 ] && echo PC || echo phone)
    check "they reconnect when the $who has lost the other's address" $result
    echo fixport >&$lost; sleep 0.3
done
check "and stay connected, without dropping and redialling" $(mark; sleep 20; since "$P" | grep -q '^links 0'; [ $? != 0 ]; echo $?)

# A device that's gone, whose last address is now another's (an old pairing, or
# the router giving it out again): trying for it must not touch the connection.
mark
echo stale >&3; echo stale >&4
sleep 40
check "an old pairing at the same address leaves the connection alone" \
    $(for f in "$work"/*.log; do since "$f"; done | grep -Eq '^links 0|disconnected|replaced'; [ $? != 0 ]; echo $?)

# --- files -------------------------------------------------------------------
sleep 2
F=$work/files
mkdir -p "$F"
head -c 5000000 /dev/urandom > "$F/photo.bin"
head -c 20000000 /dev/urandom > "$F/video.bin"
: > "$F/empty.txt"
truncate -s $((64 * 1024 * 1024 + 1)) "$F/too-big.bin"
# carry FROM-FD FROM-LOG TO-FD TO-LOG FILE INBOX: sent, taken, saved, the same
carry() {
    mark
    echo "send $5" >&$1
    local name=${5##*/}
    wait_for "$4" "^file asking in=1 name=$name " 20 || return 1
    echo take >&$3
    wait_for "$2" "^file done in=0 name=$name " 40 && wait_for "$4" "^file done in=1 name=$name " 40 &&
        cmp -s "$5" "$6/$name"
}
carry 3 "$P" 4 "$Q" "$F/photo.bin" "$work/phone-inbox"
check "a 5 MB file goes from the PC to the phone, byte for byte" $?
carry 4 "$Q" 3 "$P" "$F/video.bin" "$work/pc-inbox"
check "a 20 MB file goes from the phone to the PC" $?
carry 3 "$P" 4 "$Q" "$F/empty.txt" "$work/phone-inbox"
check "an empty file goes too" $?

mark
echo "send $F/photo.bin" >&3
wait_for "$Q" "^file asking" 10
check "an offer waits: nothing is sent or saved before the yes" \
    $(sleep 2; { since "$P"; since "$Q"; } | grep -Eq '^file (sending|sent|receiving|arrived|done)'; [ $? != 0 ]; echo $?)
echo "send $F/empty.txt" >&4
check "while one is offered, no second one starts" \
    $(sleep 2; since "$P" | grep -q 'name=empty.txt'; [ $? != 0 ]; echo $?)
echo refuse >&4
wait_for "$P" "^file failed in=0 name=photo.bin .*why=1" 10
check "a no reaches the sender as a no" $?

mark
echo nofiles >&4; sleep 1
echo "send $F/photo.bin" >&3
wait_for "$P" "^file failed in=0 name=photo.bin .*why=2" 10
check "a device not sharing files refuses by itself" $?
check "without asking its user" $(since "$Q" | grep -q '^file asking'; [ $? != 0 ]; echo $?)
echo files >&4; sleep 1

mark
echo "send $F/photo.bin" >&3
wait_for "$Q" "^file asking" 10
echo nofiles >&4
wait_for "$P" "^file failed .*why=2" 10 && wait_for "$Q" "^file failed .*why=2" 10
check "locking (no longer sharing) ends an offer on both sides" $?
echo files >&4; sleep 1

mark
echo "send $F/photo.bin" >&3
wait_for "$Q" "^file asking" 10
echo cancel >&3
wait_for "$Q" "^file failed in=1 .*why=8" 10
check "the sender can cancel" $?

mark
echo "send $F/too-big.bin" >&3
wait_for "$P" "^file failed in=0 name=too-big.bin .*why=4" 20
check "a file over 64 MB is refused" $?

mark
echo "send $F/photo.bin ../../LiteKern/users.txt" >&3
wait_for "$Q" "^file asking in=1 name=users.txt " 10
check "a name with folders in it arrives as just a name" $?
echo refuse >&4; sleep 1

"$work/attacker" "$work/bad.pem" $phone early-file > "$work/attack.log" 2>&1
check "a stranger can't offer a file" $?
check "and the phone's user isn't asked" $(since "$Q" | grep -q 'name=evil.txt'; [ $? != 0 ]; echo $?)

# A paired device that misbehaves. A device of its own, which pairs it.
device victim 5 47915 47925 47926 --name "Victim" --auto-yes --take --inbox "$work/victim-inbox"
V=$work/victim-shell.log
sleep 1
printf 'on\npair\n' >&5; sleep 1
mark
for what in wrong-bytes too-much huge-offer broken unasked; do
    timeout 40 "$work/attacker" "$work/bad-$what.pem" 47915 send $what >> "$work/attack.log" 2>&1
    check "a paired device sending badly: $what" $?
done
timeout 40 "$work/attacker" "$work/bad-half.pem" 47915 send half >> "$work/attack.log" 2>&1
wait_for "$V" "^file failed in=1 name=half.bin .*why=10" 15
check "hanging up half way fails the transfer" $?
check "no damaged, oversized or half file is kept" \
    $(ls "$work/victim-inbox" | grep -Eq '^(wrong|toomuch|half|huge)'; [ $? != 0 ]; echo $?)
check "data sent before the yes wasn't used" \
    $([ "$(tr -d g < "$work/victim-inbox/unasked.bin" | wc -c)" = 0 ] &&
      [ "$(wc -c < "$work/victim-inbox/unasked.bin")" = 100 ]; echo $?)
printf 'forget\n' >&5; sleep 1; printf 'pair\n' >&5; sleep 1
FILE_NAME='..\..\a:b*c?.txt' timeout 40 "$work/attacker" "$work/bad-names.pem" 47915 send names >> "$work/attack.log" 2>&1
sleep 1
check "a hostile name is made harmless" $([ -f "$work/victim-inbox/a_b_c_.txt" ]; echo $?)
kill -0 "$daemon_victim" 2>/dev/null
check "its lkx-connektd is still running" $?

mark
echo forget >&3
wait_for "$P" "^links 0" 20
check "forgotten on one side, the connection ends" $?
# Longer than either side's wait before dialling: the forgotten one still tries,
# and must never show as connected, not even for a moment.
check "and neither shows the other as connected again" \
    $(sleep 30; { since "$Q"; since "$P"; } | grep -q '^link name='; [ $? != 0 ]; echo $?)

mark
kill "$shell_phone"; wait "$shell_phone" 2>/dev/null
sleep 2
(exec 9<>/dev/tcp/127.0.0.1/$phone) 2>/dev/null
check "without its shell, lkx-connektd stops listening" $([ $? != 0 ]; echo $?)

# Started as root with an account's number, lkx-connektd becomes that account
# before it listens (needs root to try).
if [ "$(id -u)" = 0 ]; then
    drop=$(mktemp -d /tmp/lkx-drop.XXXXXX)
    chmod 755 "$drop"
    umask 000                   # the shell's socket is open to knock on, as the real one is
    "$work/fakephone" "$drop/sock" --name "Drop test" --practice > "$drop/shell.log" 2>&1 < /dev/null &   # --practice reads no commands
    pids+=($!)
    umask 022
    sleep 0.5
    LKX_CONNEKT_SOCKET=$drop/sock LKX_CONNEKT_STATE=$drop/state LKX_CONNEKT_PORT=47927 \
        LKX_CONNEKT_BEACON=47928,127.0.0.1,47929 LKX_CONNEKT_UID=65534 LKX_CONNEKT_GID=65534 \
        "$work/lkx-connektd" >> "$drop/daemon.log" 2>&1 &
    dpid=$!
    pids+=($dpid)
    sleep 1.5
    status=$(cat /proc/$dpid/status)
    cp "$drop/daemon.log" "$work/drop-daemon.log"; cp "$drop/shell.log" "$work/drop-shell.log"
    check "started as root with an account's number, it becomes that account" \
        $(grep -q '^Uid:.65534.65534.65534.65534$' <<<"$status" && grep -q '^Gid:.65534.65534.65534.65534$' <<<"$status"; echo $?)
    check "with no other groups, and no way to gain rights" \
        $(grep -q '^Groups:.*$' <<<"$status" && [ -z "$(sed -n 's/^Groups:\s*//p' <<<"$status")" ] && grep -q '^NoNewPrivs:.1$' <<<"$status"; echo $?)
    check "its state is that account's alone" \
        $([ "$(stat -c '%u %g %a' "$drop/state")" = "65534 65534 700" ] &&
          [ "$(stat -c '%u %a' "$drop/state/identity.pem")" = "65534 600" ]; echo $?)
    check "and it works: it reached the shell it was given" $(grep -q 'connected to the shell' "$drop/daemon.log"; echo $?)
    LKX_CONNEKT_SOCKET=$drop/sock LKX_CONNEKT_STATE=$drop/state2 LKX_CONNEKT_UID=0 LKX_CONNEKT_GID=0 \
        "$work/lkx-connektd" > "$drop/root.log" 2>&1
    check "an account number of 0 is refused" $(grep -q "not root's" "$drop/root.log"; echo $?)
    kill $dpid 2>/dev/null
    rm -rf "$drop"
else
    echo "SKIP  becoming an account of its own (run as root to check)"
fi

echo "$total checks, $failures failed"
[ $failures = 0 ]
