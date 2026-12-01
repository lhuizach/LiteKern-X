#!/usr/bin/env bash
# LiteConnekt sending the user's Linux files, on Debian (the WAYLAND=1 build,
# which has them). Run as root. As tests/linux/test-root.sh does, it works on
# layers over Debian's folders, kept in memory and gone when it ends, with no
# network but its own: no real account or file is touched.
#
#   bash tests/connekt/test-linux-files.sh
set -uo pipefail
cd "$(dirname "$0")/../.."
[ "$(id -u)" = 0 ] || { echo "run as root" >&2; exit 1; }
B=build-linux-wayland
if [ "${1:-}" != inside ]; then
    make -s -f platform/Makefile WAYLAND=1 KEYBOARD=qwerty >/dev/null || exit 1
    make -s -f platform/Makefile WAYLAND=1 KEYBOARD=qwerty EXTRA_APPS=tests/connekt/apps/linuxprobe \
        $B/apps/linuxprobe/linuxprobe >/dev/null || exit 1
    unset LKX_SYSTEMD LKX_NETWORK LKX_TARGET LKX_OWN_BACKLIGHT
    exec unshare -n -m -p -f --mount-proc bash "$0" inside
fi

ip link set lo up
mount -t tmpfs t /mnt
for d in etc var; do
    mkdir -p "/mnt/$d/changes" "/mnt/$d/work"
    mount -t overlay -o "lowerdir=/$d,upperdir=/mnt/$d/changes,workdir=/mnt/$d/work" overlay "/$d"
done
mkdir -p /var/lib/lkx /run/lkx
mount -t tmpfs -o mode=755 t /var/lib/lkx
mount -t tmpfs -o mode=755 t /run/lkx

work=$(mktemp -d /mnt/test.XXXXXX)
pids=()
trap 'kill "${pids[@]}" 2>/dev/null; wait 2>/dev/null' EXIT
mkdir -p "$work/pc" "$work/phone" "$work/inbox" "$work/apps"
cp -r $B/apps "$work/apps/apps"
cp $B/apps/linuxprobe/linuxprobe "$work/apps/apps/files/files"
gcc -std=gnu11 -O2 -Wall -Wextra -Werror -I. tests/connekt/fakephone.c -o "$work/fakephone" || exit 1
daemon() {  # NAME PORT BEACON-IN BEACON-OUT
    LKX_CONNEKT_SOCKET=$work/$1/sock LKX_CONNEKT_STATE=$work/$1 LKX_CONNEKT_PORT=$2 \
        LKX_CONNEKT_BEACON=$3,127.0.0.1,$4 $B/lkx-connektd 2>> "$work/$1.log" &
    pids+=($!)
}

# The two are paired beforehand: each makes its identity, then is told the other's.
for n in pc phone; do
    daemon $n 1 1 1
done
sleep 1
kill "${pids[@]}"; wait 2>/dev/null
pids=()
cp build/litekernx.img "$work/disk.img"
chmod 600 "$work/disk.img"
python3 - "$work" <<'EOF' || exit 1
import hashlib, ssl, struct, sys
work = sys.argv[1]
def fingerprint(name):
    pem = open(f"{work}/{name}/identity.pem").read()
    cert = pem[pem.index("-----BEGIN CERTIFICATE"):]
    return hashlib.sha256(ssl.PEM_cert_to_DER_cert(cert)).digest()
pc, phone = fingerprint("pc"), fingerprint("phone")
open(f"{work}/connekt.txt", "w").write(
    f"enabled yes\npeer {phone.hex()} phone 47972 127.0.0.1 Test phone\nowner {phone.hex()} User\n")
# fakephone's --save: enabled, how many, then eight struct ckl_peer (connekt/local.h)
peer = struct.pack("<32s32sBBH46s", pc, b"Test PC", 2, 1, 47971, b"127.0.0.1")
open(f"{work}/phone/saved", "wb").write(bytes([1, 1]) + peer + bytes(7 * len(peer)))
EOF
mmd -i "$work/disk.img@@4194304" ::/LiteKern 2>/dev/null
mcopy -o -i "$work/disk.img@@4194304" "$work/connekt.txt" ::/LiteKern/connekt.txt || exit 1

mkfifo "$work/in"
exec 4<>"$work/in"
"$work/fakephone" "$work/phone/sock" --name "Test phone" --save "$work/phone/saved" --take \
    --inbox "$work/inbox" <&4 > "$work/phone-shell.log" 2>&1 &
pids+=($!)
daemon phone 47972 47982 47981
daemon pc 47971 47981 47982

# User's Linux account and home, made as LiteKern X makes them, then their files.
shell() {
    out=$(LKX_APPS=$work/apps LKX_CONNEKT_SOCKET=$work/pc/sock timeout 90 $B/lkx-shell --backend headless \
          --disk "$work/disk.img" --size 1024x600 --keyboard qwerty --for 60 --keys "$1 sleep:0.3 quit" 2>&1 < /dev/null)
}
# The dock's Files (where the probe is).
OPEN="sleep:1.5 move:-60,260 press:1 release"
shell "$OPEN sleep:5"
home=$(ls -d /var/lib/lkx/home/lkx* 2>/dev/null | head -n 1)
[ -n "$home" ] || { echo "FAIL  no Linux home was made"; echo "$out" | tail -n 30; exit 1; }
head -c 700000 /dev/urandom > "$home/from-linux.bin"
chown "$(stat -c %u:%g "$home")" "$home/from-linux.bin"
chmod 600 "$home/from-linux.bin"
ln -s /etc/shadow "$home/a-link"
rm -f "$work/inbox/"*
shell "$OPEN sleep:9"

failures=0 total=0
check() {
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
        grep -E 'probe|connekt|linux' <<<"$out" | tail -n 30 | sed 's/^/      /'
    fi
}
check "nothing outside their Linux files can be sent" \
    '^user: probe: a device is ready 1, Linux files 1$' '^user: probe: a-link-out refused' \
    '^user: probe: round-about refused' '^user: probe: an-absolute-name refused' '!probe: .* SENT'
out+=$'\n'$(cmp "$home/from-linux.bin" "$work/inbox/from-linux.bin" 2>&1 && echo same)
out+=$'\n'$(ls "$work/inbox" | sed 's/^/inbox: /')
check "one of their Linux files arrives, byte for byte, and nothing else" \
    '^user: probe: their Linux file 0$' '^same$' '!^inbox: (shadow|a-link)'
echo "$total checks, $failures failed"
[ $failures = 0 ]
