#!/usr/bin/env bash
# LiteConnekt in the desktop: lkx-shell, hidden and driven by scripted keys
# and clicks (platform/headless.c), with a real lkx-connektd, paired with
# another whose shell is tests/connekt/fakephone. All on this computer's own
# network. Needs what platform/Makefile needs, and OpenSSL's development
# files for this computer's own kind of program (not the 32-bit ones the
# shell is built with).
#
#   bash tests/connekt/test-shell.sh
#
# It uses ports 47931-47942 and build-linux-connekt1/test/.
set -uo pipefail
cd "$(dirname "$0")/../.."
repo=$PWD
B=build-linux-connekt1
T=$B/test
work=$(mktemp -d)
pids=()
cleanup() {
    for p in "${pids[@]:-}"; do kill "$p" 2>/dev/null; done
    wait 2>/dev/null
    rm -rf "$work"
}
trap cleanup EXIT

make -s -f platform/Makefile CONNEKT=1 CONNEKTD=0 >/dev/null || exit 1
make -s -f platform/Makefile CONNEKT=1 CONNEKTD=0 EXTRA_APPS=tests/connekt/apps/intruder \
    $B/apps/intruder/intruder >/dev/null || exit 1
cp tests/connekt/apps/intruder/kerns.json $B/apps/intruder/kerns.json
trap 'rm -f "$repo/$B/apps/intruder/kerns.json"; cleanup' EXIT

c=connekt
${CC:-gcc} -std=gnu11 -O2 -Wall -Wextra -Werror -I. $c/connektd.c $c/tls.c $c/pair.c \
    -o "$work/lkx-connektd" -lssl -lcrypto || exit 1
${CC:-gcc} -std=gnu11 -O2 -Wall -Wextra -Werror -I. tests/connekt/fakephone.c -o "$work/fakephone" || exit 1
${CC:-gcc} -std=gnu11 -O2 -Wall -Wextra -Werror -I. tests/connekt/fakedaemon.c -o "$work/fakedaemon" || exit 1

mkdir -p $T "$work/pc" "$work/phone"
cp build/litekernx.img $T/disk.img

failures=0 total=0 out=
check() {   # NAME REGEX...: each must match a line of $out; one starting with ! none
    local name=$1 re ok=1
    shift
    total=$((total + 1))
    for re in "$@"; do
        if [ "${re:0:1}" = "!" ]; then
            grep -Eq -- "${re:1}" <<<"$out" && ok=0
        else
            grep -Eq -- "$re" <<<"$out" || ok=0
        fi
    done
    if [ $ok -eq 1 ]; then
        echo "PASS  $name"
    else
        echo "FAIL  $name"
        failures=$((failures + 1))
        sed '/^$/d; s/^/      /' <<<"$out" | grep -E 'connekt|lkx|users|lock|phone' | tail -n 40
    fi
}

# The fake phone, paired by itself when asked, and its lkx-connektd.
mkfifo "$work/phone/in"
exec 4<>"$work/phone/in"
"$work/fakephone" "$work/phone/sock" --name "Test phone" --battery 76 --auto-yes \
    < "$work/phone/in" > "$work/phone.log" 2>&1 &
pids+=($!)
LKX_CONNEKT_SOCKET=$work/phone/sock LKX_CONNEKT_STATE=$work/phone LKX_CONNEKT_PORT=47932 \
    LKX_CONNEKT_BEACON=47942,127.0.0.1,47941 "$work/lkx-connektd" 2> "$work/phone-daemon.log" &
pids+=($!)
# The desktop's lkx-connektd: it waits for the desktop.
LKX_CONNEKT_SOCKET=$work/pc/sock LKX_CONNEKT_STATE=$work/pc LKX_CONNEKT_PORT=47931 \
    LKX_CONNEKT_BEACON=47941,127.0.0.1,47942 "$work/lkx-connektd" 2> "$work/pc-daemon.log" &
pids+=($!)
printf 'on\npair\n' >&4

# shell DISK "STEPS": $out is its log.
shell() {
    out=$(LKX_APPS=$B LKX_CONNEKT_SOCKET=$work/pc/sock LKX_CONNEKT_NAME="Test PC" \
          timeout 90 $B/lkx-shell --backend headless --disk "$1" --size 1024x600 --keyboard qwerty \
          --for 80 --keys "$2 sleep:0.3 quit" 2>&1 < /dev/null)
}
# From the start (the pointer at 512,300): the app menu, then tile 6 of 8
# (the intruder is listed too: files, calculator, settings, probe,
# blocksmith, LiteConnekt, intruder, log).
OPEN="sleep:1.5 move:60,260 press:1 release sleep:0.8 move:108,-295 sleep:0.2 press:1 release sleep:2"
ADDRESS="1 2 7 dot 0 dot 0 dot 1 shift-semicolon 4 7 9 3 2"

