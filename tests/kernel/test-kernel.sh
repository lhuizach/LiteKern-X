#!/usr/bin/env bash
# LiteKern X — kernel entry tests. Boots the real image in the headless VM and
# checks the boot log; boots a self-test build that faults on purpose and
# checks the exception is caught and reported.
#
# The kernel never exits QEMU itself (it has no business poking a debug port
# on real hardware), so each boot runs until a line matches, then is killed.
#
# Usage: bash tests/kernel/test-kernel.sh   (or: make test-kernel)
set -uo pipefail
cd "$(dirname "$0")/../.."

failures=0
# QEMU types by key position, US-style: the test builds use the US layout.
export KEYBOARD=qwerty

selftest_src=tests/kernel/selftest_drivers.c
make -s build/litekernx.img >/dev/null || exit 1
# Only test builds log key presses (kernel/apps.h): the keyboard, Log app and
# screen saver tests read those lines.
KEYLOG=EXTRA_CFLAGS=-DLKX_LOG_KEYS
make -s BUILD=build/test-keylog FAT_MB=64 $KEYLOG build/test-keylog/litekernx.img >/dev/null || exit 1
make -s BUILD=build/test-fault EXTRA_CFLAGS=-DLKX_SELFTEST_FAULT build/test-fault/litekernx.img >/dev/null || exit 1
make -s BUILD=build/test-drivers EXTRA_CFLAGS=-DLKX_SELFTEST_DRIVERS EXTRA_KERNEL_SRCS=$selftest_src \
    build/test-drivers/litekernx.img >/dev/null || exit 1
make -s BUILD=build/test-bad-driver "EXTRA_CFLAGS=-DLKX_SELFTEST_DRIVERS -DLKX_SELFTEST_BAD_DRIVER" \
    EXTRA_KERNEL_SRCS=$selftest_src build/test-bad-driver/litekernx.img >/dev/null || exit 1
make -s BUILD=build/test-user EXTRA_CFLAGS=-DLKX_SELFTEST_USER \
    "EXTRA_KERNEL_SRCS=tests/kernel/selftest_user.c tests/kernel/user_programs.asm" \
    build/test-user/litekernx.img >/dev/null || exit 1
make -s BUILD=build/test-kernel-null EXTRA_CFLAGS=-DLKX_SELFTEST_KERNEL_NULL \
    build/test-kernel-null/litekernx.img >/dev/null || exit 1
make -s BUILD=build/test-kernel-wp EXTRA_CFLAGS=-DLKX_SELFTEST_KERNEL_WP \
    build/test-kernel-wp/litekernx.img >/dev/null || exit 1
make -s BUILD=build/diag-vbios EXTRA_CFLAGS=-DLKX_DIAG_VBIOS build/diag-vbios/litekernx.img \
    >/dev/null || exit 1
make -s BUILD=build/test-gfx EXTRA_CFLAGS=-DLKX_SELFTEST_GFX EXTRA_KERNEL_SRCS=tests/kernel/selftest_gfx.c \
    build/test-gfx/litekernx.img >/dev/null || exit 1
make -s BUILD=build/test-wm EXTRA_CFLAGS=-DLKX_SELFTEST_WM EXTRA_KERNEL_SRCS=tests/kernel/selftest_wm.c \
    build/test-wm/litekernx.img >/dev/null || exit 1
