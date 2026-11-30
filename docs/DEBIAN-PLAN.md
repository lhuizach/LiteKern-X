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

## Stage 1 results (28 Nov 2026)

Branch `debian-version`. Debian 12.15 i386 (kernel 6.1, gcc 12.2) in VirtualBox 7.2.22: 2 GB RAM, 2 processors, 20 GB disk, VMSVGA graphics (`vmwgfx`), no desktop environment. The installer's checksum and signature were checked.

### Building and running

Packages (without recommended extras): `build-essential nasm python3 mtools dosfstools seabios libdrm-dev`. `gcc-multilib` wasn't needed on i386 Debian.

```sh
make -f platform/Makefile KEYBOARD=qwerty
cp build/litekernx.img /root/disk.img
LKX_APPS=$PWD/build-linux build-linux/lkx-shell --backend drm --disk /root/disk.img --keyboard qwerty
```

Run as root, without `LKX_TARGET`. It was started over SSH with `systemd-run`; starting it by typing at the text console is untested.

### What worked

The owner tried the mouse and keyboard in VirtualBox: they worked, apart from problem 8, since fixed.

Tested with screenshots and a temporary virtual mouse and keyboard (Linux's `uinput`).

- The screen at 1280x800.
- Files (made a folder), Calculator (a sum), Settings (changed the accent colour, opened System), Hardware Probe (opened it), Blocksmith (ran its sample) and Log.
- Moving and maximising a window, lock and unlock (the user had no password).
- After a restart of the shell, the accent colour and the new folder were still there.
- Debian's network addresses were the same after the shell ran.
- Shut Down ended only the shell: Debian stayed up and the text console came back.
- The battery reads 100% because VirtualBox gives the VM one.

`tests/linux/test-linux.sh`: 22 pass, 1 fails.

### Problems

Fixed:

1. A clean copy didn't build: `platform/Makefile` had no way to get `build/gen/cursors.c` and the other generated files. Older build folders already had them.
2. `platform/drm.c` didn't compile: this Debian has no `/usr/include/drm/`. It now also takes the headers from `libdrm-dev`.
8. In the owner's check, clicks landed a little to the left of where the pointer appeared. With the pointer drawn by LiteKern X they matched (the owner, with a test build), so `drm.c` now draws it on VirtualBox's graphics (`vmwgfx`). Other graphics keep the hardware pointer. Why `vmwgfx`'s was off is unknown.

Not fixed:

3. Stopping the shell from outside (`systemctl stop`) leaves the console in graphics mode. `drm.c` restores it only on a normal exit, so a crash probably does the same (untested). To restore it, the `KDSETMODE` request on `/dev/tty0` was sent with `KD_TEXT`.
4. At 1280x800 the 1024x600 wallpaper is centred, with a plain band down each side. The lock screen too. (Stage 5.)
5. Some text assumes the real machine: Settings says "Changes are saved on the USB stick", and the Users page mentions the EeePC (seen in the code only).
6. The test "a maximised window's tabs and buttons are in the top bar, and work there" fails: no "unmaximise" in the log. It fails the same way on WSL Ubuntu, so Debian isn't the cause. Why is unchecked.
7. There's no UK keyboard layout, and the build's default is AZERTY. (Stage 5.)

### Not checked

`LKX_TARGET`, running without root, sound, speed, 1 GB of RAM, other screen sizes, plugging devices in and out.

### NetSurf later

Debian has `netsurf-fb` 3.10, but it won't have LiteKern X's window surface. So it would still be built from source as `linux/package/netsurf-lkx/netsurf-lkx.mk` does: NetSurf's `source-full` 3.10 archive (from netsurf-browser.org, not Debian), the four patches, `platform/nsfb_lkx.c`, `download_lkx.c`, the icons and the `sed` edits, turned into a script. It would likely need `bison flex gperf pkg-config xxd` and the development packages for expat, libjpeg, libpng, FreeType, libcurl and OpenSSL. Not tried.

## Stage 2 results (28 Nov 2026)

`foot` 1.13.1, a terminal, runs in a LiteKern X window in the stage 1 VM. The owner tried it with their own mouse and keyboard: it worked fine.

### How it works

- wlroots 0.15.1 (Debian's, 32-bit) only speaks the Wayland protocol. It runs no backend: `platform/drm.c` keeps the screen and the input devices.
- `platform/wayland/wayland.c` copies the app's picture into its window (software, `wl_shm`) and turns the window's events into the app's keys and pointer. It also stands in for the screen's `wl_output`, which wlroots only makes for a backend.
- Each app gets a private connection (a socket pair, `WAYLAND_SOCKET`). There is no shared Wayland socket.
- To the desktop it's an app like the others: `platform/lkx.c` starts it, gives it turns and ends it. Apps are listed in `linux/debian/apps/<name>/`: a `kerns.json`, and a file `wayland` naming the program.
- It's built only with `WAYLAND=1`, into `build-linux-wayland/`. Without it, as for Buildroot and the tests, none of it is built.
- `wayland.c` is built without `_TIME_BITS=64`, to match Debian's 32-bit libraries.
- Changes to shared code: a window can ask for key releases (`kernel/wm.c`), and the Super+L fix below (`kernel/desktop.c`).

### Building and running

Also needed: `libdrm-dev libwlroots-dev libwayland-dev wayland-protocols pkg-config foot` (and the DejaVu fonts, which came with them).

```sh
make -f platform/Makefile WAYLAND=1 KEYBOARD=qwerty
LKX_APPS=$PWD/build-linux-wayland build-linux-wayland/lkx-shell --backend drm --disk /root/disk.img --keyboard qwerty
```

### What worked

Tested in the VM with screenshots and the virtual mouse and keyboard. There is no automatic test of the Wayland build yet.

- Opening from the app list; typing, Shift, Ctrl+C, arrows, a held key repeating; the wheel; selecting text by dragging.
- Maximise and restore (the terminal's rows and columns follow), minimise, and keys going to another app in front.
- 20 rounds of opening and closing, by the close button and by `exit`: no processes left, and the shell's memory and open files stayed about the same (27,252 to 27,260 KiB, 29 files).
- Closing with a program running ended both. A killed `foot` and a frozen one were cleared away, and the shell carried on. A missing program is logged and no window stays.
- Lock screen (with a password): keys, clicks and the wheel there didn't reach the terminal. A key held while locking didn't stay held.
- Logging in as another user closed the terminal and what was running in it first.
- With `yes` flooding it for a few seconds, the shell used about 6% of a processor and `foot` 32%. With an idle terminal, the shell used 0.02 s in 10 s. `foot` took about 10 MB.

### Found and fixed

1. The terminal inherited the shell's open disk image, which holds every user's files and password hashes. An app now gets only its own connection (and the standard three).
2. Older than this stage: after Super+L and unlocking, `l` alone locked again, because the lock screen got Super's release.

### Limits

- **Anyone using LiteKern X gets a root terminal.** Linux apps run as the same Linux user as the shell, which is root for now, so LiteKern X's users and permissions don't apply to them. A user with no password can read and change everything. Needs deciding in stage 3, and the shell off root in stage 4. (Fixed in stage 3, part 1.)
- One app is offered, with one window. No popups or menus, subsurfaces, copy and paste, the app's own pointer shapes, or window titles from the app.
- A program started from the terminal can't open a window.
- Each new picture is copied whole; only the app's changed areas would be less work. Speed on the Eee PC is unmeasured.
- The screen saver blocks input by the same check as the lock screen, but that wasn't tried.
- Only `foot` has been tried: other apps may need more of Wayland.
- The window's bottom corners show small notches.
- The keyboard layout is the one LiteKern X had when the first Linux app started.

## Stage 3 results

The parts, in order: 1 users and safety, 2 app windows, 3 menus, 4 the app list, 5 copy and paste, 6 X11 apps through Xwayland. The lock screen must block input to whatever each part adds. Rough estimate for all six: 14 to 26 hours of work.

Not part of it: copy and paste with LiteKern X's own apps, and changing Linux apps' files from LiteKern X's Files.

### Linux files in Files (added by the owner, 29 Nov 2026)

Files has a switcher, LiteKern | Linux. The Linux side is the logged-in user's Linux home folder, **read only**: folders, and the text and picture files Files can show. Files also leaves the boot disk's `LiteKern` folder (settings, users) out of its list.

- A short-lived process closes everything of the shell's, becomes the user's Linux account, then reads (`platform/linuxfiles.c`). The shell waits at most 3 s.
- Hidden names, links, pipes and anything else but files and folders are left out; no link is followed.
- Tested on Debian, in a copy with its own temporary Linux folders: listing, opening a text file, a folder, switching back; hidden names, links and a pipe didn't show; a root-only file was refused.
- Not tried: an app asking for `..` or a link by name (Files never does), pictures, very large folders, a second user, and a screen locked meanwhile.
- Not built: creating, renaming, deleting or copying; opening a file in Text Editor.

### Part 7: installing apps (added by the owner, 28 Nov 2026; built 29 Nov)

Opening a `.deb` on the Linux side of Files shows what it would do and an Install button. Results are under "How part 7 works", below the plan for it.

Done right after part 4, which shows installed apps in the app list. Estimate: 5 to 9 hours, not in the figure above.

- Only a LiteKern admin can install, and must type their password each time. An admin with no password has to set one first.
- A window opens `.deb` files from the user's own Linux home. LiteKern X's Files can't see them.
- Before installing, it shows what will be installed, the other packages it needs, and how much will be downloaded, and waits for a yes.
- Only the installation gets root. The terminal and the apps stay limited.
- The file is first copied where only root can change it, so what was shown is what gets installed. A link in the user's home mustn't make root read another file.
- It reports progress and failures, among them a file made for another processor (this is `i386`). The lock screen blocks its input.

First: stop the log recording typed keys (`log_key()` in `kernel/apps.c`), or it would record the admin's password. Done on 28 Nov 2026: only test builds log them (`-DLKX_LOG_KEYS`).

Not included: removing apps, installing by name from Debian's collection, AppImage, `.run`, `.sh` and Windows installers. A `.deb`'s setup scripts run as root, so installing one means trusting it with the whole system.

#### How part 7 works

Every rule is enforced in the shell (`platform/debinstall.c`); Files only shows it and passes the password on.

- The file is read by a process that has become the user's Linux account, and copied (up to 200 MB) into `/var/lib/lkx-install`, root's alone. That copy is checked and installed.
- Refused: a file that isn't a package, one for another processor, one Debian can't satisfy, one that would remove packages, one already installed. Downgrades are left to apt, which refuses them with `--yes`.
- Install needs the person who opened it, an admin with a password, typed each time. After a few wrong ones a wait grows to 30 s.
- apt runs with no input, its own environment and none of the shell's open files. `litekernx` now has `KillMode=process`, so restarting the shell doesn't kill it, and Shut Down and Restart wait up to 10 minutes for it.

Tested on Debian in a hidden copy at 1024x600 with five made-up packages: wrong processor, not a package, would remove `mousepad`, a missing dependency, and a good one. The first four were refused. The good one: three wrong passwords, the right one refused during the wait and accepted after it; its app appeared in the app menu. Also: installed already; a standard user and an admin without a password got no Install button and the reason; locking with the password box open let nothing through to it. The test package was removed afterwards.

Not tried:

- **A package that needs others downloaded** (it needs the owner's yes), so downloading, the size shown for it and progress on a real install.
- Shut Down, a shell restart or a full disk during an installation; a very large file; a second user opening the screen while one installs; a setup script that asks a question or never ends (nothing stops one).
- A rogue app calling the installer directly (only Files does; the checks are in the shell).

Limits: no progress bar, only "Installing". The screen freezes while the file is copied (up to 20 s) and while Shut Down waits. apt's package lists are as Debian last fetched them: old ones can make a download fail.

### Part 1: users and safety (28 Nov 2026)

Linux apps no longer run as root. Each LiteKern user's apps run as a Linux account of that user's own (the owner chose this over one shared account). The owner then tried it in the VM: it all worked well.

How it works (`platform/linuxuser.c`):

- The account is made the first time that user opens a Linux app: `lkx1`, `lkx2`..., user IDs from 2000000000, password locked, no extra groups, a private home in `/var/lib/lkx/home`. Debian keeps which user has which in `/var/lib/lkx/users`. An ID is never used twice.
- An app gets its own environment, `/dev/null` for its input and output, its own session, a private `XDG_RUNTIME_DIR` in `/run/lkx`, and no way to gain rights (`no_new_privs`).
- Logging out or switching user stops everything that account is running, background programs too. So do Shut Down, Restart and the next start of the shell.
- Renaming a user keeps their account. Removing one deletes the account; the home folder is deleted too, or with Keep Files it stays, for root alone.
- A disk image that other Linux accounts could read is closed to them before the first app starts.
- If any of this fails, the app doesn't start. It's never run as root instead.

Tested in the VM:

- From the terminal, 17 attempts were refused, among them reading the disk image or `/etc/shadow`, writing in `/etc`, opening the keyboard, screen, console or memory, signalling the shell, and `su`.
- As a second user: the first user's home, runtime folder and `/tmp` file couldn't be opened.
- A background program ended at log out, at Shut Down, and, left over, at the next start.
- Add, rename, remove with Keep Files and with Delete Files.
- With a damaged account list the terminal didn't start and no window stayed.
- Over 21 rounds of opening and closing, the shell's memory and open files didn't change (40,784 KiB, 37 files), and no processes were left.
- `tests/linux/test-linux.sh` on Debian: 22 pass, and problem 6 still fails. Not run on WSL this time. There's still no automatic test of the Wayland build.

Limits:

- The shell itself still runs as root, and reads what apps send it. Stage 4.
- Users are only as separate as their LiteKern passwords: anyone can log in as a user with none.
- A LiteKern admin gets no extra rights in Linux, and `su` doesn't work in the terminal. Installing software needs Debian's console or SSH.
- Accounts are matched by name. Another disk image with a user of the same name gets the same Linux folder.
- Otherwise these are ordinary Linux accounts: they can use the network and read what Debian lets any account read. Nothing limits how much memory, disk or how many processes they use.
- A removed user's files outside their home, in `/tmp` for one, stay.
- If the shell crashes, an account's background programs run until it next starts.
- Not tried: whether an account could set up SSH access to itself.

### Part 2: app windows (28 Nov 2026)

Tested with `mousepad` 0.5.10, a GTK 3 text editor, added to the app list as Text Editor. Installing it in the VM took 53 packages from deb.debian.org (19.5 MB; the owner said yes).

How it works (`platform/wayland/wayland.c`):

- A window shows the app's own title. Characters beyond ASCII show as `?`, except dashes.
- An app can have more than one window. The first is the one the dock knows; if it closes and another stays, that one takes its place. Up to 4 more, and 8 windows in all on the desktop.
- A window belonging to another (a dialog) opens over it, stays in front of it, and they minimise and come back together.
- GTK 3 leaves its own frame off, so LiteKern X's is the only one.
- A window can't be made smaller than the app allows. An app can ask to be maximised or minimised, except while the screen is locked.
- The app chose the pointer's shape over its window and could hide it. **Removed on 29 Nov 2026 at the owner's wish:** the pointer is always LiteKern X's arrow, and apps' pointer requests are ignored.
- **Close now asks and waits.** Before, an app still open 2 s after Close was stopped, which would have lost work while it asked whether to save. Now only an app that stops answering is stopped, after about 10 s.
- An app's `wayland` file can add options after the program. The terminal uses it to keep the title "Terminal".

Tested in the VM:

- Title, typing, the "Save Changes" dialog (still there after 14 s), Cancel, Don't Save.
- Clicking behind the dialog kept it in front. Minimising either window took both; the dock brought both back.
- Maximise, restore, shrinking to the editor's smallest width.
- A second document window; closing the first, the dock and typing carried over.
- "Save As" fitted the screen and saved into the user's own folder, readable by that user only.
- The text pointer; hidden while typing and back on moving; the arrow over the title bar.
- With a password, locking with the dialog open: typing, a click on Don't Save, the wheel and Esc changed nothing. The editor crashing while locked left the lock screen in place.
- A frozen editor was stopped about 10 s after Close.
- 15 rounds of opening and closing both apps, with "Save As" each time: the shell's memory and open files stayed the same (31,312 KiB, 29 files), nothing left running.
- `tests/linux/test-linux.sh` on Debian: 22 pass, and problem 6 still fails. Not run on WSL. There's still no automatic test of the Wayland build.

Limits:

- **Logging out, Shut Down and Restart lose unsaved work in Linux apps.** At log out an app gets about 3 s, then it's stopped even if it's asking whether to save.
- Menus don't show yet (part 3). After clicking one, click back in the window.
- Any dialog is treated as one that must be dealt with: its main window can't be brought in front of it.
- Large dialogs fill most of the screen, and the dock covers their bottom edge. On the Eee PC's 1024x600 screen they're untested.
- The maximised top bar shows the app's name, not the window's title.
- Only `foot` and `mousepad` have been tried. Whether `mousepad` keeps its settings is unchecked.
- The screen saver with a dialog open wasn't tried.

### Part 3: menus (29 Nov 2026)

Menus, submenus, right-click menus and other popups show.

How it works:

- The shell draws them above windows, the dock and the top bar, never over the lock screen (`kernel/desktop.c`, only in the Wayland build). They can reach past their window; wlroots flips, slides or shrinks them to stay on the screen.
- While a menu is open the mouse goes to it, or to its window (to move along a menu bar). A click anywhere else only closes it. Tooltips take nothing.
- They close when the screen locks or the screen saver starts, when their window moves, resizes, minimises or loses focus, and when their app ends. At most 8 at once.

Tested on Debian in a hidden copy at 1024x600, with `mousepad`: the File and Edit menus, a submenu, moving along the menu bar, closing by clicking outside, typing afterwards, right-click menus (one opening upwards near the bottom), Select All, locking with a menu open, Quit with unsaved work asking to save, 20 rounds of opening and closing, and the editor killed with a menu open.

Limits:

- Not tried: tooltips, the screen saver with a menu open, moving through a menu with the arrow keys, scrolling a long menu, dragging from a menu title to an item in one press, and the shell's memory over many rounds.
- Only `mousepad`'s menus have been tried. There's still no automatic test of the Wayland build.

### Part 4: the app list (29 Nov 2026)

Apps installed on Debian show in LiteKern X's app menu, after its own, without adding anything by hand.

How it works (`platform/desktopapps.c`):

- It reads the `.desktop` entries in `/usr/local/share/applications` and `/usr/share/applications`, at boot and each time the app menu opens, so one installed meanwhile appears without a restart. What users put in their own home isn't read.
- Left out: hidden entries, ones that need a terminal, another desktop's own, ones whose program is missing, `footclient`, and entries for a program already in `linux/debian/apps/` (`foot`, `mousepad`).
- The `Exec` line is split into words without a shell; places for files to open are dropped. Like every Linux app, it runs as the user's own account.
- Room for 32 apps in all, four rows at 1024x600. Long names are shortened.

Tested on Debian in a hidden copy at 1024x600 with temporary made-up entries: eight that must stay hidden did; one with a quoted value launched and took typing; one added while running appeared; with 40 more, the list stopped at 32. The VM's own seven entries are all ones to leave out, so **no really new app has been tried**.

Limits:

- An installed app showed its first letter, not its icon (since added: "App icons" below).
- A removed app stays listed until the shell restarts; opening it does nothing.
- Names are the untranslated ones, plain ASCII, at most 23 characters.
- Nothing checks that an app can work: ones needing X11 (part 6), a D-Bus session or more of Wayland may not.

### Part 5: copy and paste (29 Nov 2026)

Linux apps copy and paste between each other: the clipboard, and selected text pasted with the middle button. In the terminal the keys are Ctrl+Shift+C and Ctrl+Shift+V.

- All apps share one seat (`platform/wayland/wayland.c`); the data goes from app to app, not through the shell.
- Nothing new is taken while the screen is locked or the screen saver is on. Only one user's apps run at a time, so nothing crosses users.

Tested in a hidden copy: copied in `mousepad`, pasted in `foot`; selected in `foot` by dragging, copied, pasted in `mousepad` with Ctrl+V and with the middle button.

Limits: no drag and drop. What was copied is gone when the app it came from closes. LiteKern X's own apps take no part. Not tried: pictures or large amounts, and the lock screen's refusal.

### Part 6: X11 apps (29 Nov 2026)

X11 apps run, through Xwayland 22.1.9. Installed in the VM, with the owner's yes: `xwayland`, `x11-apps` and 7 packages with them (10.3 MB from Debian).

How it works (`platform/wayland/xwindows.inc`, `platform/tools/lkx-xwayland.c`):

- **Xwayland never runs as root.** wlroots would start it as the shell; instead it starts `lkx-xwayland` (`WLR_XWAYLAND`), which closes everything of the shell's it isn't handing over, becomes the user's Linux account and runs Xwayland. Its root parent stays only until the server says it's ready (on a pipe: that account may not signal root). Without the starter there's no X11.
- It starts when an app first connects. Every Linux app gets `DISPLAY`; GTK still prefers Wayland. Another user's apps get a new one.
- X windows get LiteKern windows. Each is told it sits where its content shows, so its menus and tooltips open in place, in the popup layer. A window belongs to the app whose session made it, or (no process ID) the app started last with nothing to show.
- Close asks. Only an app that has drawn nothing for 10 s since being asked is stopped, when asked again.

Tested in a hidden copy: `xeyes`; typing, clicking and Close in `xedit` (it warned of unsaved changes); `mousepad` forced to X11: its menus in place, Quit's Save Changes window, copying into the Wayland terminal; closing and reopening. While running, Xwayland was the user's account's, held no descriptor on the disk image, and screen captures from another account and from root without its key were refused.

Limits:

- The shell, still root, reads what the X server and apps send its window manager (wlroots). As with all Linux apps: stage 4.
- X apps of one user can see each other's input and windows, as X11 always allows.
- Not tried: an X11-only app from elsewhere, dialogs placing themselves, resizing and maximising, an X menu left open when clicking another LiteKern window (it may stay until the app closes it), a second user, copying from Wayland to X11, a frozen X app.
- A window doesn't take the app's own size unless it's an extra window; small apps are stretched to the usual window. `xeyes` leaves a trace of its first, small drawing.

## The loader and the Install button (asked by the owner, 29 Nov 2026)

First: the owner downloaded Galculator with `apt-get download galculator` in LiteKern X's terminal, installed it from Files and ran it: it all worked. They also installed Pragha the same way, with 64 more packages (15,882 KB downloaded), per the log: downloading what a package needs works, which part 7's own tests hadn't tried.

- One loader for the whole system, drawn by the shell: a turning ring and a line, over a window's content (`kernel/wm.c`). While an app with a program of its own starts, it appears by itself ("Starting Calculator…") if the first picture takes more than a quarter of a second.
- An app shows it with one call, `k86_busy("Checking…")`, and takes it away with `k86_busy(0)` (`sdk/kern86.h`). Files uses it for reading, checking and installing a package, and for opening a picture. Shared code, so the standalone version has it too.
- The ring stops while the shell itself is busy, as while a `.deb` is copied.
- The package screen has a large Install button in the middle, in place of the small one in the header.

Tested in a hidden copy: the loader while a package was checked and while a made-up slow app started, gone when it appeared; the big button through to an installed test package. Not caught on screen: the loader during an installation or opening a picture. The standalone build's loader hasn't been looked at.

## App icons (asked by the owner, 29 Nov 2026)

Installed apps show their own icon in the app menu and the dock (`platform/appicon.c`). The `.desktop` entry's `Icon=` is looked for as a PNG in the `hicolor` theme (48x48 first, then bigger ones shrunk to 48x48, then 32x32) and in `/usr/share/pixmaps`; a full path must be under `/usr/share` or `/usr/local/share`. The shell reads it with Files' PNG decoder, files up to 1 MB and pictures up to 512x512. Otherwise the app shows its first letter, as before. SVG and XPM icons aren't read, and other icon themes aren't searched.

Tested in a hidden copy: Galculator's and Pragha's own icons, Galculator's in the dock, a 128x128 one shrunk; a broken file, two paths outside those folders and no icon showed letters.

## Starting at boot (added by the owner, 29 Nov 2026)

`linux/debian/autostart/install.sh DISK.img` makes Debian start straight into LiteKern X: no GRUB menu, no Debian login. LiteKern X's own login stays for users with a password.

- A systemd service, `litekernx`, runs the shell from the build folder with the disk `/var/lib/lkx-desktop/disk.img`. An existing disk there is never replaced. After a rebuild: `systemctl restart litekernx` (it closes open apps). Rebuilding doesn't update the app data inside that disk.
- With `LKX_SYSTEMD` set, Shut Down and Restart are done by systemd. `LKX_TARGET` isn't set, so Debian keeps its network.
- If the shell can't stay running (4 starts in a minute), Debian's login appears on the screen.
- Getting back into Debian: hold Shift or tap Esc for the GRUB menu, or use SSH where it's set up. The script's header says how to undo it.

Tested in the VM: restart from outside, Restart and Shut Down from LiteKern X's menu, a start from off, and a deliberately broken start (the login appeared). Not tried: the GRUB menu keys, a shell that crashes after running for a while, UEFI, real hardware. `tests/linux/test-linux.sh` on Debian (run later that day): 24 pass, and problem 6 still fails.

On a screen bigger than the 1024x600 wallpapers, the Linux builds now enlarge them to fill it (they were centred, with flat bars around). At 1280x800 about 6% of the width is cut off.

## A boot screen (asked by the owner, 29 Nov 2026)

LiteKern X's logo and its loader's ring of dots replace the startup messages. `linux/debian/bootsplash/install.sh` sets it up, after the autostart script. It needs Debian's `plymouth` package (with `libplymouth5`, 248 kB together).

- It is a Plymouth theme that uses only pictures. Plymouth starts from the early startup files (initramfs), and the graphics driver is in them too (`FRAMEBUFFER=y`). That made those files about 7 MB bigger (47 MB). In the VM the driver started at 1.2 to 5.7 s on the kernel's clock; before, about 7.4 s.
- The startup line has `splash`. Esc during startup shows the messages.
- GRUB's two "Loading" lines are removed by editing `/etc/grub.d/10_linux` (a copy is kept beside it). A Debian update of GRUB may put them back or ask which file to keep.
- The `litekernx` service tells Plymouth to let go of the display, keeping its picture, and ends it once the shell has started. Then LiteKern X's own short splash (black, with a progress bar) shows before the desktop.
- How to undo it is in the script's header. The older kernel's startup files weren't rebuilt.

Tested in the VM: three restarts. The first found that the dots were missing, because the copy to the VM had damaged `dot.png` (a local copying script, not the repo). With it fixed, the logo and moving ring showed on a real boot, the service started once, Plymouth ended, and no unit failed. Startup took 9.5, 6.6 and 20.4 s; earlier boots took 5 to 17 s, and the slow last one wasn't explained. A short black screen remains before the logo. Not checked: the handover frame by frame, Esc, shutting down, a failed start of the shell with the boot screen installed, a disk password, and real hardware (the Eee PC has a different graphics driver). `tests/linux/test-linux.sh` wasn't run again: no program code changed.

## Stage 4: the Eee PC

### Part 1: a USB image (29 Nov 2026)

`linux/debian/usb/make-image.sh OUT.img`, run as root on Debian 12 i386 after a `WAYLAND=1 KEYBOARD=qwerty` build, makes a 2 GB image: Debian 12 with what `usb/packages.txt` lists, a new LiteKern X disk, starting at boot with the boot screen. It needs `debootstrap` and downloads about 170 MB from debian.org, signatures checked. It writes only to the image file. About 1 GB is used and 860 MB is free; a bigger stick's extra room isn't used. It starts through a PC's BIOS, not UEFI.

**It is a test image.** The shell still runs as root. No password is set for anyone, there is no SSH server, and if the shell can't stay running, the screen shows a root command line that signs in by itself. No network is set up. It includes Wi-Fi firmware that isn't free software, for RaLink cards.

Flashing: write `litekernx-debian-usb.img` to a second stick, byte for byte (Rufus in "DD image" mode, or balenaEtcher). That erases the stick. Keep the image outside `build/` if it should survive a `make clean`.

The first build had no area for files and settings, because the Makefile adds it only when building into `build/`. The script now asks for it and stops without it. The image made then was repaired by replacing its starting disk, built with the fixed command, not by running the whole script again.

Tested: the image read-only (startup line, no missing libraries or programs, nothing from the building VM found: its name, SSH keys, passwords); in a temporary VirtualBox VM with 1 GB of RAM and the image as a SATA disk, it reached the desktop in about 30 s with two processors, and about 2 min 20 s with one, where even the kernel's own start was many times slower (not explained); on a copy of the image, with the shell hidden: storage read and write, Files, and the Terminal running as `lkx1`. Not tested: real hardware, starting from a USB stick, saving across a restart, X11 apps, installing a `.deb`, the failed-start console, and the repaired script from start to finish.

### Part 2: on the Eee PC (started 29 Nov 2026)

The owner flashed the image to a second stick with Rufus, and **it booted** on their Eee PC. First finding: the keyboard was QWERTY, copied from the VM's setup; the Eee PC's is French. The layout is now an install choice (`KEYBOARD=azerty` or `qwerty`): AZERTY for the USB image, QWERTY otherwise. The image was changed in place (the service file and these scripts), not built again. Tested hidden on a copy: the Terminal typed `azqw` for the keys that are `qwaz` on a US keyboard. LiteKern X's own screens type plain letters for accented keys, as their fonts are ASCII. The AZERTY image hasn't been tried on the Eee PC yet.

Second finding: no network page in Settings, as the image left the network alone. **On the USB image LiteKern X now runs the network** (`LKX_NETWORK=1`, which, unlike `LKX_TARGET`, changes nothing else), with the code from the Buildroot build (`platform/net.c`): Debian's Wi-Fi service is masked, addresses come from `udhcpc`, and the clock from `systemd-timesyncd`. A Debian installed otherwise, as in the VM, keeps its own network. Three packages (519 kB) were added to the existing image, which again wasn't built from scratch. Wi-Fi passwords are saved as typed on LiteKern X's disk, which only root can read among Linux accounts; the stick isn't encrypted.

Tested: in a temporary VM, a wired address from DHCP, the DNS server set, the clock synced; hidden, with a made-up card, Settings had its Network page. Not tested: Wi-Fi on Debian (scanning, joining, a wrong password, rejoining after a restart), a shell restart with the network up, installing a `.deb` that downloads from the stick.

**On the Eee PC the owner then flashed this image and Wi-Fi connected** (reported by the owner, 29 Nov). Not reported yet: whether it reconnects after a restart, and whether the AZERTY keys are all right.

Third finding: **installing was very slow** (Pragha was still going after the screen saver started, and the owner stopped it to flash again; nothing showed how far it was). Two changes:

- **Progress:** apt reports its state to a file (`APT::Status-Fd`), and the loader in Files shows "Downloading 40%, 2 min" or "Installing 65%, 6 min" (the minutes since it began). The percentage can stand still for long stretches.
- **Speed, on the USB image only:** dpkg's `force-unsafe-io`. In the VM, on a copy of the image behind a disk slowed by 20 ms on each write and flush, installing 1500 small files took 53 and 55 s normally, 8 and 6 s with it. The gain on a real stick isn't measured. Power lost during an installation is likelier to break the system.

Fourth finding: a long black screen between GRUB and the boot screen. **GRUB now shows the logo** (`bootsplash/grub-logo.png`, drawn by `tools/make-grub-logo.py`) while it loads Linux, and keeps its screen mode for Linux. The boot screen's installer sets this up, so a Debian set up with it gets it too. The picture is 1024x600, stretched to GRUB's mode: right where the screen scales that to its whole panel. In a temporary VM the logo showed from about 8 to 18 s, then **about 5 s of black** remained until the spinner, with the desktop at 30 s. The VM chose 1024x768 and showed the logo tall.

The image was updated in place again. Tested: that startup; on a copy of the image, hidden and with no network, a slow test package installed through Files, showing "Installing 60%". Not tested: the "Downloading" line, a minute count above 0, and all of this on the Eee PC. `tests/linux/test-linux.sh` wasn't run.

**On the Eee PC with that image** (reported by the owner, 29 Nov): Pragha installed and works. Progress showed 44% after 5 minutes; the total time wasn't reported, and no earlier install finished there to compare with.

Still to check on the Eee PC: Wi-Fi after a restart, startup time, screen, touchpad, settings kept across a restart, speed and memory, battery, brightness.

### Taking the shell off root: the design (30 Nov 2026, not built)

From reading `platform/`. `lkx-shell` becomes an ordinary account of its own (with the screen and input devices, and its own disk file). A small new root program, started by systemd, starts it with one private socket and does only these, checking each request itself:

| Needs root today | Where |
|---|---|
| Make and remove `lkxN` accounts, stop all they run | `linuxuser.c` |
| Start an app as its account, and Xwayland | `linuxuser.c`, `wayland.c`, `tools/lkx-xwayland.c` |
| Read a user's Linux files as that user | `linuxfiles.c` |
| Check and install a `.deb` | `debinstall.c` |
| The network and Wi-Fi | `net.c` |
| Shut Down, Restart, brightness | `system.c`, `machine.c` |

Screen and keyboard (`drm.c`) should work without root through device groups and owning tty1: to be proved first, as the rest depends on it.

**The password.** LiteKern's users are on the disk the shell writes, so the root program can't trust them: a taken-over shell could change them. For installing, it keeps its own record, root only, set the first time and changed only with the old one. A taken-over shell could still read that password as it's typed, since it reads the keyboard, and could take over the first setting of it. It could also act as any `lkxN` account, and read LiteKern's files and saved Wi-Fi passwords.

Order, each part ending tested and committed. The shell stays root until the last:

1. Prove screen and keyboard without root. Then the root program and its socket, with accounts, starting apps, Xwayland and Linux files.
2. Installing, with the root program's own password record.
3. Network, power, brightness.
4. Run the shell without root, remove the stick's password-free root console (and decide how to look into a failed start instead), run the tests, update the image, try it on the Eee PC.

Estimate: 3 to 6 hours of work in all, part 1 about half. No downloads expected. The owner: the VM running, one new flash at the end, tests on the Eee PC.

#### Part 1: the root program, apps and Linux files (30 Nov 2026)

Nothing that's installed uses it yet: without it the shell is root and works as before.

How it works (`platform/rootlink.h` has the requests):

- `lkx-root [--user NAME --groups a,b] -- lkx-shell ...` starts the shell with a socket. Each request carries a socket for its own answer, so the shell and what it starts can ask at once.
- It makes and removes accounts and stops what they run; starts an app as its account (`platform/applaunch.c`, shared with a root shell), tells the shell how it ended, and stops only apps it started; starts the reader of a user's files (`linuxfiles.c`), which writes straight to the shell's pipe; and runs `lkx-xwayland` as root when the shell's copy of it asks.
- LiteKern X's own apps are closed to the socket. When the shell ends, `lkx-root` stops every account and ends with the same result.

Tested in the VM:

- Screen and keyboard without root: as `nobody` with the `video` and `input` groups and tty1, the shell drew on the real screen and Super+L locked it.
- Hidden, the shell as `nobody` through `lkx-root`: Terminal ran as `lkx1` and couldn't read the disk, `/etc/shadow`, the keyboard, screen or console; it held no socket. `xeyes` showed through Xwayland, also as `lkx1`. Terminal's exit was seen. Files listed and opened a Linux file and left out a link to `/etc/shadow`.
- The same Terminal and `xeyes` check the old way, shell as root.
- `tests/linux/test-root.sh` (new): 21 checks, a stand-in for a taken-over shell, all pass.
- `tests/linux/test-linux.sh` (the build without Wayland): 24 pass, and problem 6 still fails.

Not tested: log out, adding, renaming and removing users through `lkx-root`; closing or force-stopping a window's app from the desktop; two users; the AZERTY layout; the desktop without root for longer than 20 s, or with `lkx-root` on the real screen. Installing, the network, power and brightness don't work for a shell without root until parts 2 and 3.

Limits: a taken-over shell can run any program as any LiteKern user's Linux account, and remove those accounts and their files. `lkx-root` does one request at a time: making an account holds the others up for a few seconds.

#### Part 2: installing (30 Nov 2026)

With `lkx-root`, the whole installer (`platform/debinstall.c`) runs in it; the shell only passes `SYS_DEB` along. Without it, installing works as before, with the user's own password.

- **The install password** (`platform/rootpass.c`) is `lkx-root`'s own: chosen at the first install (6 characters or more, typed twice), kept hashed in `/var/lib/lkx-install/password`, readable by root only. A damaged record stops all installing, and no new password is taken.
- **No screen changes it.** To choose again, delete that file as root. On the USB image that needs another way in once part 4 removes the password-free console.
- Whether the user is an admin, and whether the screen is locked, is the shell's word: only the password counts against a taken-over shell, which could still read it as it's typed, or choose it first. The growing delay after wrong ones starts again if the shell restarts.
- While a package is being copied (up to 20 s) `lkx-root` answers nothing else. If the shell ends during an installation, `lkx-root` waits for it to finish.

Tested in the VM, on throwaway layers over Debian's folders, so nothing was really installed: `tests/linux/test-root.sh`, now 42 checks, all pass (among them a short, wrong or empty password, a claimed non-admin, the record unreadable and not holding the password, a damaged record); hidden, through Files with the shell as `nobody`: choosing the password, typing it again, progress, installed. The old way, shell as root, installed with the user's password and made no record.

`tests/linux/test-linux.sh`: 24 pass, and problem 6 still fails. The original build still builds (kernel 857 of 896 sectors).

Not tested: two passwords that don't match and a short one on the screen, an installation that downloads, Shut Down or a shell restart during one, the damaged-record screen.

#### Part 3: network, power and brightness (30 Nov 2026)

- **Network:** with `lkx-root`, `platform/net.c` runs in it, where `LKX_NETWORK` is set, and the shell passes each call on (the status at most twice a second). **Saved Wi-Fi networks are now `lkx-root`'s file**, `/var/lib/lkx-net/wifi.txt`, root only, not on LiteKern X's disk: a taken-over shell can still join and forget networks and see a password as it's typed, but can't read saved ones. Networks saved by an earlier image aren't carried over.
- **Restart and Shut Down:** `lkx-root` asks systemd, only where `LKX_SYSTEMD` is set.
- **Brightness** hadn't worked on the USB image at all: only the Buildroot build set it. The image now sets `LKX_OWN_BACKLIGHT`; with `lkx-root`, it writes the value, picking the backlight itself and never going below 5%.

Tested in the VM: `tests/linux/test-root.sh`, now 60 checks, all pass three times (its check that started programs hold no signals back was seen to fail with that fix taken out). It uses a stand-in backlight, and a network of its own with a made-up card; one saved network was read from the file and forgotten. Hidden, shell as `nobody`, on a private virtual cable with busybox as router and DHCP client: an address, and the network icon; Restart and Shut Down from the menu asked a stand-in `systemctl` for `reboot` and `poweroff`.

`tests/linux/test-linux.sh`: 24 pass, and problem 6 still fails. The original build still builds (kernel 857 of 896 sectors).

Not tested: Wi-Fi through `lkx-root` (searching, joining, saving a new network), brightness on a real screen or from Settings, a real restart or switching off, Debian's own `udhcpc` script, power during an installation.

#### Part 4: the desktop without root (30 Nov 2026)

`linux/debian/autostart/install.sh` now sets Debian up this way, in the VM and on the USB image:

- The shell runs as the account `litekern` (no password, no login) with the `video` and `input` groups, started by `lkx-root`. Its disk, `/var/lib/lkx-desktop/disk.img`, is that account's alone.
- What runs is a copy in `/usr/local/lib/litekernx` that only root can change. **After building, run `install.sh` again** (it keeps the disk, keyboard and fallback), then restart the service.
- `lkx-root --console` puts tty1 in graphics mode, which the shell may not, and gives it back. If `lkx-root` dies, the shell is killed with it. A stop that was asked for is not reported as a failure.
- If LiteKern X can't stay running: Debian's login (`FALLBACK=login`, the VM), or **on the USB image a screen with the log and nothing to type into** (`FALLBACK=screen`, `litekernx-failed.service`). The password-free root console is gone. So there's no way into the stick to repair it, or to reset a forgotten install password: flash it again. Whoever holds the stick can still read or change it, from another computer or from GRUB's menu.

The owner's VM was switched, keeping a way back: `/var/lib/lkx-desktop/disk.img.before-offroot` (root only) and `/root/litekernx.service.before-offroot`; the older service runs the shell as root from `/root/lkx/build-linux-wayland`. The USB image was updated in place; the one before is `build/litekernx-debian-usb.before-offroot.img`.

Tested in the VM, on its real screen: the switch and a reboot into the lock screen; a deliberately broken start showing the failure screen (the first try left the screen black: a setting cleared it, since removed); stopping the service (inactive, nothing triggered); `lkx-root` killed outright (its shell died, both came back); a real Restart and Shut Down chosen in a hidden desktop on a test disk, through the installed `lkx-root` and systemd. The USB image in a temporary VM: desktop without root, AZERTY, a wired address through Debian's `udhcpc`. That run showed a stop counted as a failure; it was fixed and checked in the VM, then only the new `lkx-root` was put into the image, which wasn't started again.

With the finished code, in the VM: all 60 checks of `tests/linux/test-root.sh` passed. `tests/linux/test-linux.sh` passed 24 checks and failed the known one ("a maximised window's tabs and buttons are in the top bar, and work there"). Afterwards the desktop was running, `lkx-root` as root and `lkx-shell` as `litekern`.

Not tested: using the desktop without root by hand (the VM's lock screen needs the owner's password), the failure screen on the image, Eee PC hardware (screen, touchpad, Wi-Fi, brightness, battery), and `make-image.sh` run from the start.

## Progress

- [x] 1. Debian in a VM (problems 3 to 7 still open)
- [x] 2. One Linux app in a window (limits above)
- [x] 3. Normal use of Linux apps (all 7 parts done; limits above)
- [ ] 4. The Eee PC
- [ ] 5. Other PCs and an installer