shell $T/disk.img "$OPEN shot:$T/off.png ret sleep:1.5 shot:$T/home.png ret sleep:3.5 shot:$T/pair.png \
$ADDRESS ret sleep:3 shot:$T/code.png ret sleep:1.5"
check "off at first, with nothing paired" \
    '^connekt: ready, off, 0 paired$' '^connekt: lkx-connektd is here$' '^user: connekt: screen off, 0 paired, may change 1$'
check "Enter turns it on; Enter again opens pairing" \
    '^connekt: turned on$' '^user: connekt: screen home, 0 paired' '^connekt: pairing open$' '^user: connekt: screen pair,'
check "typing the address shows the code; Enter doesn't say it matches" \
    '^connekt: pairing code with Test phone$' '^user: connekt: screen code' \
    '!the user said' '!connekt: paired with'
check "quitting at the code saves no device" '!user: connekt: screen result'

shell $T/disk.img "$OPEN ret sleep:3 $ADDRESS ret sleep:3 y sleep:3 shot:$T/result.png ret sleep:2 shot:$T/paired.png"
check "Y pairs, and the phone is connected" \
    '^connekt: ready, on, 0 paired$' '^connekt: the user said the codes match$' '^connekt: paired with Test phone$' \
    '^user: connekt: paired$' '^connekt: Test phone connected$' '^user: connekt: screen home, 1 paired' \
    '^user: connekt: cards: Test phone$'

shell $T/disk.img "sleep:8"
check "after a restart it reconnects by itself, with the app closed" \
    '^connekt: ready, on, 1 paired$' '^connekt: Test phone connected$' '!^connekt: pairing open'

# With the mouse: the connected phone's card (it's at the top), then Forget,
# then Cancel. And on the pairing screen, the found phone's row, then Connect.
# Pointer paths: absolute places turned into moves, from where OPEN leaves it
# (680,265). The window is 640x420.
at() { MX=680 MY=265 M=""; }
go() { M+=" move:$(( $1 - MX )),$(( $2 - MY )) sleep:0.2"; MX=$1 MY=$2; }
tap() { M+=" press:1 release sleep:0.7"; }
at; go 512 225; tap; M+=" shot:$T/card-chosen.png"; go 405 486; tap; M+=" shot:$T/card-forget.png esc sleep:0.8"
shell $T/disk.img "$OPEN sleep:2 shot:$T/card.png $M"
check "a click chooses the connected phone's card, and Forget asks about it" \
    '^user: connekt: cards: Test phone$' '^user: connekt: forget Test phone\?$' '!^connekt: forgot'

# Pairing must not stay open behind a locked screen, or without its screen.
shell $T/disk.img "$OPEN ret sleep:2 meta_l-l sleep:2"
check "locking closes pairing" '^connekt: pairing open$' '^connekt: pairing closed \(the screen is locked\)$'
# The window at 640x480 is centred: its close button, top right.
shell $T/disk.img "$OPEN shot:$T/before-close.png ret sleep:2 esc sleep:1.5"
check "Escape closes pairing" '^connekt: pairing open$' '^connekt: pairing closed \(closed\)$'

# The intruder: tile 7.
shell $T/disk.img "sleep:1.5 move:60,260 press:1 release sleep:0.8 move:220,-295 sleep:0.2 press:1 release sleep:2"
check "another app is refused every call, and changes nothing" \
    '^user: intruder: 4 of 4 refused$' '^connekt: refused Intruder$' '!^connekt: pairing open' '!^connekt: turned'

# Two paired, one of them connected: only that one gets a card. The other is
# saved first, so what's on the screen isn't in the order it's kept in. Forget
# must act on what was chosen: the other's row, in the list under the card.
cp $T/disk.img $T/two.img
mcopy -o -i $T/two.img@@4194304 ::/LiteKern/connekt.txt $T/connekt.txt || exit 1
{
    echo "enabled yes"
    echo "peer $(printf '%064d' 7) phone 47999 127.0.0.9 Old phone"
    grep '^peer ' $T/connekt.txt
} > $T/connekt.two
mcopy -o -i $T/two.img@@4194304 $T/connekt.two ::/LiteKern/connekt.txt || exit 1
at; go 512 330; tap; M+=" shot:$T/two-chosen.png"; go 405 486; tap; M+=" ret sleep:1.5 shot:$T/two-after.png"
shell $T/two.img "$OPEN sleep:2.5 shot:$T/two.png $M"
check "with two paired, the connected one has the card, and Forget acts on the row chosen" \
    '^connekt: ready, on, 2 paired$' '^user: connekt: cards: Test phone$' '!cards: .*Old phone' \
    '^user: connekt: forget Old phone\?$' '^connekt: forgot Old phone$' '!^connekt: forgot Test phone'

