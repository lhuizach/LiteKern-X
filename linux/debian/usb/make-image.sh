#!/bin/sh
# Make a disk image of Debian that starts straight into LiteKern X, to flash to
# a USB stick (docs/DEBIAN-PLAN.md, "Stage 4"). Run as root on Debian 12 i386,
# after building with WAYLAND=1 KEYBOARD=qwerty. Needs the "debootstrap"
# package; downloads Debian from debian.org, signatures checked.
#
#   sh linux/debian/usb/make-image.sh OUT.img
#
# The image's keyboard is French AZERTY, as on the owner's Eee PC; for US
# QWERTY, put KEYBOARD=qwerty before "sh".
#
# It writes only to OUT.img, through a loop device. It never writes to a real
# disk or stick: flashing is a separate step, done by whoever owns the stick.
#
# The desktop runs without root (docs/DEBIAN-PLAN.md, "Taking the shell off
# root"). No account has a password and there's no SSH server: if it can't stay
# running, the screen shows its log and nothing more. The stick isn't
# encrypted, so whoever holds it holds what's on it.
set -eu

out=${1:-}
size=2G
keyboard=${KEYBOARD:-azerty}
mirror=http://deb.debian.org/debian
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../../.." && pwd)
[ "$(id -u)" = 0 ] || { echo "run as root" >&2; exit 1; }
[ -n "$out" ] || { echo "usage: $0 OUT.img" >&2; exit 1; }
[ ! -e "$out" ] || { echo "$out is already there: not replacing it" >&2; exit 1; }
command -v debootstrap >/dev/null || { echo "install debootstrap first" >&2; exit 1; }
command -v grub-install >/dev/null || { echo "grub-install is missing (grub-pc-bin)" >&2; exit 1; }
[ -x "$repo/build-linux-wayland/lkx-shell" ] || { echo "build it first (WAYLAND=1)" >&2; exit 1; }

work=$(mktemp -d /var/tmp/lkx-usb.XXXXXX)
root=$work/root
loop=
cleanup() {
    for m in dev/pts dev proc sys; do
        mountpoint -q "$root/$m" && umount "$root/$m"
    done
    mountpoint -q "$root" && umount "$root"
    [ -z "$loop" ] || losetup -d "$loop"
    rm -rf --one-file-system "$work"
}
trap cleanup EXIT
trap 'exit 1' INT TERM

# A new LiteKern X disk, with nobody's files or settings on it.
# FAT_MB: the area for files and settings, which the Makefile leaves out when
# building anywhere but build/. Without it nothing is kept. 256: room for
# files that arrive through LiteConnekt, which can be 64 MB each.
( cd "$repo" && make -s BUILD="$work/disk" EXTRA_APPS= FAT_MB=256 KEYBOARD="$keyboard" "$work/disk/litekernx.img" )
[ "$(stat -c %s "$work/disk/litekernx.img")" -gt $((256 * 1024 * 1024)) ] ||
    { echo "the new LiteKern X disk has no area for files" >&2; exit 1; }

truncate -s "$size" "$out"
echo 'start=2048, type=83, bootable' | sfdisk -q --label dos "$out"
loop=$(losetup -fP --show "$out")
mkfs.ext4 -q -L litekernx "${loop}p1"
mkdir -p "$root"
mount "${loop}p1" "$root"

debootstrap --arch=i386 --variant=minbase --components=main,non-free-firmware \
    --keyring=/usr/share/keyrings/debian-archive-keyring.gpg bookworm "$root" "$mirror"

cat > "$root/etc/apt/sources.list" <<EOF
deb $mirror bookworm main non-free-firmware
deb http://security.debian.org/debian-security bookworm-security main non-free-firmware
deb $mirror bookworm-updates main non-free-firmware
EOF

mount -t proc proc "$root/proc"
mount -t sysfs sysfs "$root/sys"
mount --bind /dev "$root/dev"
mount --bind /dev/pts "$root/dev/pts"
# Nothing may start a service while packages are installed here.
printf '#!/bin/sh\nexit 101\n' > "$root/usr/sbin/policy-rc.d"
chmod 755 "$root/usr/sbin/policy-rc.d"
cp /etc/resolv.conf "$root/etc/resolv.conf"
inside() { chroot "$root" /usr/bin/env -i PATH=/usr/sbin:/usr/bin:/sbin:/bin HOME=/root \
    DEBIAN_FRONTEND=noninteractive LC_ALL=C "$@"; }

