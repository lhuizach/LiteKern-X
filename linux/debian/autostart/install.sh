#!/bin/sh
# Make this Debian start straight into LiteKern X: no GRUB menu, no Debian
# login. Run as root on Debian, after building with WAYLAND=1:
#
#   sh linux/debian/autostart/install.sh DISK.img
#
# The keyboard is US QWERTY; for French AZERTY, put KEYBOARD=azerty before "sh".
# Run again, it keeps the layout already installed unless KEYBOARD says another.
#
# DISK.img becomes LiteKern X's disk (its files, users and settings), copied to
# /var/lib/lkx-desktop/disk.img. A disk already there is kept, never replaced.
#
# To undo:  systemctl disable litekernx && systemctl enable getty@tty1
#           restore /etc/default/grub.before-litekernx, then update-grub
set -eu

repo=$(cd "$(dirname "$0")/../../.." && pwd)
dir=/var/lib/lkx-desktop
[ "$(id -u)" = 0 ] || { echo "run as root" >&2; exit 1; }
[ -x "$repo/build-linux-wayland/lkx-shell" ] || { echo "build it first (WAYLAND=1)" >&2; exit 1; }

install -d -m 700 "$dir"
if [ -e "$dir/disk.img" ]; then
    echo "keeping the disk already in $dir"
else
    [ -f "${1:-}" ] || { echo "usage: $0 DISK.img" >&2; exit 1; }
    cp "$1" "$dir/disk.img.new"
    chmod 600 "$dir/disk.img.new"
    mv "$dir/disk.img.new" "$dir/disk.img"
fi

service=/etc/systemd/system/litekernx.service
keyboard=${KEYBOARD:-$(sed -n 's/^ExecStart=.*--keyboard \([a-z]*\).*/\1/p' "$service" 2>/dev/null || true)}
keyboard=${keyboard:-qwerty}
case $keyboard in azerty|qwerty) ;; *) echo "KEYBOARD is azerty or qwerty" >&2; exit 1 ;; esac
sed -e "s|@REPO@|$repo|g" -e "s|@KEYBOARD@|$keyboard|g" "$repo/linux/debian/autostart/litekernx.service" |
    tr -d '\r' > "$service"
systemctl daemon-reload
systemctl enable litekernx.service
systemctl disable getty@tty1.service     # still started if LiteKern X fails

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
