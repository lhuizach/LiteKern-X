#!/bin/sh
# Make this Debian start straight into LiteKern X: no GRUB menu, no Debian
# login. Run as root on Debian, after building with WAYLAND=1:
#
#   sh linux/debian/autostart/install.sh DISK.img
#
# The keyboard is US QWERTY; for French AZERTY, put KEYBOARD=azerty before "sh".
# If LiteKern X can't start, Debian's login appears (FALLBACK=login), or only
# the log, for a computer nobody has a password on (FALLBACK=screen).
# Run again, it keeps both choices unless they're given again. Run again too
# after building: what runs is a copy, in /usr/local/lib/litekernx.
#
# The desktop runs as the account "litekern", not as root (docs/DEBIAN-PLAN.md,
# "Taking the shell off root").
#
# DISK.img becomes LiteKern X's disk (its files, users and settings), copied to
# /var/lib/lkx-desktop/disk.img. A disk already there is kept, never replaced.
#
# To undo:  systemctl disable litekernx && systemctl enable getty@tty1
#           restore /etc/default/grub.before-litekernx, then update-grub
set -eu

repo=$(cd "$(dirname "$0")/../../.." && pwd)
here=$repo/linux/debian/autostart
build=$repo/build-linux-wayland
lib=/usr/local/lib/litekernx
dir=/var/lib/lkx-desktop
[ "$(id -u)" = 0 ] || { echo "run as root" >&2; exit 1; }
for f in lkx-shell lkx-root lkx-xwayland; do
    [ -x "$build/$f" ] || { echo "build it first (WAYLAND=1): no $f" >&2; exit 1; }
done

service=/etc/systemd/system/litekernx.service
keyboard=${KEYBOARD:-$(sed -n 's/^ExecStart=.*--keyboard \([a-z]*\).*/\1/p' "$service" 2>/dev/null || true)}
keyboard=${keyboard:-qwerty}
case $keyboard in azerty|qwerty) ;; *) echo "KEYBOARD is azerty or qwerty" >&2; exit 1 ;; esac
fallback=${FALLBACK:-}
if [ -z "$fallback" ] && grep -q '^OnFailure=litekernx-failed' "$service" 2>/dev/null; then
    fallback=screen
fi
case ${fallback:-login} in
    login)  onfailure=getty@tty1.service ;;
    screen) onfailure=litekernx-failed.service ;;
    *) echo "FALLBACK is login or screen" >&2; exit 1 ;;
esac

# The desktop's account: no password, no home, nothing to log in to.
id litekern >/dev/null 2>&1 ||
    useradd --system --user-group --no-create-home --home-dir /nonexistent --shell /usr/sbin/nologin litekern

# What runs: a copy only root can change, as lkx-root must never run a program
# someone else can, in folders the desktop's account can read.
rm -rf "$lib.new"
install -d -m 755 "$lib.new"
cp "$build/lkx-shell" "$build/lkx-root" "$build/lkx-xwayland" "$lib.new/"
cp -R "$build/apps" "$lib.new/"
# LiteConnekt's network program, if this build has LiteConnekt.
[ ! -x "$build/lkx-connektd" ] || cp "$build/lkx-connektd" "$lib.new/"
find "$lib.new" -name '*.[od]' -type f -delete
tr -d '\r' < "$here/failed.sh" > "$lib.new/failed.sh"
chown -R 0:0 "$lib.new"
chmod -R u=rwX,go=rX "$lib.new"
rm -rf "$lib.old"
[ ! -e "$lib" ] || mv "$lib" "$lib.old"
mv "$lib.new" "$lib"
rm -rf "$lib.old"

install -d -m 700 "$dir"
if [ -e "$dir/disk.img" ]; then
    echo "keeping the disk already in $dir"
else
    [ -f "${1:-}" ] || { echo "usage: $0 DISK.img" >&2; exit 1; }
    cp "$1" "$dir/disk.img.new"
    chmod 600 "$dir/disk.img.new"
    mv "$dir/disk.img.new" "$dir/disk.img"
fi
# The disk is the desktop's own now.
chown litekern:litekern "$dir" "$dir/disk.img"
chmod 700 "$dir"
chmod 600 "$dir/disk.img"

for unit in litekernx.service litekernx-failed.service; do
    sed -e "s|@APPS@|$lib|g" -e "s|@KEYBOARD@|$keyboard|g" -e "s|@ONFAILURE@|$onfailure|g" "$here/$unit" |
        tr -d '\r' > "/etc/systemd/system/$unit"
done
# LiteConnekt: its own account, and a service for its network program. The
# desktop's socket for it is made by litekernx.service.
connekt=litekern-connekt.service
if [ -x "$lib/lkx-connektd" ]; then
    id lkxconnekt >/dev/null 2>&1 ||
        useradd --system --user-group --no-create-home --home-dir /nonexistent --shell /usr/sbin/nologin lkxconnekt
    sed -e "s|@APPS@|$lib|g" "$here/$connekt" | tr -d '\r' > "/etc/systemd/system/$connekt"
else
    systemctl disable "$connekt" 2>/dev/null || true
    rm -f "/etc/systemd/system/$connekt"
fi
systemctl daemon-reload
systemctl enable litekernx.service
if [ -x "$lib/lkx-connektd" ]; then
    systemctl enable "$connekt"
fi
systemctl disable getty@tty1.service     # (FALLBACK=login: still started if LiteKern X fails)

# No boot menu and few messages. Hold Shift, or tap Esc, to get the menu.
grub=/etc/default/grub
[ -e "$grub.before-litekernx" ] || cp "$grub" "$grub.before-litekernx"
sed -i -e '/^GRUB_TIMEOUT=/d' -e '/^GRUB_TIMEOUT_STYLE=/d' -e '/^GRUB_CMDLINE_LINUX_DEFAULT=/d' "$grub"
# "splash" shows the boot screen, if linux/debian/bootsplash/ installed it.
splash=
[ -d /usr/share/plymouth/themes/litekernx ] && splash=" splash"
cat >> "$grub" <<EOF
GRUB_TIMEOUT=1
GRUB_TIMEOUT_STYLE=hidden
GRUB_CMDLINE_LINUX_DEFAULT="quiet loglevel=3 vt.global_cursor_default=0$splash"
EOF
update-grub
echo "done: restart to start straight into LiteKern X"