# GRUB is put on the image below, not on a disk its package asks about.
echo 'grub-pc grub-pc/install_devices_empty boolean true' | inside debconf-set-selections
inside apt-get -q update
inside apt-get -q -y upgrade
inside apt-get -q -y --no-install-recommends install \
    $(sed 's/#.*//' "$here/packages.txt" | tr -d '\r') '?priority(required)'

# debootstrap copies the building machine's name: give it its own.
echo litekernx > "$root/etc/hostname"
printf '127.0.0.1\tlocalhost\n127.0.1.1\tlitekernx\n' > "$root/etc/hosts"
printf 'auto lo\niface lo inet loopback\n' > "$root/etc/network/interfaces"
echo "UUID=$(blkid -s UUID -o value "${loop}p1") / ext4 errors=remount-ro,noatime 0 1" > "$root/etc/fstab"
echo 'RESUME=none' > "$root/etc/initramfs-tools/conf.d/resume"
install -d "$root/var/log/journal"     # keeps the logs, to see what went wrong

# LiteKern X itself.
dest=$root/opt/litekernx
install -d "$dest/assets" "$dest/linux"
cp -a "$repo/build-linux-wayland" "$dest/"
rm -rf "$dest/build-linux-wayland/kernel"
cp "$repo/assets/logo.png" "$dest/assets/"
cp -a "$repo/linux/debian" "$dest/linux/"
find "$dest/linux" -type f ! -name '*.png' -exec sed -i 's/\r$//' {} +
chown -R 0:0 "$dest"
chmod -R go-w "$dest"

[ -e "$root/etc/default/grub" ] || cp "$root/usr/share/grub/default/grub" "$root/etc/default/grub"
cp "$work/disk/litekernx.img" "$root/root/first-disk.img"
# FALLBACK=screen: nobody has a password, so a failed start shows the log and
# offers no login (to anyone).
inside KEYBOARD="$keyboard" FALLBACK=screen sh /opt/litekernx/linux/debian/autostart/install.sh /root/first-disk.img
inside sh /opt/litekernx/linux/debian/bootsplash/install.sh      # keeps both choices
rm "$root/root/first-disk.img"
rm -rf "$dest/build-linux-wayland"      # installed: in /usr/local/lib/litekernx

# On the stick, LiteKern X runs the network (Settings, Network), so Debian's
# own Wi-Fi service stays off. Before the shell starts: the network cards'
# drivers are waited for, and what an earlier shell left running is stopped.
install -d "$root/etc/systemd/system/litekernx.service.d"
cat > "$root/etc/systemd/system/litekernx.service.d/network.conf" <<'EOF'
[Service]
Environment=LKX_NETWORK=1
Environment=LKX_OWN_BACKLIGHT=1
ExecStartPre=-/usr/bin/udevadm settle --timeout=15
ExecStartPre=-/usr/bin/busybox killall wpa_supplicant udhcpc
EOF
inside systemctl mask wpa_supplicant.service

# Installing on a USB stick is very slow while dpkg waits for each file to reach
# it. This stops the waiting (about 7 times faster on a slowed disk in a VM).
# The price: power lost or the computer forced off during an installation is
# likelier to leave the system broken.
echo force-unsafe-io > "$root/etc/dpkg/dpkg.cfg.d/litekernx-usb"

# For a PC's BIOS, which the Eee PC has: in the image's first sectors.
grub-install --target=i386-pc --boot-directory="$root/boot" "$loop"

inside apt-get -q clean
rm -f "$root/usr/sbin/policy-rc.d" "$root/etc/resolv.conf"
: > "$root/etc/resolv.conf"
: > "$root/etc/machine-id"             # made anew when it first starts
rm -f "$root/var/lib/dbus/machine-id" "$root"/var/log/*.log "$root"/var/log/apt/*.log

if grep -q 'root=/dev/loop' "$root/boot/grub/grub.cfg"; then
    echo "the boot menu names the loop device, not the disk: it would not start" >&2
    exit 1
fi
df -h "$root" | tail -1
sync
echo "done: $out"