# Choosing a found device with the mouse: Pair a Device, its row, Connect.
# (Saying no, so that nothing changes.)
at; go 289 486; tap; M+=" sleep:3.5 shot:$T/found.png"; go 400 285; tap; go 272 486; tap
M+=" sleep:2.5 shot:$T/found-code.png n sleep:1"
shell $T/disk.img "$OPEN sleep:1 $M"
check "a found device can be chosen with the mouse and connected to" \
    '^connekt: pairing code with Test phone$' '^connekt: the user said the codes don.t match$' \
    '!^connekt: paired with'

# Forget: pick the device (Down), Delete, then the dialog's main button.
shell $T/disk.img "$OPEN down sleep:0.5 delete sleep:0.8 shot:$T/forget.png ret sleep:2"
check "a device can be forgotten" '^connekt: forgot Test phone$' '^user: connekt: screen home, 0 paired'
shell $T/disk.img "sleep:6"
check "and stays forgotten after a restart" '^connekt: ready, on, 0 paired$' '!^connekt: Test phone connected'

# Someone who isn't an admin: users.txt as kernel/users.c writes it, only Ann.
cp build/litekernx.img $T/standard.img
printf 'user standard e45c84 %032d - Ann\nuser admin 3584e4 %032d - Boss\n' 0 0 > $T/users.txt
mmd -i $T/standard.img@@8388608 ::/LiteKern 2>/dev/null
mmd -i $T/standard.img@@4194304 ::/LiteKern 2>/dev/null
mcopy -o -i $T/standard.img@@4194304 $T/users.txt ::/LiteKern/users.txt 2>/dev/null ||
    mcopy -o -i $T/standard.img@@8388608 $T/users.txt ::/LiteKern/users.txt || exit 1
shell $T/standard.img "sleep:1 ret sleep:1.5 $OPEN ret sleep:1.5"
check "someone who isn't an admin can look, and change nothing" \
    '^lock: logged in as Ann$' '^user: connekt: screen off, 0 paired, may change 0$' '!^connekt: turned on'

# A taken-over lkx-connektd (tests/connekt/fakedaemon.c), on a socket of its
# own. The disk has LiteConnekt on and nothing paired.
"$work/fakedaemon" "$work/evil.sock" 40 > "$work/evil.log" 2>&1 &
pids+=($!)
out=$(LKX_APPS=$B LKX_CONNEKT_SOCKET=$work/evil.sock timeout 90 $B/lkx-shell --backend headless \
      --disk $T/disk.img --size 1024x600 --keyboard qwerty --for 60 \
      --keys "$OPEN ret sleep:6 quit" 2>&1 < /dev/null)
out+=$'\n'$(cat "$work/evil.log")
check "a lying lkx-connektd can't pair a device the user didn't accept" \
    '^fakedaemon: claimed a pairing$' '^connekt: pairing done with Evil\?enabled yes\?peer 00' \
    '!^connekt: paired with' '!PANIC|Segmentation'
check "and is dropped for a message of the wrong size, while the desktop carries on" \
    '^connekt: lkx-connektd has gone$' '^fakedaemon: the shell closed the connection$'
shell $T/disk.img "sleep:1"
check "nothing it said was saved" '^connekt: ready, on, 0 paired$'

# Another Linux account may not talk to the shell at all (needs root to try).
if [ "$(id -u)" = 0 ] && command -v setpriv >/dev/null; then
    cp "$work/fakedaemon" /tmp/lkx-fakedaemon.$$
    chmod 755 /tmp/lkx-fakedaemon.$$
    mkdir -m 755 /tmp/lkx-sock.$$
    (sleep 2; setpriv --reuid=65534 --regid=65534 --clear-groups /tmp/lkx-fakedaemon.$$ \
        /tmp/lkx-sock.$$/host.sock 8 > "$work/other.log" 2>&1) &
    pids+=($!)
    out=$(LKX_APPS=$B LKX_CONNEKT_SOCKET=/tmp/lkx-sock.$$/host.sock timeout 60 $B/lkx-shell \
          --backend headless --disk $T/disk.img --size 1024x600 --for 40 --keys "sleep:7 quit" 2>&1 < /dev/null)
    out+=$'\n'$(cat "$work/other.log")
    rm -rf /tmp/lkx-fakedaemon.$$ /tmp/lkx-sock.$$
    check "a program under another account is refused" \
        '^fakedaemon: connected$' '^connekt: refused a program under another account$' \
        '!^connekt: lkx-connektd is here' '!^fakedaemon: pairing'
else
    echo "SKIP  a program under another account is refused (run as root to check)"
fi

# Without LiteConnekt's service, the app says so.
out=$(LKX_APPS=$B timeout 60 $B/lkx-shell --backend headless --disk $T/disk.img --size 1024x600 \
      --keyboard qwerty --for 50 --keys "$OPEN quit" 2>&1 < /dev/null)
check "without lkx-connektd the app says it isn't running" \
    '^connekt: unavailable' '^user: connekt: screen unavailable'

echo "$total checks, $failures failed"
[ $failures = 0 ]
