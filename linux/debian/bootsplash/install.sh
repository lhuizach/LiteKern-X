#!/bin/sh
# A graphical boot screen: LiteKern X's logo and loader from just after Linux
# starts until the desktop. Run as root on Debian, after
# linux/debian/autostart/install.sh, with the "plymouth" package installed:
#
#   sh linux/debian/bootsplash/install.sh
#
# Esc during startup shows the messages behind it.
#
# To undo:  cp /etc/grub.d/10_linux.before-litekernx /etc/grub.d/10_linux
#           remove " splash" from GRUB_CMDLINE_LINUX_DEFAULT in /etc/default/grub
#           rm /etc/initramfs-tools/conf.d/litekernx-bootsplash
#           plymouth-set-default-theme text; update-initramfs -u; update-grub
set -eu

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../../.." && pwd)
theme=/usr/share/plymouth/themes/litekernx
[ "$(id -u)" = 0 ] || { echo "run as root" >&2; exit 1; }
command -v plymouth-set-default-theme >/dev/null || { echo "install the plymouth package first" >&2; exit 1; }
ls /usr/lib/*/plymouth/script.so >/dev/null 2>&1 || { echo "Plymouth's script plugin is missing" >&2; exit 1; }

install -d "$theme"
for f in litekernx.plymouth litekernx.script; do
    tr -d '\r' < "$here/$f" > "$theme/$f"
done
cp "$here/dot.png" "$theme/dot.png"
cp "$repo/assets/logo.png" "$theme/logo.png"

# The graphics driver in the early startup files, so the screen comes early.
echo "FRAMEBUFFER=y" > /etc/initramfs-tools/conf.d/litekernx-bootsplash

# GRUB's "Loading Linux ..." lines, which nothing else turns off.
menu=/etc/grub.d/10_linux
[ -e "$menu.before-litekernx" ] || cp "$menu" "$menu.before-litekernx"
sed -i '/^[[:space:]]*echo[[:space:]]*.\$(echo "\$message" | grub_quote)./d' "$menu"
chmod 755 "$menu"
chmod 644 "$menu.before-litekernx"      # kept, but not run by update-grub

plymouth-set-default-theme litekernx
update-initramfs -u
# Adds "splash" to the startup line, now the theme is there, and runs update-grub.
sh "$repo/linux/debian/autostart/install.sh"
echo "done: restart to see it"
