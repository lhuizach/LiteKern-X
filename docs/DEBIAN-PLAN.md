# LiteKern X on Debian: plan

Written 28 Nov 2026, from reading the `linux-version` branch (commit `ad320a1`) and its notes. Nothing was built or run for this plan. Nothing here is started.

## Why

- Many more Linux apps, once the desktop can show their windows.
- Likely much better hardware support, so LiteKern X can go on other family PCs. The current system is set up for one machine, the Eee PC 1000HE.

LiteKern X keeps its look and its own apps.

## How it works today

- A small Linux system built by Buildroot (i686), loaded into RAM from a USB stick.
- `lkx-shell` is the whole desktop. `platform/drm.c` draws through DRM/KMS and reads evdev itself. There is no X or Wayland server.
- Each app is its own process. It talks to the shell over a socket (`platform/kip.h`, `platform/libk86.c`) and draws into shared memory.
- NetSurf works because it has its own LiteKern surface (`platform/nsfb_lkx.c`). Other Linux apps can't open windows.
- `platform/x11.c` is the shell showing itself in a test window on the PC. It does not run X11 apps.
- The shell opens a disk image (`--disk`) for its ramdisk (apps, wallpapers) and FAT32 part (settings, users, files).
- `LKX_TARGET` makes the shell act as the real machine: it reads kernel messages, runs the network itself and really powers off. Without it, it leaves the host's network alone and "power off" only ends the shell.
- `LKX_APPS` is where the apps are.
- Keyboard: AZERTY (French) or QWERTY (US). The build's default is AZERTY (`KEYBOARD` in the Makefile); `--keyboard` overrides it. There is no UK layout.
- `--size` accepts 640x480 up to 4096x4096. The DRM backend takes the display's preferred mode. How the desktop looks on screens other than 1024x600 and 1024x768 is unchecked.

## Decisions

Proposed here; the owner confirms them before the stage that needs them.

| Question | Proposal | Needed by |
|---|---|---|
| Base | Debian, not Arch (official Arch is 64-bit PCs only) | stage 1 |
| Release | Debian 12 "bookworm", i386. Debian 13 largely dropped 32-bit PCs. Check 12's current support and end date before downloading | stage 1 |
| App windows | Wayland, using wlroots, with Xwayland for X11 apps. This is the roadmap's phase L8. The README says "X11": fix whichever is wrong | stage 2 |
| 32-bit code | Keep LiteKern X 32-bit (`-m32`). It may run on 64-bit Debian with the i386 libraries added (untested) | stage 5 |
| The old Buildroot version | Keep it working until the Debian one is as good | all |
| Where the work goes | A new branch off `linux-version` | stage 1 |

## Rules

- The Linux port's rule still applies: before each stage, give the owner the time estimate, the size, and what they have to do. Wait for a yes.
- Ask before downloading anything: say what, from where and how big. Debian only from debian.org, and check its checksums.
- Don't write to the Eee PC's internal disk. Don't overwrite the working LiteKern X stick: use a second one.
- The owner picks any disk or stick to be written, and confirms it first. Writing the wrong one erases it.
- Each stage ends tested and committed, so work can stop between stages.
- Say what is untested.

## Stages

### 1. Today's desktop on Debian, in a virtual machine

No new features. Goal: find out what breaks.

- A Debian 12 i386 virtual machine without a desktop environment. (Which VM program: check what's on the PC.)
- Build `lkx-shell`, the apps and the disk image there (`make -f platform/Makefile`). `tools/setup-wsl.sh` shows which packages the build has needed on Ubuntu; Debian's may differ.
- Run it from a text console: `lkx-shell --backend drm --disk <copy of the image> --keyboard qwerty`, with `LKX_APPS` set. It needs access to the display and input devices (root, for the first try), and nothing else may be holding the screen.
- First run **without** `LKX_TARGET`, so Debian keeps its network.
- Check: screen, mouse, keyboard, each app, a restart of the shell, settings kept.
- Run `tests/linux/test-linux.sh` there if it can run.
- NetSurf is a custom Buildroot package. It can wait; note what building it on Debian would take.

**Done when:** the desktop and its own apps work in the VM, and the problems are written down here.

### 2. One ordinary Linux app in a LiteKern window

The risky part, so try it small, on the PC.

- Make `lkx-shell` a Wayland compositor with wlroots. First read which wlroots version Debian has, whether it works as a 32-bit library, and what it needs from the shell: its API changes between versions.
- Decide how far wlroots takes over drawing and input from `platform/drm.c`. Try software rendering first, for old graphics chips.
- One simple app opens, draws, takes typing and clicks, and closes, with LiteKern's window frame.
- LiteKern's own apps keep working over their socket.

**Done when:** one app works reliably. If this isn't practical, stop and rethink before going on.

### 3. Normal use of Linux apps

Split into small jobs: resizing, minimise and maximise; menus and popups; the dock and app menu listing installed apps; copy and paste; then Xwayland for X11 apps. Also decide how Linux apps fit with LiteKern's users, files and lock screen. **The lock screen must also block input to Linux apps.**

### 4. The Eee PC

- Debian on a second USB stick. The working stick and the internal disk stay untouched.
- Measure speed and memory with 1 GB of RAM, with one and with several apps open.
- Check touchpad, Wi-Fi, battery, brightness.
- Decide who runs the network, sound and power: Debian's own tools or `lkx-shell` (`platform/net.c` expects busybox tools at fixed paths). Don't let both run the network.
- The shell must not need to run as root for daily use. Look at `seatd` or logind.

### 5. Other PCs and an installer

- Try the 32-bit desktop on 64-bit Debian (`dpkg --add-architecture i386`).
- Other screen sizes, a UK keyboard layout.
- An installer last. It must show which disk it will erase and ask first.

## Size

Rough guesses, not measured. Stage 1: small to medium. Stage 2: large and uncertain. Stage 3: large. Stages 4 and 5: medium each, mostly testing on real machines.

## Progress

- [ ] 1. Debian in a VM
- [ ] 2. One Linux app in a window
- [ ] 3. Normal use of Linux apps
- [ ] 4. The Eee PC
- [ ] 5. Other PCs and an installer
