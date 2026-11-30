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
    exec unshare -m -p -f --mount-proc sh "$0" inside
fi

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
chown -R 2000000000:2000000000 /var/lib/lkx/home/lkx1
chmod 755 /var/lib/lkx/home
chmod 700 /var/lib/lkx/home/lkx1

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
[ "$result" = 0 ] || sed 's/^/  log: /' /srv/log
echo "result: $result"
exit "$result"
