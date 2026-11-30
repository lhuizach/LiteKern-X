#!/bin/sh
# lkx-root against a stand-in for a taken-over shell (tests/linux/rootprobe.c).
# Run as root on Debian after building with WAYLAND=1. LiteKern X's folders are
# throwaway ones here; the Linux account lkx1 is made if the system has none.
#
#   sh tests/linux/test-root.sh
set -eu
cd "$(dirname "$0")/../.."
[ "$(id -u)" = 0 ] || { echo "run as root" >&2; exit 1; }
if [ "${1:-}" != inside ]; then
    make -s -f platform/Makefile WAYLAND=1 KEYBOARD=qwerty build-linux-wayland/lkx-root
    # Never with these: the tests must not switch the machine off or run its network.
    unset LKX_SYSTEMD LKX_NETWORK LKX_TARGET LKX_OWN_BACKLIGHT
    exec unshare -n -m -p -f --mount-proc sh "$0" inside
fi

# The test installs packages: onto layers over Debian's folders, kept in memory
# and gone when this ends.
mount -t tmpfs t /mnt
for d in usr etc var; do
    mkdir -p "/mnt/$d/changes" "/mnt/$d/work"
    mount -t overlay -o "lowerdir=/$d,upperdir=/mnt/$d/changes,workdir=/mnt/$d/work" overlay "/$d"
done
mount -t tmpfs -o mode=700 t /var/lib/lkx-install 2>/dev/null ||
    { mkdir -m 700 -p /var/lib/lkx-install; mount -t tmpfs -o mode=700 t /var/lib/lkx-install; }
mount -t tmpfs -o mode=755 t /var/lib/lkx
mkdir -p /run/lkx
mount -t tmpfs -o mode=755 t /run/lkx
mount -t tmpfs -o mode=755 t /srv
cp build-linux-wayland/lkx-root /srv/
gcc -m32 -std=gnu11 -O2 -Wall -Wextra -Werror -D_FILE_OFFSET_BITS=64 -DLKX_WAYLAND -Iplatform/include -I. \
    -Ibuild/gen -o /srv/rootprobe tests/linux/rootprobe.c platform/rootlink.c platform/linuxuser.c
chmod 755 /srv/rootprobe /srv/lkx-root
mkdir -p /var/lib/lkx/home/lkx1
echo 'a file of the user' > /var/lib/lkx/home/lkx1/hello.txt
ln -s /etc/shadow /var/lib/lkx/home/lkx1/a-link
echo '[ "$(id -u)" -ge 2000000000 ] && exit 42; exit 1' > /var/lib/lkx/home/lkx1/whoami
for p in one two three; do
    mkdir -p "/srv/$p/DEBIAN" "/srv/$p/usr/share/lkx-test-$p"
    printf 'Package: lkx-test-%s\nVersion: 1.0\nArchitecture: all\nMaintainer: LiteKern X tests <test@localhost>\nDescription: A LiteKern X test package\n' "$p" > "/srv/$p/DEBIAN/control"
    echo test > "/srv/$p/usr/share/lkx-test-$p/file"
    dpkg-deb --root-owner-group -b "/srv/$p" "/var/lib/lkx/home/lkx1/$p.deb" >/dev/null
done
chown -R 2000000000:2000000000 /var/lib/lkx/home/lkx1
chmod 755 /var/lib/lkx/home
chmod 700 /var/lib/lkx/home/lkx1

# Stand-ins for two backlights: the firmware's is the one to be chosen.
for b in graphics:raw:1000 acpi:firmware:200; do
    name=${b%%:*}; rest=${b#*:}
    mkdir -p "/srv/backlight/$name"
    echo "${rest%:*}" > "/srv/backlight/$name/type"
    echo "${rest#*:}" > "/srv/backlight/$name/max_brightness"
    echo 7 > "/srv/backlight/$name/brightness"
done
export LKX_BACKLIGHT=/srv/backlight

sleep 60 &
bystander=$!                            # root's: lkx-root must not stop it
result=0
timeout 50 /srv/lkx-root --user nobody -- /srv/rootprobe "$bystander" 2>/srv/log || result=$?
if kill -0 "$bystander" 2>/dev/null; then
    echo "pass a process that isn't its app is left running"
else
    echo "FAIL a process that isn't its app was stopped"
    result=1
fi
kill "$bystander" 2>/dev/null || true

check() {       # what, then the command that must succeed
    what=$1; shift
    if "$@"; then echo "pass $what"; else echo "FAIL $what"; result=1; fi
}
record=/var/lib/lkx-install/password
check "the record is root's alone" test "$(stat -c '%u %a' $record)" = "0 600"
check "the password isn't in it, or in the log" sh -c "! grep -q first-choice $record /srv/log"
check "the packages went in (on the test's layer)" dpkg-query -W lkx-test-one lkx-test-two >/dev/null

check "the brightness went to the firmware's backlight, 5% at least" test "$(cat /srv/backlight/acpi/brightness)" = 10
check "and not to the other one" test "$(cat /srv/backlight/graphics/brightness)" = 7

# The network: this test has one of its own, with a made-up card ("home" saved).
ip link add eth0 type dummy
mount -t sysfs sysfs /sys
mkdir -m 700 -p /var/lib/lkx-net
mount -t tmpfs -o mode=700 t /var/lib/lkx-net
echo "wifi 686f6d65 70617373776f72642d31" > /var/lib/lkx-net/wifi.txt
chmod 600 /var/lib/lkx-net/wifi.txt
# rootprobe, under this name on the test's layer, notes which signals it was
# started with held back. (execl uses the name: /sbin/udhcpc.)
rm -f /usr/sbin/udhcpc
cp /srv/rootprobe /usr/sbin/udhcpc
LKX_NETWORK=1 timeout 40 /srv/lkx-root --user nobody -- /srv/rootprobe net 2>/srv/netlog || result=1
check "lkx-root ran the network" grep -q "Ethernet eth0" /srv/netlog
check "the forgotten network left the file" sh -c "! grep -q 686f6d65 /var/lib/lkx-net/wifi.txt"
check "the file is still root's alone" test "$(stat -c '%u %a' /var/lib/lkx-net/wifi.txt)" = "0 600"
check "what it starts can be stopped (no signals held back)" \
    sh -c "grep -q . /srv/udhcpc-mask && ! grep -v '0000000000000000$' /srv/udhcpc-mask | grep -q ."

echo 'rubbish' > "$record"
timeout 40 /srv/lkx-root --user nobody -- /srv/rootprobe damaged 2>>/srv/log || result=1
check "and the spoilt record is left as it was" test "$(cat $record)" = rubbish
[ "$result" = 0 ] || sed 's/^/  log: /' /srv/log
echo "result: $result"
exit "$result"