# A kernel whose packed wallpaper has one byte damaged: it must notice (the
# checksum, or inflate's own checks) and fall back to the plain colour.
rm -f build/test-wallpaper-bad/gen/wallpapers/crossing.lkxw     # fresh each run: flipping twice undoes it
make -s BUILD=build/test-wallpaper-bad build/test-wallpaper-bad/gen/wallpapers/crossing.lkxw >/dev/null || exit 1
python3 -c "
import sys; p = sys.argv[1]; d = bytearray(open(p, 'rb').read())
d[len(d) // 2] ^= 0x5a; open(p, 'wb').write(bytes(d))" build/test-wallpaper-bad/gen/wallpapers/crossing.lkxw
make -s BUILD=build/test-wallpaper-bad build/test-wallpaper-bad/litekernx.img >/dev/null || exit 1
make -s BUILD=build/test-disk EXTRA_CFLAGS=-DLKX_SELFTEST_DISK \
    EXTRA_KERNEL_SRCS=tests/kernel/selftest_disk.c build/test-disk/litekernx.img >/dev/null || exit 1
rm -f build/test-apps/litekernx.img build/test-apps/stage1.bin     # FAT_MB isn't a make dependency
make -s BUILD=build/test-apps FAT_MB=64 "EXTRA_APPS=tests/apps/crash tests/apps/badcalls tests/apps/hang" \
    build/test-apps/litekernx.img >/dev/null || exit 1
make -s BUILD=build/test-saver-keylog SCREENSAVER=2 $KEYLOG build/test-saver-keylog/litekernx.img >/dev/null || exit 1
make -s BUILD=build/test-azerty KEYBOARD=azerty $KEYLOG build/test-azerty/litekernx.img >/dev/null || exit 1
make -s BUILD=build/test-widgets EXTRA_CFLAGS=-DLKX_SELFTEST_WIDGETS \
    EXTRA_KERNEL_SRCS=tests/kernel/selftest_widgets.c build/test-widgets/litekernx.img >/dev/null || exit 1
make -s BUILD=build/test-fakeec EXTRA_CFLAGS=-DLKX_FAKE_EC build/test-fakeec/litekernx.img >/dev/null || exit 1
# The hardware probe's test ACPI table and a blank second disk (for SMART).
mkdir -p build/test-probe
python3 tests/kernel/make-probe-ssdt.py build/test-probe/ssdt.aml || exit 1
rm -f build/test-probe/disk.img
truncate -s 64M build/test-probe/disk.img

# The 1024x600 video BIOS patch, tested on QEMU's q35 (945-style PAM registers)
# with a video BIOS carrying the EeePC's Intel mode table. SeaBIOS on q35
# boots through AHCI, which won't read a disk image this small: pad it.
mkdir -p build/test-boot
python3 tests/boot/make-fake-intel-vbios.py /usr/share/seabios/vgabios-stdvga.bin \
    build/test-boot/fake-intel-vgabios.bin >/dev/null || exit 1
cp build/diag-vbios/litekernx.img build/test-boot/diag-1m.img
truncate -s %1M build/test-boot/diag-1m.img

# boot_until IMAGE REGEX SECONDS [EXTRA QEMU ARGS] -> $out holds the serial output
# Once REGEX matches:
#   KEYS="a shift-a ret"  types those keys, then waits for KEYS_DONE (a regex)
#   SCREEN="check ..."    takes a screenshot and appends tests/lib/qemu_monitor.py's
#                         "screen: ..." lines for those checks to $out
boot_until() {
    local img=$1 re=$2 secs=$3 log pid i sock=/tmp/lkx-test-mon-$$.sock
    local shot=build/test-screens/$(basename "$(dirname "$img")").png
    shift 3
    log=$(mktemp)
    rm -f "$sock"
    bash vm/qemu.sh --headless --image "$img" -- -monitor "unix:$sock,server,nowait" "$@" >"$log" 2>&1 &
    pid=$!
    for ((i = 0; i < secs * 10; i++)); do
        grep -Eq "$re" "$log" && break
        kill -0 "$pid" 2>/dev/null || break
        sleep 0.1
    done
    sleep 0.3       # REGEX matched the last expected line; let the rest of the output land
    if [ -n "${KEYS:-}" ]; then
        python3 tests/lib/qemu_monitor.py keys "$sock" $KEYS
        for ((i = 0; i < 50; i++)); do
            grep -Eq "$KEYS_DONE" "$log" && break
            sleep 0.1
        done
        sleep 0.2
    fi
    # Did the guest switch the VM off by itself (ACPI)? Give it 3 s.
    qemu_off=0
    if [ -n "${WAIT_OFF:-}" ]; then
        for ((i = 0; i < 30; i++)); do
            kill -0 "$pid" 2>/dev/null || { qemu_off=1; break; }
            sleep 0.1
        done
    fi
    if [ -n "${SCREEN:-}" ]; then
        mkdir -p build/test-screens
        python3 tests/lib/qemu_monitor.py shot "$sock" "$shot" &&
            screen_out=$(python3 tests/lib/qemu_monitor.py check "$shot" $SCREEN)
    fi
    kill "$pid" 2>/dev/null
    wait "$pid" 2>/dev/null
    out=$(tr -d '\r' <"$log" | grep -v '^qemu-system-i386: terminating')
    [ -n "${SCREEN:-}" ] && out+=$'\n'"${screen_out:-screen: no screenshot}"
    rm -f "$log" "$sock"
}

NAVY=1e3a5f TEXT=c8d0dc RED=801010 WHITE=ffffff

# The shell's layout on QEMU's 1024x768 screen, worked out like
# kernel/desktop.c does, so adding an app doesn't move every test. The pointer
# starts at the centre, 512,384.
#   dock_x I N: the centre of dock item I of N pinned apps (Show Apps is item
#     N), with no other app open: the dock is Files, Log, Show Apps
#   grid_x I N: of app I in the app menu (one row, y 311-415; centre 363).
#     Its order: Files, Calculator, Settings, Hardware Probe, Log
#   win_close W H: the close button of a W x H window, which opens centred
#     below the 30 px top bar (kernel/wm.c); win_xy W H: its top-left corner
dock_x() { echo $(( (1024 - (($2 + 1) * 60 + 16)) / 2 + 38 + $1 * 60 )); }
grid_x() { echo $(( (1024 - $2 * 112) / 2 + 56 + $1 * 112 )); }
# Tile $1 of $2 when they may wrap: 8 a row (kernel/desktop.c tile_rect), rows centred.
grid_xy() {
    local row=$(( $1 / 8 )) rows=$(( ($2 + 7) / 8 )) in_row=$(( $2 - $1 / 8 * 8 ))
    [ "$in_row" -gt 8 ] && in_row=8
    echo "$(( (1024 - in_row * 112) / 2 + 56 + $1 % 8 * 112 )) $(( GRID_Y - (rows - 1) * 52 + row * 104 ))"
}
win_xy() { echo "$(( (1024 - $1) / 2 )) $(( 30 + (738 - $2) / 2 ))"; }
win_close() { set -- $(( (1024 - $1) / 2 + $1 - 24 )) $(( 30 + (738 - $2) / 2 + 24 )); echo "$1 $2"; }
NAPPS=$(( $(ls -d apps/*/ | wc -l) + 1 ))      # the apps/ folders, then Log
FILES_X=$(dock_x 0 2) LOG_X=$(dock_x 1 2) SHOWAPPS_X=$(dock_x 2 2) DOCK_Y=728 GRID_Y=363
CALC_TILE=$(grid_x 1 "$NAPPS") SETTINGS_TILE=$(grid_x 2 "$NAPPS") PROBE_TILE=$(grid_x 3 "$NAPPS")
LOG_TILE=$(grid_x $((NAPPS - 1)) "$NAPPS")     # Log is always last
FILES_ICON="$((FILES_X - 30)),698,$((FILES_X + 30)),758"      # the folder icon in the dock
FILES_BLUE=63a0e9                                             # its front (assets/icons/files.png)
FILES_CLOSE=$(win_close 760 500) LOG_CLOSE=$(win_close 760 480)
CALC_CLOSE=$(win_close 420 548) SETTINGS_CLOSE=$(win_close 944 552) PROBE_CLOSE=$(win_close 1000 560)
BLOCKSMITH_TILE=$(grid_x 4 "$NAPPS") BLOCKSMITH_CLOSE=$(win_close 1024 570)

# Pointer paths: absolute positions turned into the relative moves QEMU sends.
#   path; go X Y; click; key a b; ... then KEYS="$P"
path() { PX=512 PY=384 P=""; }
go() { P+=" move:$(( $1 - PX )),$(( $2 - PY ))"; PX=$1 PY=$2; }
click() { P+=" press:1 release"; }
add() { P+=" $*"; }
# The desktop's bottom-right corner: the wallpaper's bottom edge colour (the
# 1024x600 image is centred on QEMU's 1024x768 screen). PLAIN: no wallpaper.
DESKTOP=$(sed -n 's/^bottom=//p' build/gen/wallpapers/crossing.lkxw.txt) PLAIN=202634

# check NAME: all remaining args are regexes that must each match a line;
# a regex prefixed with ! must match no line.
check() {
    local name=$1 re ok=1
    shift
    for re in "$@"; do
        if [ "${re:0:1}" = "!" ]; then
            grep -Eq "${re:1}" <<<"$out" && ok=0
        else
            grep -Eq "$re" <<<"$out" || ok=0
        fi
    done
    if [ $ok -eq 1 ]; then
        echo "PASS  $name"
    else
        echo "FAIL  $name"
        failures=$((failures + 1))
    fi
    sed '/^$/d; s/^/      /' <<<"$out"
}

# Last line of a full boot / of the driver self-test / of a panic. Anchored to
# the end of the line so a half-written line doesn't count.
done_re='^desktop: ready.?$|^PANIC: .*\).?$'
selftest_done_re='^selftest: drivers [0-9]+/[0-9]+ passed.?$|^PANIC: .*\).?$'
user_done_re='^selftest: user [0-9]+/[0-9]+ passed.?$|^PANIC: .*[0-9a-f)].?$'
panic_re='^PANIC: .*[0-9a-f)].?$'

SCREEN="corner= has=$WHITE@0,0,120,30 has=$FILES_BLUE@$FILES_ICON" boot_until build/litekernx.img "$done_re" 20
check "boots to ready with per-phase timing" \
    '^LiteKern X$' \
    '^\[boot\] tsc=[0-9]+ MHz' \
    '^\[boot\] t=[0-9]+ phase=bootloader dt=[0-9]+$' \
    '^\[boot\] t=[0-9]+ phase=vbe dt=[0-9]+$' \
    '^\[boot\] t=[0-9]+ phase=kernel_early dt=[0-9]+$' \
    '^\[boot\] t=[0-9]+ phase=paging dt=[0-9]+$' \
    '^\[boot\] t=[0-9]+ phase=pci dt=[0-9]+$' \
    '^\[boot\] t=[0-9]+ phase=drivers dt=[0-9]+$' \
    '^\[boot\] t=[0-9]+ phase=first_frame dt=[0-9]+$' \
    '^\[boot\] ready t=[0-9]+$' \
    '!PANIC|exception'

check "reports the BIOS memory map and display mode" \
    '^mem 0x0000000000000000-0x[0-9a-f]{16} usable$' \
    '^mem 0x0000000000100000-0x[0-9a-f]{16} usable$' \
    '^mem: 10[0-9]{2} MiB usable in [0-9]+ regions$' \
    '^fb 1024x768x32 pitch=4096 at 0x[0-9a-f]{8}$' \
    "^vbe: VBE 3\.0, 'SeaBIOS VBE\(C\) 2011', 16384 KiB, [0-9]+ modes seen; 32 bpp LFB:.* 800x600 1024x768" \
    '!vbe: patched|vbe: WARNING'

check "turns on paging with the planned layout" \
    '^mm: paging on; null page unmapped; kernel code read-only 0x00100000-0x[0-9a-f]{8}$' \
    '^mm: RAM identity-mapped to 0x40000000; user space 0x80000000-0xbfffffff$' \
    '^mm: framebuffer mapped 0xfd000000-' \
    '^mm: [0-9]+ MiB free of [0-9]+ MiB managed$'

check "enumerates QEMU's PCI devices" \
    '^pci 00:00\.0 8086:1237 class 06\.00\.00 rev [0-9a-f]{2} host bridge$' \
    '^pci 00:01\.0 8086:7000 class 06\.01\.00 rev [0-9a-f]{2} ISA bridge$' \
    '^pci 00:01\.1 8086:7010 class 01\.01\.80 rev [0-9a-f]{2} IDE controller$' \
    '^pci 00:02\.0 1234:1111 class 03\.00\.00 rev [0-9a-f]{2} VGA controller$' \
    '^pci: [0-9]+ devices on 1 buses$'

check "binds the drivers (COM1, display, keyboard, touchpad, clock, disks)" \
    '^dev com1 driver=uart16550 bound$' \
    '^dev fb0 driver=vbefb bound$' \
    '^dev kbd0 driver=ps2kbd bound$' \
    '^dev mouse0 driver=ps2mouse bound$' \
    '^dev rtc0 driver=cmos-rtc bound$' \
    '^dev boot0 driver=bios-disk bound$' \
    '^ata0: no internal disk \(only the one we booted from\)$' \
    '^drivers: 8 registered, 6 devices bound, 1 failed; [0-9]+ PCI devices without a driver$' \
    '^ec0: no embedded controller in the ACPI tables$'

# docs/BOOT-BUDGET.md: <= 5 s from stage 1 to the desktop (QEMU here; the
# EeePC numbers are what count).
t_desktop=$(grep -m1 '^\[boot\] desktop t=' <<<"$out" | sed 's/.*t=//')
if [ -n "$t_desktop" ] && [ "$t_desktop" -le 5000 ]; then
    out+=$'\n'"budget: desktop within 5 s"
else
    out+=$'\n'"budget: OVER (${t_desktop:-?} ms)"
fi
check "boots to the desktop (top bar, dock, wallpaper) within the 5 s budget" \
    '^budget: desktop within 5 s$' \
    '^console: 128x48 characters, video BIOS font at 0x[0-9a-f]{5}$' \
    '^splash: logo$' \
    '^ramdisk: [0-9]+ files, [0-9]+ KB, index read in [0-9]+ ms$' \
    '^wallpaper: crossing, 1024x600, [0-9]+ KB packed, unpacked and checked in [0-9]+ ms$' \
    '^lkx: Files \(apps/files/files\.lkx, [0-9]+ KB\)$' \
    "^screen: corner $DESKTOP$" \
    "^screen: has $WHITE in 0,0,120,30: yes$" \
    "^screen: has $FILES_BLUE in $FILES_ICON: yes$" \
    '^fb0: write-combining on \(MTRR 0xfd000000-0xfd3fffff\)$'

SCREEN="corner= has=ffffff@16,16,200,32 has=e8a33d@376,48,428,88 has=48a6e8@16,110,500,290" \
    boot_until build/test-gfx/litekernx.img '^selftest: gfx [0-9]+/[0-9]+ passed.?$|^PANIC: .*[0-9a-f)].?$' 20
check "rendering pipeline: primitives, clipping, damage, present (+ pattern on screen)" \
    '^selftest: gfx ([0-9]+)/\1 passed$' \
    '^gfx: bench 1024x768: ' \
    "^screen: corner $NAVY$" \
    '^screen: has ffffff in 16,16,200,32: yes$' \
    '^screen: has e8a33d in 376,48,428,88: yes$' \
    '^screen: has 48a6e8 in 16,110,500,290: yes$' \
    '!selftest: FAIL|PANIC'

QEMU_MACHINE=q35 boot_until build/test-boot/diag-1m.img "$done_re" 20 \
    -vga none -device VGA,romfile=build/test-boot/fake-intel-vgabios.bin
check "patches an Intel video BIOS mode table to 1024x600 (q35, EeePC table)" \
    '^vbe: patched the Intel video BIOS: mode 0x5c is now 1024x600 \(panel native\)$' \
    '^ 30/8/9a1a/00  32/8/9a34/00  34/8/9a4e/00  3c/8/9a68/00  5c/32/9a68/00$' \
    '^res \+9a68: 68 5b 00 a8 42 58 3c 20 ' \
    '^    t1 1024x600 ' \
    '^    t1 800x600 ' \
    '^diag: host 8086:29c0 pam 90-96 = 10 11 11 ' \
    '!vbe: WARNING|PANIC'

KEYS="a shift-a caps_lock b caps_lock 1 shift-1 ret up left ctrl-c esc backspace" \
KEYS_DONE='^kbd: key 0x00e ascii 0x08' \
    boot_until build/test-keylog/litekernx.img "$done_re" 20
check "keyboard: IRQ-driven key events decoded (shift, caps lock, ctrl, E0 keys)" \
    "^kbd: key 0x01e 'a'$" \
    "^kbd: key 0x02a mods 0x1$" \
    "^kbd: key 0x01e 'A' mods 0x1$" \
    "^kbd: key 0x030 'B' mods 0x8$" \
    "^kbd: key 0x002 '1'$" \
    "^kbd: key 0x002 '!' mods 0x1$" \
    '^kbd: key 0x01c ascii 0x0a$' \
    '^kbd: key 0x148$' \
    '^kbd: key 0x14b$' \
    '^kbd: key 0x02e ascii 0x03 mods 0x2$' \
    '^kbd: key 0x001 ascii 0x1b$' \
    '^kbd: key 0x00e ascii 0x08$' \
    '!PANIC'

# The French layout (the build's default; KEYBOARD=azerty): the keys QEMU
# calls q, 1, Shift+1, AltGr+0, m, ; and Shift+; type a & 1 @ , m M.
KEYS="q 1 shift-1 alt_r-0 m semicolon shift-semicolon" KEYS_DONE="^kbd: key 0x027 'M'" \
    boot_until build/test-azerty/litekernx.img "$done_re" 20
check "keyboard: the AZERTY layout (shift, AltGr)" \
    '^kbd: layout azerty$' \
    "^kbd: key 0x010 'a'$" \
    "^kbd: key 0x002 '&'$" \
    "^kbd: key 0x002 '1' mods 0x1$" \
    "^kbd: key 0x00b '@' mods 0x4$" \
    "^kbd: key 0x032 ','$" \
    "^kbd: key 0x027 'm'$" \
    "^kbd: key 0x027 'M' mods 0x1$" \
    '!PANIC'

KEYS="move:40,30 move:-10,0 press:1 release press:2 release press:4 release move:0,-900 move:5000,0" \
KEYS_DONE='^mouse: \(1023, 0\) buttons ---' \
    boot_until build/litekernx.img "$done_re" 20
check "touchpad: IRQ 12 packets decoded (direction, buttons, clamped at the edges)" \
    '^mouse: \(552, 414\) buttons ---$' \
    '^mouse: \(542, 414\) buttons ---$' \
    '^mouse: \(542, 414\) buttons L--$' \
    '^mouse: \(542, 414\) buttons --R$' \
    '^mouse: \(542, 414\) buttons -M-$' \
    '^mouse: \(1023, 0\) buttons ---$' \
    '!PANIC'

BLACK=000000
KEYS="move:40,30 move:-10,0" KEYS_DONE='^mouse: \(542, 414\) buttons ---' \
SCREEN="has=$BLACK@542,414,560,440 has=$BLACK@505,380,540,410" \
    boot_until build/litekernx.img "$done_re" 20
check "cursor: the arrow follows the touchpad, nothing left behind" \
    "^screen: has $BLACK in 542,414,560,440: yes$" \
    "^screen: has $BLACK in 505,380,540,410: no$" \
    '!cursor: no|PANIC'

# Window system: the self-test leaves a 760x480 window open, centred; the
# cursor is moved onto its close button and clicked.
SCREEN="has=222226@200,400,800,600 corner=" \
    boot_until build/test-wm/litekernx.img '^selftest: wm [0-9]+/[0-9]+ passed.?$|^PANIC: .*[0-9a-f)].?$' 20
check "window system: floating windows, header bar, buttons, focus, drag, resize, maximise, minimise" \
    '^selftest: wm ([0-9]+)/\1 passed$' \
    '^screen: has 222226 in 200,400,800,600: yes$' \
    '!selftest: FAIL|PANIC'

path; go $(win_close 760 480); click
KEYS="$P" KEYS_DONE='^wm: close' SCREEN="corner=" \
    boot_until build/test-wm/litekernx.img "$done_re" 20
check "window system: clicking the close button closes the window, the desktop comes back" \
    '^wm: close$' \
    "^screen: corner $DESKTOP$" \
    '!PANIC'

# Clicks are logged; the hidden log must not draw over the desktop (it did:
# each logged click scrolled the log onto the screen).
KEYS="move:30,30 press:1 release press:1 release press:1 release" KEYS_DONE='^mouse: \(542, 414\) buttons ---' \
SCREEN="corner= has=$TEXT@0,0,1024,768" \
    boot_until build/litekernx.img "$done_re" 20
check "desktop: logged clicks don't draw the log over it" \
    '^mouse: \(542, 414\) buttons L--$' \
    "^screen: corner $DESKTOP$" \
    "^screen: has $TEXT in 0,0,1024,768: no$" \
    '!PANIC'

# The shell on the 1024x768 screen (positions: see dock_x, grid_x, win_close
# above). Top bar: Home 6-46, power 978-1018; y 3-27. Power menu: Restart
# 844-1012 x 40-74.
path; go "$FILES_X" "$DOCK_Y"; click; add sleep:1; go $FILES_CLOSE; click
KEYS="$P" KEYS_DONE='^desktop: close Files' SCREEN="corner= has=$FILES_BLUE@$FILES_ICON" \
    boot_until build/litekernx.img "$done_re" 20
check "desktop: the dock opens Files (a ring 3 app) in a window; its close button ends it" \
    '^desktop: open Files$' \
    '^wm: open Files at 132,149 760x500$' \
    '^anim: open Files, [0-9]+ frames, [0-9]+ ms, slowest frame [0-9]+ ms$' \
    '^anim: close Files, [0-9]+ frames, [0-9]+ ms, slowest frame [0-9]+ ms$' \
    '^lkx: Files exited \(0\)$' \
    '^desktop: close Files$' \
    "^screen: corner $DESKTOP$" \
    "^screen: has $FILES_BLUE in $FILES_ICON: yes$" \
    '!PANIC'

boot_until build/test-widgets/litekernx.img '^selftest: widgets [0-9]+/[0-9]+ passed.?$|^PANIC: .*[0-9a-f)].?$' 20
check "widgets: button, list, entry, dialog (states, input, results)" \
    '^selftest: widgets ([0-9]+)/\1 passed$' \
    '!selftest: FAIL|PANIC'

# Files on the real FAT32 partition, driven from the keyboard, on a scratch
# copy of the image: Ctrl+N creates, F2 renames (a duplicate name is refused),
# Enter opens a folder, Backspace goes back up, Delete deletes. Afterwards
# Linux's own tools check the partition in the image file.
mkdir -p build/test-files
cp build/litekernx.img build/test-files/disk.img
KEYS="move:$((FILES_X - 512)),344 press:1 release ctrl-n h i ret f2 backspace backspace b y e ret ctrl-n b y e ret esc home ret ctrl-n n e w dot t x t ret backspace home down down delete ret" \
KEYS_DONE='^user: files: delete bye' boot_until build/test-files/disk.img "$done_re" 40
dd if=build/test-files/disk.img of=build/test-files/fat.img bs=512 skip=8192 status=none
out+=$'\n'$(fsck.fat -n build/test-files/fat.img >/dev/null 2>&1 && echo "fsck: clean" || echo "fsck: ERRORS")
out+=$'\n'$(MTOOLS_SKIP_CHECK=1 mdir -/ -b -i build/test-files/fat.img ::/ 2>/dev/null | sed 's/^/mtools: /')
check "Files: create, rename, delete and folders on the FAT32 partition (checked by fsck.fat)" \
    '^storage: boot0 partition at 8192 \(FAT32\): FAT32, read/write$' \
    '^user: files: open Boot disk \(LITEKERNX\)$' \
    '^user: files: create hi$' \
    '^user: files: rename hi -> bye$' \
    '^user: files: open folder Documents$' \
    '^user: files: create new\.txt$' \
    '^user: files: delete bye$' \
    '^fsck: clean$' \
    '^mtools: ::/Documents/new\.txt$' \
    '^mtools: ::/Documents/notes\.txt$' \
    '^mtools: ::/Welcome to LiteKern X\.txt$' \
    '!mtools: ::/(hi|bye)$' \
    '!user: files: create bye|^user: files: .* failed|PANIC'

# The Log app: the log inside its window (760x480, content from 133,206),
# drawn as the console draws it. Home (the key) shows the log's start, with
# the "scrolled back" indicator at the window's right edge.
KEYS="move:$((LOG_X - 512)),344 press:1 release a b c d e f g h i j k l m home" KEYS_DONE="^kbd: key 0x026 'l'" \
SCREEN="has=$TEXT@133,206,400,222 has=$TEXT@600,206,880,222 has=$TEXT@133,222,250,238" \
    boot_until build/test-keylog/litekernx.img "$done_re" 20
check "Log app: the log in a window; Home shows its start with the indicator" \
    '^desktop: open Log$' \
    '^wm: open Log at 132,159 760x480$' \
    "^screen: has $TEXT in 133,206,400,222: no$" \
    "^screen: has $TEXT in 600,206,880,222: yes$" \
    "^screen: has $TEXT in 133,222,250,238: yes$" \
    '!kbd: key 0x147'

path; go "$SHOWAPPS_X" "$DOCK_Y"; click; go "$LOG_TILE" "$GRID_Y"; click
KEYS="$P" KEYS_DONE='^desktop: open Log' boot_until build/litekernx.img "$done_re" 20
check "shell: Show Apps opens the app menu; clicking an app there opens it" \
    '^desktop: app menu open$' \
    '^desktop: open Log$' \
    '!PANIC'

path; go "$FILES_X" "$DOCK_Y"; click; add sleep:1; go 26 15; click
KEYS="$P" KEYS_DONE='^anim: minimise Files' SCREEN="corner=" boot_until build/litekernx.img "$done_re" 20
check "shell: Home shows the desktop (the windows go into the dock)" \
    '^desktop: open Files$' \
    '^desktop: show desktop$' \
    '^desktop: minimise Files$' \
    "^screen: corner $DESKTOP$" \
    '!PANIC|lkx: Files exited'

# Two apps at once (Phase 3 section 6): Files from the dock, Calculator from
# the app menu. Calculator isn't a favourite, so it joins the dock after a
# line while it's open. Minimised (its minimise button), it keeps running:
# its dock icon brings it back, and it still counts. Closed, it leaves the
# dock; Files carries on.
read cx cy < <(win_xy 420 548)
path; go "$FILES_X" "$DOCK_Y"; click; add sleep:1.5
go "$SHOWAPPS_X" "$DOCK_Y"; click; go "$CALC_TILE" "$GRID_Y"; click; add sleep:1.5
go $((cx + 420 - 96)) $((cy + 24)); click; add sleep:1
go 550 "$DOCK_Y"; click; add sleep:1 1 shift-equal 2 ret sleep:0.5
go $CALC_CLOSE; click; add sleep:1.5
KEYS="$P" KEYS_DONE='^lkx: Calculator exited' \
SCREEN="has=$WHITE@444,754,460,758" boot_until build/litekernx.img "$done_re" 30
check "windows: two apps at once; the dock adds Calculator after a line; minimise and restore" \
    '^user: files: open Boot disk \(LITEKERNX\)$' \
    '^user: calculator: open$' \
    '^dock: Files Log \| Calculator Show Apps$' \
    '^desktop: minimise Calculator$' \
    '^anim: minimise Calculator, ' \
    '^desktop: restore Calculator$' \
    '^user: calculator: 1 \+ 2 = 3$' \
    '^lkx: Calculator exited \(0\)$' \
    '^dock: Files Log Show Apps$' \
    "^screen: has $WHITE in 444,754,460,758: yes$" \
    '!PANIC|crashed|lkx: Files exited'

# Moving and maximising: Files dragged by its header bar, then maximised with
# a double-click there. A maximised window hides the dock; the bottom edge of
# the screen brings it back.
path; go "$FILES_X" "$DOCK_Y"; click; add sleep:1.5
go 500 170; add press:1; go 520 180; go 560 210; add release sleep:0.5
go 600 210; click; add gap:0.05; click; add gap:0.15 sleep:1.5
KEYS="$P" KEYS_DONE='^anim: maximise Files' SCREEN="has=222226@500,735,524,745" \
    boot_until build/litekernx.img "$done_re" 30
check "windows: dragged by the header bar; double-click maximises; the dock hides" \
    '^wm: Boot disk \(LITEKERNX\) moved to 192,189$' \
    '^desktop: maximise Files$' \
    "^screen: has 222226 in 500,735,524,745: yes$" \
    '!PANIC'

path; go "$FILES_X" "$DOCK_Y"; click; add sleep:1.5
go $((FILES_X + 300)) 160; click; add gap:0.05; click; add gap:0.15 sleep:1.5
go 512 767; add sleep:1.5
KEYS="$P" KEYS_DONE='^dock: shown \(bottom edge\)' SCREEN="has=$FILES_BLUE@$FILES_ICON" \
    boot_until build/litekernx.img "$done_re" 30
check "windows: over a maximised window, the bottom edge brings the dock back" \
    '^desktop: maximise Files$' \
    '^dock: shown \(bottom edge\)$' \
    "^screen: has $FILES_BLUE in $FILES_ICON: yes$" \
    '!PANIC'

# Settings (Appearance), from the app menu, laid out like
# apps/settings/settings.c in its 944x552 window (content from 41,170): the
# Light card (y 218-338), Right = the next accent, the "None" background
# (y 510-604), first in the row of wallpapers. The window must turn light at
# once (window_bg fafafb), and the kernel logs each change. Settings are
# saved to the disk (kernel/settings.h), so this runs on a scratch copy.
mkdir -p build/test-settings
cp build/litekernx.img build/test-settings/disk.img
cp build/litekernx.img build/test-settings/saver.img
nwall=$(ls assets/wallpapers/*.png | grep -vc -- '-light\.png$')
row_w=$(( (nwall + 1) * 160 + nwall * 24 )); [ "$row_w" -lt 424 ] && row_w=424
sx0=$(( 41 + (942 - row_w) / 2 )); light_x=$((sx0 + 324)); none_x=$((sx0 + 80))
path; go "$SHOWAPPS_X" "$DOCK_Y"; click; go "$SETTINGS_TILE" "$GRID_Y"; click; add sleep:1.5
go "$light_x" 278; click; add sleep:0.5 right sleep:0.3; go "$none_x" 557; click; add sleep:0.5
KEYS="$P" KEYS_DONE='^appearance: light, accent teal, wallpaper none' SCREEN="has=fafafb@60,300,240,600" \
    boot_until build/test-settings/disk.img "$done_re" 30
check "Settings: style, accent and background change at once" \
    '^settings: none saved yet: the build.s defaults$' \
    '^user: settings: open$' \
    '^appearance: light, accent blue, wallpaper crossing$' \
    '^wallpaper: crossing, 1024x600, [0-9]+ KB packed' \
    '^appearance: light, accent teal, wallpaper crossing$' \
    '^appearance: light, accent teal, wallpaper none$' \
    '^settings: saved$' \
    '^screen: has fafafb in 60,300,240,600: yes$' \
    '!PANIC|settings: couldn.t'

# ...and they're still so after a restart: the same disk starts light,
# teal, with no wallpaper (the light style's plain desktop colour, c8ccd6).
SCREEN="corner=" boot_until build/test-settings/disk.img "$done_re" 20
check "settings: kept across a restart" \
    '^settings: loaded: light, accent teal, wallpaper none, screen saver 300 s$' \
    '^wallpaper: none \(plain colour\)$' \
    '^screen: corner c8ccd6$' \
    '!PANIC'

# Settings' Screen Saver choices, to the right of the style cards (from x
# 536, y 219; 120x34 pills, 3 a row): "1 min" sets the idle time, Preview
# shows it at once, and moving the pointer ends it.
path; go "$SHOWAPPS_X" "$DOCK_Y"; click; go "$SETTINGS_TILE" "$GRID_Y"; click; add sleep:1.5
go 728 236; click; add sleep:0.5; go 596 324; click; add sleep:1.5; go 600 400; add sleep:0.5
KEYS="$P" KEYS_DONE='^screensaver: off' boot_until build/test-settings/saver.img "$done_re" 30
check "Settings: the screen saver's idle time, and a preview" \
    '^user: settings: screen saver 1 min$' \
    '^appearance: screen saver after 60 s$' \
    '^appearance: screen saver preview$' \
    '^screensaver: on \(idle 0 s\)$' \
    '^screensaver: off after [0-9]+ s: [1-9][0-9]* frames' \
    '!PANIC'

# The hardware probe (kernel/hwprobe.h, apps/probe/), with a test SSDT that
# declares what an Eee PC's tables do (tests/kernel/make-probe-ssdt.py: an EC
# with named fields, a battery, an AC adapter, the ASUS device, a thermal
# zone, P-states) and a second disk for SMART. QEMU has no EC: it's declared,
# but nothing answers, so E (Read EC RAM) shows the EC page with no dialog
# and nothing is read.
path; go "$SHOWAPPS_X" "$DOCK_Y"; click; go "$PROBE_TILE" "$GRID_Y"; click; add sleep:2 e sleep:0.5
KEYS="$P" KEYS_DONE='^user: probe: [0-9]+ items$' boot_until build/litekernx.img "$done_re" 30 \
    -acpitable file=build/test-probe/ssdt.aml \
    -drive file=build/test-probe/disk.img,format=raw,if=ide,index=1
check "Hardware Probe: CPU, firmware, ACPI devices, EC fields, SMART; reads only" \
    '^smbios: 2\.[0-9]+; QEMU Standard PC' \
    '^ec0: \\_SB\.EC0 declared at 0x62/0x66, but nothing answers there$' \
    '^user: probe: open$' \
    '^probe: cpu: Processor: Intel\(R\) Atom\(TM\) CPU N270 ' \
    '^probe: cpu: P-state: 1666 MHz, 2500 mW \[ok\] _PSS\[0\] in the SSDT: control 0xa26' \
    '^probe: acpi: PNP0C0A: \\_SB\.BAT0 \[info\] battery$' \
    '^probe: acpi: Thermal zone: \\_TZ\.TZ00 \[partial\] _CRT 100 C, _PSV 90 C, _HOT \?' \
    '^probe: acpi: Processor: \\_PR\.CPU0 \[info\] ID 1, P_BLK 0x810 \(6 bytes' \
    '^probe: ec: Embedded controller: \\_SB\.EC0 \[error\] declared, but nothing answers' \
    '^probe: ec-field: TAH0: 0x60, 1 byte \[info\] ECOR$' \
    '^probe: ec-field: ACAP: 0x62 bit 3, 1 bit \[info\] ECOR$' \
    '^probe: ec-field: RPM0: 0x93, 2 bytes \[info\] ECOR$' \
    '^probe: disk: SMART: on, read \[ok\]' \
    '^probe: Drive temperature: [0-9]+ C \(SMART\) \[ok\]$' \
    '^probe: Fan control: not possible \[missing\]$' \
    '^probe: Radio and device switches: ASUS device found \[partial\]$' \
    '^user: probe: [0-9]+ items$' \
    '!PANIC|exception|EC RAM read'

# Watch and Stress, on a build with a fake EC (-DLKX_FAKE_EC: the CPU
# temperature climbs 40 to 59 C, the charger toggles every 10 s). W agrees to
# the read, S starts the CPU test, and a second W stops both: it only gets
# through if the app keeps taking input while it's busy (SYS_TIMER_SET must
# let the kernel's loop run between ticks).
path; go "$SHOWAPPS_X" "$DOCK_Y"; click; go "$PROBE_TILE" "$GRID_Y"; click
add sleep:2 w ret sleep:1 s sleep:4 w
KEYS="$P" KEYS_DONE='^user: probe: watch ended after ' boot_until build/test-fakeec/litekernx.img "$done_re" 40 \
    -acpitable file=build/test-probe/ssdt.aml
check "Hardware Probe: Watch and Stress keep the desktop responsive, and stop when asked" \
    '^ec0: .*FAKE \(test build\); read-only$' \
    '^user: probe: EC RAM reads allowed$' \
    '^user: probe: watch started$' \
    '^user: probe: watch 0:0[0-9]  stress started \(4 min, stops at 85 C\)$' \
    '^user: probe: watch byte 0x51 now [0-9]+ min [0-9]+ max [0-9]+ changes [0-9]+$' \
    '^user: probe: watch 0:0[0-9]  watch stopped$' \
    '^user: probe: watch ended after [0-9]+ samples, [0-9]+ bytes changed$' \
    '!PANIC|exception|stopped responding'

# Calculator: sums typed on the keyboard, plus one with its own buttons (the
# keypad's "7" is at column 0, row 1 of its 420x548 window: x 302 + 1 + 26 +
# 42, y 125 + 47 + 24 + 112 + 16 + 66 + 28). Exact decimals; overflow and
# / 0 are errors.
path; go "$SHOWAPPS_X" "$DOCK_Y"; click; go "$CALC_TILE" "$GRID_Y"; click; add sleep:1.5
add 1 2 shift-equal 3 0 ret 7 slash 0 ret c 1 dot 5 shift-8 4 ret 2 0 0 minus 1 0 shift-5 ret 9 9 9 9 9 9 9 9 9 9 9 shift-8 9 9 9 ret c 1 slash 3 ret c
go 371 418; click; click; add ret
KEYS="$P" KEYS_DONE='^user: calculator: 1 / 3 = 0\.333333$' boot_until build/litekernx.img "$done_re" 30
check "Calculator: exact decimals; overflow and division by zero are errors" \
    '^user: calculator: open$' \
    '^user: calculator: 12 \+ 30 = 42$' \
    '^user: calculator: 7 / 0 = error$' \
    '^user: calculator: 1\.5 x 4 = 6$' \
    '^user: calculator: 200 - 20 = 180$' \
    '^user: calculator: 99999999999 x 999 = error$' \
    '^user: calculator: 1 / 3 = 0\.333333$' \
    '!PANIC'

# Pictures in Files: a JPEG copied into Pictures (on a scratch copy of the
# image) opens with Enter, decoded in the app; Set Wallpaper (the header
# button, right of the title) gives it to the kernel, which scales it to
# fill the screen; Set Lock Screen (left of it) gives it to the lock screen.
# The decoders themselves are tested in tests/image/.
mkdir -p build/test-pictures
cp build/litekernx.img build/test-pictures/disk.img
MTOOLS_SKIP_CHECK=1 mcopy -i build/test-pictures/disk.img@@$((8192 * 512)) \
    tests/image/fixtures/progressive-420.jpg ::/Pictures/photo.jpg || exit 1
KEYS="move:$((FILES_X - 512)),344 press:1 release sleep:1.5 home down ret sleep:0.8 home ret sleep:1.5 \
move:$((704 - FILES_X)),$((173 - 728)) press:1 release sleep:1 move:-138,0 press:1 release sleep:1" \
KEYS_DONE='^user: files: lock screen picture ' boot_until build/test-pictures/disk.img "$done_re" 30
check "Files: pictures open (a progressive JPEG), and one can be the wallpaper" \
    '^user: files: open folder Pictures$' \
    '^user: files: picture photo\.jpg 157x93 JPEG, decoded in [0-9]+ ms$' \
    '^wallpaper: Custom, 157x93 picture, scaled to 1024x768 in [0-9]+ ms$' \
    '^user: files: wallpaper photo\.jpg$' \
    '^settings: custom wallpaper saved, [0-9]+ KB, packed in [0-9]+ ms, written in [0-9]+ ms$' \
    '^lock: its own picture, 157x93$' \
    '^user: files: lock screen picture photo\.jpg$' \
    '^settings: lock screen picture saved, [0-9]+ KB' \
    '!PANIC|files: can.t open picture|settings: couldn.t'

# ...and it's still the wallpaper after a restart, and the lock screen's
# picture too (Super+L shows it): read from the disk, unpacked and checked.
KEYS="sleep:0.5 meta_l-l sleep:1" KEYS_DONE='^lock: locked' boot_until build/test-pictures/disk.img "$done_re" 20
check "settings: picture wallpapers are kept across a restart (desktop and lock screen)" \
    '^settings: loaded: dark, accent blue, wallpaper Custom, screen saver 300 s$' \
    '^settings: lock screen picture, [0-9]+ KB, read in [0-9]+ ms, unpacked in [0-9]+ ms$' \
    '^settings: lock screen: wallpaper Custom, 24-hour clock, lock when the screen saver ends: no$' \
    '^settings: custom wallpaper, [0-9]+ KB, read in [0-9]+ ms, unpacked in [0-9]+ ms$' \
    '^wallpaper: Custom, 1024x768, unpacked in [0-9]+ ms$' \
    '^lock: locked \(wallpaper Custom\)$' \
    '!PANIC|couldn.t be read|is corrupt'

# Users (kernel/users.h), on a scratch disk: a new stick has one admin,
# "User", without a password (straight to the desktop). In Settings ->
# Users (its header's Users button, x 196, y 147): Change Password (342,
# 632) to "apple", twice; then Add User (201, 632) "Ann" with no password,
# which asks for User's own password now that there is one.
mkdir -p build/test-users
cp build/litekernx.img build/test-users/disk.img
path; go "$SHOWAPPS_X" "$DOCK_Y"; click; go "$SETTINGS_TILE" "$GRID_Y"; click; add sleep:1.5
go 196 147; click; add sleep:0.6; go 342 632; click
add sleep:0.5 a p p l e ret sleep:0.3 a p p l e ret sleep:1.5
go 201 632; click; add sleep:0.5 shift-a n n ret sleep:0.3 ret sleep:0.3 ret sleep:0.3 a p p l e ret sleep:1.5
KEYS="$P" KEYS_DONE='^user: settings: users add' boot_until build/test-users/disk.img "$done_re" 40
check "users: Settings sets a password and adds a user (asking for yours)" \
    '^users: none saved yet: one admin, "User", no password$' \
    '^user: settings: page users$' \
    '^users: User has a new password$' \
    '^user: settings: users password User: done$' \
    '^users: added Ann$' \
    '^users: saved \(2\)$' \
    '^user: settings: users add Ann: done$' \
    '!PANIC|users: a change refused|lock: login'

# After a restart someone has to log in: the picker (User chosen, Enter),
# a wrong password (refused), the right one; then Super+L and Enter bring
# the password prompt again, and "apple" unlocks.
KEYS="sleep:0.6 ret sleep:0.5 p e a r ret sleep:1.5 a p p l e ret sleep:1.5 meta_l-l sleep:1.2 ret sleep:0.5 \
a p p l e ret sleep:1.5" KEYS_DONE='^lock: unlocked' boot_until build/test-users/disk.img '^lock: login screen' 30
check "users: the login screen, a wrong password, the right one; a password unlocks it" \
    '^users: 2 \(User admin password, Ann\)$' \
    '^lock: login screen \(2 users\)$' \
    '^lock: password for User$' \
    '^lock: wrong password for User \(1\)$' \
    '^lock: logged in as User$' \
    '^anim: unlock, ' \
    '^lock: locked \(wallpaper desktop\)$' \
    '^lock: unlocked$' \
    '!PANIC|logged in as Ann'

# Ann has no password: choosing her (Right, Enter) logs her straight in.
KEYS="sleep:0.6 right sleep:0.3 ret sleep:1.5" KEYS_DONE='^lock: logged in' \
    boot_until build/test-users/disk.img '^lock: login screen' 30
check "users: someone without a password logs straight in" \
    '^lock: logged in as Ann$' \
    '!PANIC|lock: password for Ann'

# Homes and privacy (kernel/settings.h): Ann's Files opens in /Users/Ann;
# Backspace twice is the root, where she (not an admin) can't see LiteKern.
path; add sleep:0.6 right sleep:0.3 ret sleep:2; go "$FILES_X" "$DOCK_Y"; click
add sleep:1.5 backspace sleep:0.5 backspace sleep:1
KEYS="$P" KEYS_DONE='^nothing' boot_until build/test-users/disk.img '^lock: login screen' 30
check "users: a home folder of your own; a standard user doesn't see the system's files" \
    '^settings: Ann has none of their own yet$' \
    '^settings: loaded: dark, accent blue, wallpaper crossing' \
    '^user: files: open home /Users/Ann$' \
    '^fs: User hidden from Ann$' \
    '^fs: LiteKern hidden from Ann$' \
    '!PANIC|user: files: .* failed'

# Ann's own look: Light, no wallpaper (saved for her); then the power menu's
# Log Out (its fourth item, y 142-176) closes her apps and shows the login
# screen, and User, with none of his own, gets the build's look back.
path; add sleep:0.6 right sleep:0.3 ret sleep:2; go "$SHOWAPPS_X" "$DOCK_Y"; click; go "$SETTINGS_TILE" "$GRID_Y"; click
add sleep:1.5; go "$light_x" 278; click; add sleep:0.5; go "$none_x" 557; click; add sleep:1.5
go 600 200; go 998 15; add sleep:0.5; click; add sleep:0.4; go 930 159; click
add sleep:4 ret sleep:0.5 a p p l e ret sleep:2.5
KEYS="$P" KEYS_DONE='^nothing' SCREEN="corner=" boot_until build/test-users/disk.img '^lock: login screen' 30
check "users: settings of your own; Log Out closes your apps for the next person" \
    '^settings: saved for Ann$' \
    '^shell: log out$' \
    '^lkx: Settings exited \(0\)$' \
    '^lock: password for User$' \
    '^settings: User has none of their own yet$' \
    '^lock: logged in as User$' \
    "^screen: corner $DESKTOP$" \
    '!PANIC'

# After a restart Ann logs in to hers (the light style's plain c8ccd6).
KEYS="sleep:0.6 right sleep:0.3 ret sleep:2.5" KEYS_DONE='^nothing' SCREEN="corner=" \
    boot_until build/test-users/disk.img '^lock: login screen' 30
check "users: your settings are yours after a restart" \
    '^settings: loaded for Ann: light, accent blue, wallpaper none' \
    '^screen: corner c8ccd6$' \
    '!PANIC'

# User (an admin) removes Ann in Settings -> Users (Ann's row y 324, Remove
# x 734), Remove, Delete Files, his password; then his Files opens in
# /Users/User and he can see LiteKern at the root. (Settings is open: Files
# moves to x 412 in the dock.)
path; add sleep:0.6 ret sleep:0.4 a p p l e ret sleep:2.5; go "$SHOWAPPS_X" "$DOCK_Y"; click; go "$SETTINGS_TILE" "$GRID_Y"; click
add sleep:1.5; go 196 147; click; add sleep:1; go 400 324; click; add sleep:0.5; go 734 632; click
add sleep:0.6 ret sleep:0.6 ret sleep:0.5 a p p l e ret sleep:2; go 400 400; go 412 728; add sleep:0.3; click
add sleep:1.5 backspace sleep:0.5 backspace sleep:1
KEYS="$P" KEYS_DONE='^nothing' boot_until build/test-users/disk.img '^lock: login screen' 40
check "users: an admin removes someone and their files; an admin sees everything" \
    '^users: removed Ann and their files$' \
    "^settings: Ann.s files deleted$" \
    '^users: saved \(1\)$' \
    '^user: files: open home /Users/User$' \
    '!PANIC|user: files: .* failed|hidden from User'

# The lock screen (kernel/lockscreen.h). Super+L locks over Calculator; the
# first key (5) only unlocks it, so Calculator never gets it, and the sum
# typed after does reach it. Then the power menu's Lock (its third item, y
# 108-142) locks again, and a click unlocks.
path; go "$SHOWAPPS_X" "$DOCK_Y"; click; go "$CALC_TILE" "$GRID_Y"; click
add sleep:1.5 meta_l-l sleep:1.2 5 sleep:0.8 1 shift-equal 2 ret sleep:0.5
go 998 15; click; add sleep:0.3; go 930 125; click; add sleep:1; go 500 400; click; add sleep:0.5
KEYS="$P" KEYS_DONE='^shell: lock$' SCREEN="corner=" boot_until build/litekernx.img "$done_re" 30
check "lock screen: Super+L and the power menu lock it; the key or click that unlocks goes nowhere else" \
    '^shell: lock \(Super\+L\)$' \
    '^lock: locked \(wallpaper desktop\)$' \
    '^user: calculator: 1 \+ 2 = 3$' \
    '^shell: lock$' \
    '!user: calculator: 51|PANIC'
[ "$(grep -c '^lock: unlocked$' <<<"$out")" = 2 ] && out+=$'\n'"lock: unlocked twice" || out+=$'\n'"lock: NOT unlocked twice"
check "lock screen: unlocked by a key, then by a click" '^lock: unlocked twice$'

# Its choices in Settings (on a scratch disk: they're saved): the Background
# row's Lock Screen switch (x 342, y 489), aurora (the third tile, x 435),
# the 24-Hour Clock pill turned off (793, 410), then Lock Now (595, 410).
# After a restart Super+L shows aurora with a 12-hour clock.
mkdir -p build/test-settings
cp build/litekernx.img build/test-settings/lock.img
path; go "$SHOWAPPS_X" "$DOCK_Y"; click; go "$SETTINGS_TILE" "$GRID_Y"; click; add sleep:1.5
go 342 489; click; add sleep:0.4; go 435 550; click; add sleep:0.4; go 793 410; click; add sleep:0.4
go 595 410; click; add sleep:1
KEYS="$P" KEYS_DONE='^lock: locked' boot_until build/test-settings/lock.img "$done_re" 30
check "Settings: the lock screen's background and clock, and Lock Now" \
    '^user: settings: lock screen background aurora$' \
    '^appearance: lock screen: wallpaper aurora, 24-hour clock, lock on wake no$' \
    '^appearance: lock screen: wallpaper aurora, 12-hour clock, lock on wake no$' \
    '^user: settings: lock now$' \
    '^lock: locked \(wallpaper aurora\)$' \
    '!PANIC|settings: couldn.t'
KEYS="sleep:0.5 meta_l-l sleep:1" KEYS_DONE='^lock: locked' boot_until build/test-settings/lock.img "$done_re" 20
check "settings: the lock screen's choices are kept across a restart" \
    '^settings: lock screen: wallpaper aurora, 12-hour clock, lock when the screen saver ends: no$' \
    '^lock: locked \(wallpaper aurora\)$' \
    '!PANIC'

# Blocksmith: F5 runs the starter project (its "print" logs), a click on the
# stage runs "when stage clicked", Esc stops, and Ctrl+S saves it to
# /Blocksmith/Test.blocks (SYS_FS_WRITE) after asking for a name. On a
# scratch copy of the image, since it writes to the disk.
mkdir -p build/test-blocksmith
cp build/litekernx.img build/test-blocksmith/disk.img
path; go "$SHOWAPPS_X" "$DOCK_Y"; click; go "$BLOCKSMITH_TILE" "$GRID_Y"; click; add sleep:1.5 f5 sleep:1
go 850 300; click; add sleep:0.5 esc sleep:0.3 ctrl-s sleep:0.5 shift-t e s t ret
KEYS="$P" KEYS_DONE='^user: blocksmith: saved' boot_until build/test-blocksmith/disk.img "$done_re" 30
check "Blocksmith: runs scripts, handles stage clicks, saves projects" \
    '^user: blocksmith: open$' \
    '^user: blocksmith: run$' \
    '^user: blocksmith: print Hello from Blocksmith!$' \
    '^user: blocksmith: print You clicked at x = [0-9]+$' \
    '^user: blocksmith: saved Test\.blocks \(23 blocks\)$' \
    '!PANIC|blocksmith: error'

# Files' text viewer: End selects the last file (the welcome text), Enter
# opens it, Esc goes back to the folder with it still selected.
KEYS="move:$((FILES_X - 512)),344 press:1 release sleep:1.5 end ret sleep:0.5 down esc sleep:0.3 ret" \
KEYS_DONE='^user: files: view Welcome.* 2$|^user: files: view Welcome' boot_until build/litekernx.img "$done_re" 30
check "Files: text files open in a viewer; Esc goes back" \
    '^user: files: view Welcome to LiteKern X\.txt \(184 bytes, [0-9]+ lines\)$' \
    '!PANIC'

# The run-through (Phase 3 section 4): every app opened (the dock, or the app
# menu) and closed with its close button, one after another, then Shut Down
# from the power menu (Restart 844-1012 x 40-74, Shut Down below it). Nothing
# may crash; every app must exit cleanly; the VM must switch itself off.
path
go "$FILES_X" "$DOCK_Y"; click; add sleep:1.5; go $FILES_CLOSE; click; add sleep:1
go "$LOG_X" "$DOCK_Y"; click; add sleep:1.5; go $LOG_CLOSE; click; add sleep:1
go "$SHOWAPPS_X" "$DOCK_Y"; click; go "$CALC_TILE" "$GRID_Y"; click; add sleep:1.5; go $CALC_CLOSE; click; add sleep:1
go "$SHOWAPPS_X" "$DOCK_Y"; click; go "$SETTINGS_TILE" "$GRID_Y"; click; add sleep:1.5; go $SETTINGS_CLOSE; click; add sleep:1
go "$SHOWAPPS_X" "$DOCK_Y"; click; go "$PROBE_TILE" "$GRID_Y"; click; add sleep:2; go $PROBE_CLOSE; click; add sleep:1
go "$SHOWAPPS_X" "$DOCK_Y"; click; go "$PROBE_TILE" "$GRID_Y"; click; add sleep:2; go $PROBE_CLOSE; click; add sleep:1
go "$SHOWAPPS_X" "$DOCK_Y"; click; go "$BLOCKSMITH_TILE" "$GRID_Y"; click; add sleep:2; go $BLOCKSMITH_CLOSE; click; add sleep:1
go 998 15; click; go 930 91; click
WAIT_OFF=1 KEYS="$P" KEYS_DONE='^power: switching off' boot_until build/litekernx.img "$done_re" 60
[ "$qemu_off" = 1 ] && out+=$'\n'"vm: switched off" || out+=$'\n'"vm: STILL ON"
check "run-through: open and close every app, then shut down (ACPI)" \
    '^acpi: BOCHS, RSDP rev 0 at 0x[0-9a-f]+; PM1a_CNT 0x604, PM1b_CNT 0x0; _S5 SLP_TYP 0/0$' \
    '^lkx: Files exited \(0\)$' \
    '^lkx: Calculator exited \(0\)$' \
    '^lkx: Settings exited \(0\)$' \
    '^lkx: Hardware Probe exited \(0\)$' \
    '^lkx: Blocksmith exited \(0\)$' \
    '^desktop: close Log$' \
    '^shell: shut down$' \
    '^power: switching off \(ACPI S5\)$' \
    '^vm: switched off$' \
    '!PANIC|crashed|stopped responding|power: still on'

KEYS="move:486,-369 press:1 release move:-68,42 press:1 release" KEYS_DONE='^power: restarting' \
    boot_until build/litekernx.img "$done_re" 20
check "shell: the power menu restarts the machine" \
    '^shell: restart$' \
    '^power: restarting$' \
    '!PANIC'

# The clock, from the RTC: QEMU's clock starts just before the new year, so
# the first minute change rolls the day, month, year and weekday over.
boot_until build/litekernx.img '^shell: clock Fri 1 Jan  00:00.?$|^PANIC: .*[0-9a-f)].?$' 20 \
    -rtc base=2026-12-31T23:59:57
check "shell: the clock shows the RTC's date and time, and follows it" \
    '^shell: clock Thu 31 Dec  23:59$' \
    '^shell: clock Fri 1 Jan  00:00$' \
    '!PANIC'

SCREEN="corner=" boot_until build/test-wallpaper-bad/litekernx.img "$done_re" 20
check "a damaged wallpaper is caught: plain colour instead, no crash" \
    '^wallpaper: crossing is corrupt ' \
    '^wallpaper: crossing unavailable; plain colour$' \
    "^screen: corner $PLAIN$" \
    '!PANIC'

# The boot disk through the BIOS: a scratch copy of the image with 1 MiB of
# zeros after it, so the self-test's write to the last sector hits padding.
# The write is then checked in the image file itself.
cp build/test-disk/litekernx.img build/test-disk/scratch.img
truncate -s +1M build/test-disk/scratch.img
boot_until build/test-disk/scratch.img '^selftest: disk [0-9]+/[0-9]+ passed.?$|^PANIC: .*[0-9a-f)].?$' 30
out+=$'\n'$(python3 -c "
import sys; d = open(sys.argv[1], 'rb').read()[-512:]
ok = d[:4] == b'LKXW' and all(d[i] == (i * 7 + 3) & 255 for i in range(4, 512))
print('image: last sector', 'written' if ok else 'NOT written')" build/test-disk/scratch.img)
check "BIOS disk: reads, refuses past the end, writes that reach the disk" \
    '^dev boot0 driver=bios-disk bound$' \
    '^selftest: disk ([0-9]+)/\1 passed$' \
    '^image: last sector written$' \
    '!selftest: FAIL|PANIC'

# The internal disk (ATA, read-only): a second IDE disk with a FAT32 and an
# "NTFS" partition. Files starts at Places (three partitions); the internal
# FAT32 one opens read-only (Ctrl+N does nothing), the NTFS one won't open.
# The disk image must come out byte for byte unchanged.
mkdir -p build/test-ata
bash tests/kernel/make-internal-disk.sh build/test-ata/internal.img
before=$(md5sum < build/test-ata/internal.img)
KEYS="move:$((FILES_X - 512)),344 press:1 release down down ret ctrl-n x ret backspace down ret" \
KEYS_DONE='^user: files: .* is not supported' boot_until build/litekernx.img "$done_re" 30 \
    -drive file=build/test-ata/internal.img,format=raw,if=ide,index=1
[ "$before" = "$(md5sum < build/test-ata/internal.img)" ] && out+=$'\n'"image: unchanged" || out+=$'\n'"image: CHANGED"
check "ATA internal disk: found, FAT32 read-only, NTFS left alone, never written" \
    '^ata0: QEMU HARDDISK, [0-9]+ MiB, primary slave \(read-only\)$' \
    '^storage: ata0 partition at 2048 \(FAT32\): FAT32, read-only$' \
    '^storage: ata0 partition at 133120 \(NTFS or exFAT\): not supported, left alone$' \
    '^user: files: open Internal disk \(WINDOWS\)$' \
    '^user: files: Internal disk is not supported \(NTFS or exFAT\)$' \
    '^image: unchanged$' \
    '!user: files: create|PANIC'

# Misbehaving apps must never take the kernel down (Phase 2 section 5). The test
# image's app menu: the apps/ folders, then Crash, Badcalls, Hang, then Log.
# Crash writes to address 0; Badcalls passes kernel pointers and nonsense to
# the calls; Hang spins until the watchdog stops it. Then Files (from the
# dock) must still open and work.
n=$((NAPPS + 3))
path
for i in $((NAPPS - 1)) "$NAPPS" $((NAPPS + 1)); do
    go "$SHOWAPPS_X" "$DOCK_Y"; click; go $(grid_xy "$i" "$n"); click; add sleep:1
done
add sleep:11; go "$FILES_X" "$DOCK_Y"; click; add sleep:1
KEYS="$P" KEYS_DONE='^user: files: open' boot_until build/test-apps/litekernx.img "$done_re" 40
check "apps: a crash, bad calls and a hang each end only the app" \
    '^user: killed by exception 14 \(#PF page fault\) at eip=0x8' \
    '^lkx: Crash crashed \(page fault\) and was stopped; the system carries on$' \
    '^user: badcalls: present before open -22$' \
    '^user: badcalls: unknown call -38$' \
    '^user: badcalls: list into kernel memory -14$' \
    '^user: badcalls: path in kernel memory -14$' \
    '^user: badcalls: bad volume -19$' \
    '^user: badcalls: dot-dot path -22$' \
    '^user: badcalls: missing folder -2$' \
    '^user: badcalls: bad name -22$' \
    '^user: badcalls: window into kernel memory -14$' \
    '^user: badcalls: header with 99 buttons -22$' \
    '^user: badcalls: font into kernel memory -14$' \
    '^user: badcalls: write from kernel memory -14$' \
    '^user: badcalls: write too big -14$' \
    '^user: badcalls: too much memory -22$' \
    '^user: badcalls: wallpaper from kernel memory -14$' \
    '^user: badcalls: wallpaper too big -22$' \
    '^lkx: Badcalls exited \(7\)$' \
    '^user: no response for 10 s at eip=0x8' \
    '^lkx: Hang stopped responding and was stopped$' \
    '^user: files: open Boot disk' \
    '!still running|PANIC'

# Stability (Phase 2 section 6): Files opened and closed 15 times, then a burst
# of keys and clicks (in its list) 20 ms apart. Every app run must give back
# all of its memory, and Files must still work at the end. On a scratch copy
# of the image.
mkdir -p build/test-stress
cp build/litekernx.img build/test-stress/disk.img
path; add gap:0.1
for i in $(seq 15); do
    go "$FILES_X" "$DOCK_Y"; click; go $FILES_CLOSE; click
done
go "$FILES_X" "$DOCK_Y"; click; add sleep:1; go 512 400; add gap:0.02
for i in $(seq 60); do add down up; done
for i in $(seq 30); do click; done
add home end pgdn pgup ctrl-n a b c esc f2 esc delete esc gap:0.15 sleep:0.5 ctrl-n o k ret
KEYS="$P" KEYS_DONE='^user: files: create ok' boot_until build/test-stress/disk.img "$done_re" 90
opens=$(grep -c '^desktop: open Files$' <<<"$out")
mem=$(grep '^lkx: memory free' <<<"$out" | sort -u | wc -l)
out+=$'\n'"stress: $opens opens; $mem distinct memory lines"
out+=$'\n'$(grep '^lkx: memory free' <<<"$out" | awk '{ if ($4 != $7) bad = 1 } END { print bad ? "stress: LEAK" : "stress: no leak" }')
check "stability: 16 opens and closes, a fast input burst, no leak, still working" \
    '^stress: 16 opens; 1 distinct memory lines$' \
    '^stress: no leak$' \
    '^user: files: create ok$' \
    '!PANIC|crashed|stopped responding'

boot_until build/test-drivers/litekernx.img "$selftest_done_re" 20
check "driver layer + display driver self-test" \
    '^dev pci 00:01\.1 driver=selftest-ide bound$' \
    '^dev pci 00:02\.0 driver=selftest-fail FAILED \(EIO\)$' \
    '^dev com3 driver=uart16550 FAILED \(ENODEV\)$' \
    '^selftest: hello through the com1 driver$' \
    '^selftest: drivers ([0-9]+)/\1 passed$' \
    '!selftest: FAIL|PANIC'

boot_until build/test-bad-driver/litekernx.img "$selftest_done_re" 20
check "refuses a driver with a missing operation" \
    "^PANIC: driver selftest-bad: missing operation 'read' " \
    '!selftest: drivers'

boot_until build/test-user/litekernx.img "$user_done_re" 30
check "ring 3 programs: syscalls work, bad pointers refused, faults kill only the program" \
    '^user: hello from ring 3$' \
    '^user: killed by exception 14 \(#PF page fault\) at eip=0x8' \
    '^  page fault: user read from 0x00100000 \(protection violation\)$' \
    '^  page fault: user write to 0x00000000 \(page not present\)$' \
    '^user: killed by exception 13 \(#GP general protection\)' \
    '^selftest: user ([0-9]+)/\1 passed$' \
    '!selftest: FAIL|PANIC'

SCREEN="corner= has=$WHITE@0,16,100,32" boot_until build/test-kernel-null/litekernx.img "$panic_re" 20
check "a kernel null-pointer write panics (page 0 unmapped), log shown on red" \
    '^  page fault: kernel write to 0x00000000 \(page not present\)$' \
    '^PANIC: page fault in the kernel at 0x00000000$' \
    "^screen: corner $RED$" \
    "^screen: has $WHITE in 0,16,100,32: yes$"

boot_until build/test-kernel-wp/litekernx.img "$panic_re" 20
check "a kernel write to its own code panics (code is read-only)" \
    '^  page fault: kernel write to 0x001[0-9a-f]{5} \(protection violation\)$' \
    '^PANIC: page fault in the kernel at 0x001[0-9a-f]{5}$'

boot_until build/litekernx.img "$done_re" 20 \
    -device pci-bridge,chassis_nr=1,id=br1 -device virtio-rng-pci,bus=br1,addr=3
check "follows a PCI-to-PCI bridge to its secondary bus" \
    '^pci 00:[0-9a-f]{2}\.0 1b36:0001 class 06\.04\.00 rev [0-9a-f]{2} PCI bridge$' \
    '^pci 01:03\.0 1af4:1005 ' \
    '^pci: [0-9]+ devices on 2 buses$'

# The screen saver (kernel/screensaver.h), after 2 s without input here: on
# screen, then a key wakes the desktop and the key isn't passed on.
saver_on_re='^screensaver: on \(idle [0-9]+ s\).?$|^PANIC: .*[0-9a-f)].?$'
SCREEN="corner=000000" boot_until build/test-saver-keylog/litekernx.img "$saver_on_re" 20
check "screen saver: starts after the idle time, covers the desktop" \
    '^screensaver: on \(idle 2 s\)$' \
    '^screen: corner 000000$' \
    '!PANIC'
KEYS="a" KEYS_DONE='^screensaver: off' SCREEN="corner=" \
    boot_until build/test-saver-keylog/litekernx.img "$saver_on_re" 20
check "screen saver: a key brings the desktop back, and is only a wake-up" \
    '^screensaver: off after [0-9]+ s: [1-9][0-9]* frames \([0-9]+ fps\), drawing took [0-9]+\.[0-9]% of the time$' \
    "^screen: corner $DESKTOP$" \
    "!kbd: key 0x01e" \
    '!PANIC'

# With lock-on-wake set, the key that ends the screen saver brings the lock
# screen, not the desktop: a copy of the normal disk with a settings.txt
# asking for that and a 2 s screen saver (the files settings.c reads).
mkdir -p build/test-lockwake
cp build/litekernx.img build/test-lockwake/disk.img
printf 'screensaver 2\nlock-on-wake yes\n' > build/test-lockwake/settings.txt
MTOOLS_SKIP_CHECK=1 mmd -i build/test-lockwake/disk.img@@$((8192 * 512)) ::/LiteKern || exit 1
MTOOLS_SKIP_CHECK=1 mcopy -i build/test-lockwake/disk.img@@$((8192 * 512)) build/test-lockwake/settings.txt \
    ::/LiteKern/settings.txt || exit 1
KEYS="a sleep:1" KEYS_DONE='^lock: locked' boot_until build/test-lockwake/disk.img "$saver_on_re" 20
check "lock screen: it locks when the screen saver ends, if asked" \
    '^settings: loaded: dark, accent blue, wallpaper \(the build.s\), screen saver 2 s$' \
    '^settings: lock screen: wallpaper desktop, 24-hour clock, lock when the screen saver ends: yes$' \
    '^screensaver: off after ' \
    '^lock: locked \(wallpaper desktop\)$' \
    '!PANIC'

boot_until build/test-fault/litekernx.img "$done_re" 20
check "catches and reports a CPU exception (#UD self-test)" \
    '^exception 6 \(#UD invalid opcode\) error=0x00000000$' \
    '^  eip=0x001[0-9a-f]{5} cs=0x0008 ' \
    '^PANIC: unhandled CPU exception 6 ' \
    '!ready'

echo
if [ "$failures" -eq 0 ]; then echo "kernel: all tests passed"; else echo "kernel: $failures failed"; exit 1; fi
