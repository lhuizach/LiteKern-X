# LiteConnekt: linking LiteKern Go and LiteKern X

## Context

LiteKern Go (the A5 phone) and LiteKern X (Debian, on the Eee PC) can't talk to each other. **LiteConnekt** will let you send and copy files, see the phone's pictures, notifications and apps, and use the phone from the PC. `docs/ACCOUNT-PLAN.md` (Go) is planning only, so LiteConnekt must not depend on it.

**Your choices:** same Wi-Fi first; pair with a code now, add the account later; "apps" means using phone apps in a window on the PC; LiteKern X is the only computer.

## Start: LiteKern X only

You're working on LiteKern Go, so **nothing in `LiteKern-Go` is edited, built, committed or branched, and nothing touches the phone, until you say so.** I may read its files to follow how they do things.

- **Now, in X:** the shared code, pairing, X's shell side and X's LiteConnekt app.
- **Standing in for the phone:** a test program, `tests/connekt/fakephone`, built from the same shared code. It pairs, sends, and serves sample files, photos and notifications. A second hidden copy of X tests X-to-X transfers.
- **Limit:** until the Go side exists, nothing is proven with a real phone, and the message format may still change.

## What the code gives us, and what's missing

| Have | Missing |
|---|---|
| Same app model in both (KERN86, apps talk to the shell over `platform/kip.h`) | The two `kernel/` trees have diverged, and syscall numbers clash (38 and 39 mean different things) |
| In Go only, `platform/drive.c`: a socket where the shell serves files to another program, hiding `/LiteKern` and refusing while locked. A pattern to follow | LiteKern X has no notifications |
| `fat_read` reads from any position | `fat_write` only replaces a whole file from memory |
| Copy and paste between Linux apps (`platform/wayland/wayland.c`) | LiteKern's own apps have no clipboard, on either system |
| `backend->present(x, y, w, h)` says which screen areas changed; `kernel/deflate.c` compresses | Screen sharing and remote input |
| OpenSSL on the phone | LiteKern X's disk has only 64 MB for files |

## How it works

```
 Phone (Go)                                           PC (X)
 LiteConnekt app, Files, Gallery                      LiteConnekt app, Files
        | SYS_CONNEKT                                        | SYS_CONNEKT
 lkx-shell  (files, lock, permissions)                lkx-shell
        | local socket                                       | local socket
 lkx-connektd  (own unprivileged account) <== TLS ==> lkx-connektd
```

- **`lkx-connektd`**, a new program from shared source, does the networking, pairing and thumbnails. It has no access to the disk, screen or input. It asks the shell, over a local socket that checks which account is connecting.
- **The shell decides.** Permissions, hidden files and the lock are checked there. Everything from `lkx-connektd` is treated as untrusted. This matters because the phone's shell runs as root, so network data must not be parsed in it.
- **One call:** `SYS_CONNEKT = 100` in `kern86_abi.h` and `kip.h`, clear of the clashing numbers, plus a `K86_EVENT_CONNEKT` event.
- **Shared code:** a `connekt/` folder (protocol, `connektd`, tests). It lives in LiteKern-X for now. A sync script will copy it to LiteKern-Go later, and a test will fail if the copies differ.
- **Protocol:** length-prefixed messages with fields written byte by byte (one side is 32-bit, the other 64-bit). The first message gives the version and supported features, so the systems can be updated separately.
- **Finding each other:** a small UDP broadcast on the local network, with typing the address as a fallback.

### Pairing and security

- Each device makes its own key and certificate. Connections use TLS 1.3, and each side accepts only the saved certificate of a paired device.
- Both screens show the same **6-digit code**, and you confirm on both. Each side commits to a random value before revealing it, so someone in between can't search for a matching code.
- LiteConnekt is off until turned on. Unpaired devices can only ask to pair, and only while the pairing screen is open.
- Permissions are set **on the phone**, one switch per feature: files, photos, notifications, clipboard, screen. The shell stores them in `/LiteKern`.
- The phone is your brother's, and `FAMILY-PLAN.md` says parents don't see his pictures or messages. So LiteConnekt shows an icon while connected, and he can see what's shared and disconnect. It is not a way to monitor him.
- **Files never shared:** `/LiteKern`, other users' folders, and sign-in files. `r3lay.session` is visible in the phone's home folder, so it must be blocked by name.
- **While the phone is locked** (with a PIN or password): no files, photos, clipboard or screen, as the phone's USB drive does today. Only connection status and battery. Notification text is hidden by default.

## Stages

Each ends tested and committed (X on `debian-version`). Any download needs your yes first.

| # | What you get | Now, in LiteKern X | Later, in LiteKern Go (waits for you) | Size |
|---|---|---|---|---|
| 0 | Proof it can work | A test TLS connection in the Debian VM. Needs Debian's OpenSSL development package. | Check that the Eee PC and A5 reach each other on your Wi-Fi, including with the phone's screen off. | Small |
| 1 | Devices pair and show "Connected", with battery | `connekt/`, `lkx-connektd`, `platform/connekthost.c`, `apps/connekt/`; a systemd service (`linux/debian/autostart/install.sh`, USB `packages.txt`). | The phone's shell side, app, permission switches and init script. | Large |
| 2 | **Send files both ways** | "Send to phone" in Files (including Linux files, through the existing read path), progress, accept prompt, never overwrite, check free space and a SHA-256. Received files go to `Documents/Received`. | "Send to PC" in Files and Gallery. | Medium |
| 3 | **Browse the phone's photos and files** | Photos grid and folder view; open or save a copy. | Serving files; thumbnails made in `lkx-connektd`. | Medium |
| 4 | Phone **notifications** on the PC | Pop-ups and a list. | Forward from `SYS_NOTIFY`. Only apps that already notify (such as Clock and R3lay). | Medium |
| 5 | **Copy and paste** between devices | A text clipboard in the shell, Copy and Paste in `kernel/widget.c`, bridged to the Linux clipboard. First a "Send clipboard" button. | The same clipboard on the phone. | Medium |
| 6a | List phone apps and open one | The list in the LiteConnekt app. | Reuse the `desktop_open_later()` path. | Small |
| 6b | **See the phone's screen** | Waits for the Go trial of frame rate, delay, CPU and heat. The viewer scales to fit the Eee PC's 600-pixel height. | Capture changed areas from `present`, shrink to half size, compress. | Large, uncertain |
| 6c | **Control** it with mouse and keyboard | Send mouse and keys. | Feed `plat_pointer()` and `plat_key()`, plus Back and Home. | Medium |
| 7 | Devices find each other through **LiteAccount** | After `ACCOUNT-PLAN.md` phase 3: a Supabase `devices` table (name, type, certificate fingerprint, local address) that only its owner can read. Each new device still needs one confirmation. Files never go through Supabase. | The same. | Medium |

I'd work through the X column from stage 0 to stage 5, stopping after each stage to report. Stage 2 with a real phone is the first really useful point.

### Details to get right

- **File size:** stage 2 starts with a 64 MB limit, using the existing `fat_write`. Larger files later need a chunked writer in `kernel/fat32.c` that keeps the old file safe if it fails, tested with `fsck.fat` through `tests/fat/`.
- **Space on X:** before stage 2, make new disks bigger (proposed 512 MB with `FAT_MB`, after checking it fits the 2 GB image). `install.sh` keeps an existing disk, so that one needs its files copied to a new disk, with a backup kept.
- **Shared file rules:** X's `connekthost.c` follows the path walking and `hidden()` checks in Go's `platform/drive.c`. When Go gets LiteConnekt, move them where both its users share one copy, so the rules can't drift apart.
- **Screen control:** the phone asks every session and shows a Stop button. It stops when the phone locks. Remote input can't enter a lock PIN or password, change LiteConnekt permissions or pairing, or use a parent PIN screen.
- **Not possible:** calls and texts (the phone's modem is never started) and Android apps. Screen use only works while both are on the same Wi-Fi.
- **Windows and away from home:** not in this plan.

## Files

- **New in X now:** `connekt/` (protocol, `connektd`, TLS, discovery, pairing), `platform/connekthost.c/.h`, `apps/connekt/`, `tests/connekt/`, `docs/LITECONNEKT-PLAN.md`.
- **Changed in X:** `kernel/kern86_abi.h`, `kernel/sys_app.c`, `platform/kip.h`, `platform/main.c` (wait on the new socket), `sdk/kern86.h`, `platform/Makefile` (build `connektd` with OpenSSL), `apps/files`, `kernel/desktop.c` (notifications), `platform/wayland/wayland.c` (clipboard), `linux/debian/`. The Buildroot and bare-kernel builds must still build, without LiteConnekt.
- **Go, later:** the same shared changes, plus `apps/connekt`, `apps/files`, `apps/gallery`, a status icon and prompts in `kernel/desktop.c`, a `lkxconnekt` account and init script under `linux/`, `tools/sync-connekt.sh`, and a line in `ACCOUNT-PLAN.md`.

**First step after approval:** save this as `docs/LITECONNEKT-PLAN.md` in LiteKern X, then do X's part of stage 0. `docs/BROWSER-JS-PLAN.md` (untracked) is left alone.

## Testing

**Now (X only):**

1. X's hidden `headless` backend paired with `fakephone`, and with a second hidden X, on test ports, driven by scripted input with screenshots. New `tests/connekt/test-connekt.sh`.
2. **Attacks that must fail:** unknown certificate; man in the middle during pairing; `..` paths, `/LiteKern`, `r3lay.session`; oversized or cut-off messages; switched-off permissions; requests while locked; a stand-in for a taken-over `connektd` (like `tests/linux/test-root.sh`).
3. **Reliability:** connection drops mid-transfer, full disk, restart of either side. No half files left, and the disk passes `fsck.fat`.
4. **Existing tests:** `tests/linux/test-linux.sh` (one known failure) and `test-root.sh`.

**Later (with Go, once you say):** Go's PC build paired with X; Go's own tests; check that the `lkxconnekt` account can't read the data disk or Wi-Fi passwords, and that the RAM disk stays under 18 MB. Then the Eee PC with the A5, recording transfer speed and memory use. Anything untested gets written down in the plan.

## Stage 0 results (30 Nov 2026): X part done

`connekt/tls.c` is the real code for the later stages, not a throwaway trial. Each device makes a P-256 key and certificate, kept in a file only its owner can read. Connections use TLS 1.3 only, and both sides must show a certificate. A device is known by the certificate's fingerprint, which the caller checks after the handshake (`connekt/tls.h`).

```sh
sh tests/connekt/test-tls.sh
```

- All 10 checks pass in WSL (Ubuntu, 64-bit, OpenSSL 3.5) and in the Debian VM (32-bit, OpenSSL 3.0.22), each over 127.0.0.1. In WSL, with the fingerprint check deliberately broken, the two checks that refuse a stranger fail.
- The VM (32-bit) connected to WSL (64-bit) with `tls_test connect` and `listen`: TLS 1.3, data both ways, and each saw the other's right fingerprint. Both run on one PC, through VirtualBox's network, so this isn't a test over a real network, and this by-hand mode doesn't refuse anyone.
- `libssl-dev` was added to the VM (2.5 MB, from Debian's security updates). Building LiteConnekt on X will need it, and the USB image will need `libssl3` (to check in stage 1).

Still to do, with LiteKern Go: whether the Eee PC and the A5 reach each other on the home Wi-Fi, including with the phone's screen off.

## Stage 1 results (1 Dec 2026): X part built and tested

Two devices pair by comparing a 6-digit code, connect again by themselves, and show "Connected" with the other's battery. On X: `connekt/` (`lkx-connektd`), `platform/connekthost.c` and the LiteConnekt app. No files move yet.

### Building and testing

`CONNEKT=1` builds LiteConnekt. It's on with `WAYLAND=1` (the Debian build). The bare kernel is the same size as before (865 sectors), and builds without `CONNEKT=1` don't include it.

```sh
bash tests/connekt/test-connekt.sh
```

```sh
bash tests/connekt/test-shell.sh
```

### Differences from the plan above

- The app is in `connekt/app/connekt/`, not `apps/connekt/`. The shell lists it by the `kerns.json` beside the program, so other builds don't have it.
- There is no `K86_EVENT_CONNEKT`: the app asks twice a second.
- `SYS_CONNEKT` answers only the LiteConnekt app. Another app could otherwise pair a device by itself.
- Turning it on, pairing and forgetting need an admin. Pairing closes when the screen locks, or when the app stops asking.
- `fakephone` stands in for the phone's shell and talks to a real `lkx-connektd`. `fakedaemon` is a taken-over `lkx-connektd`, and `attacker` a hostile device.
- The per-feature permission switches are the phone's, and don't exist yet. No feature needs one yet.

### Tested

- `test-connekt.sh`, 32 checks, all pass in WSL and in the Debian VM. Among them: pairing refused while closed; a wrong or missing reveal; an oversized frame; with someone in the middle, the two codes differ; one yes isn't enough; reconnecting after a restart; forgetting; no listening when off or without the shell. In a copy with the pairing-closed check and the commitment check removed, the checks for them failed.
- `test-shell.sh`, 17 checks, all pass in the 32-bit Debian VM: the hidden desktop pairing with `fakephone` by scripted keys, and the points above. In WSL the first 13 passed; the 4 added afterwards weren't run there.
- The service, in the VM, as a temporary copy with `fakephone` as the desktop's shell: it ran as `lkxconnekt`, connected, paired and showed the battery. Inside it, LiteKern X's disk, the Linux homes, `/etc/shadow`, a keyboard device and the screen device couldn't be read. Outside the service the account can list `/var/lib/lkx/home` (the account folders themselves are closed). The saved Wi-Fi and install password files aren't on the VM, so they weren't checked. `systemd-analyze security` gives it 2.2.
- `test-root.sh`: 60 pass. `test-linux.sh`: 24 pass, and the known failure.
- The Debian build (`WAYLAND=1`) builds, with `lkx-connektd` as a 32-bit program.

The VM froze twice during testing (its kernel log: a CPU stuck for 902 s, then 27332 s; probably the PC asleep). The first time, 6 desktop checks failed. All passed when run again.

### Not tested

- Using LiteConnekt on the VM's real screen (it is installed there: see below).
- Using the app with a mouse: the tests use keys, including pairing by typed address. Choosing a found device and connecting wasn't tried.
- Two computers on a real network, including finding each other by beacon: every test ran within one machine. The VM's network (NAT) can't be reached from other computers.
- The USB image (not rebuilt), and the Eee PC.
- Anything with a real phone.

### Limits, and to decide in stage 2

- While pairing is open, another device on the network can ask first. You'd see its code, which your phone wouldn't show: say they don't match. It can also keep pairing busy, and a few silent connections can hold up new ones.
- Pairing belongs to the computer, not to a user. **Decide before stage 2** whose files a paired phone may reach when LiteKern X has several users.

### Installed in the VM (1 Dec 2026)

`install.sh` ran from a fresh `WAYLAND=1 KEYBOARD=qwerty` build in `/root/lkx-connekt`. After it, `litekernx` and `litekern-connekt` were both active and enabled, `lkx-connektd` ran as `lkxconnekt` and had connected to the shell, which logged "off, 0 paired". Nothing listened on port 47800, as expected while off. The screen showed the login screen. No unit had failed. Using the app there, and a restart of the VM, are not checked.

To go back: stop `litekernx`, copy `/root/litekernx-lib.before-connekt` over `/usr/local/lib/litekernx` and `/root/litekernx.service.before-connekt` over the unit, `systemctl daemon-reload`, `systemctl disable --now litekern-connekt`, and start `litekernx`. The disk from before is `/var/lib/lkx-desktop/disk.img.before-connekt` (root only); putting it back would lose anything saved since.

## After the first try (1 Dec 2026)

The owner paired with the practice phone in the VM, restarted, and the connection didn't come back. They also asked for the connected phone to stand out, above the rest.

**Why:** the VM's log shows the pairing was kept (`on, 1 paired` after the restart). The practice phone had been started as a temporary program: it didn't start again, and it kept nothing. A practice phone has to last restarts, as a real one does (`fakephone --practice --save FILE`, run as a service).

**Two real faults found while checking, both fixed:**

- Only the device with the smaller fingerprint dialled. If it was the one that couldn't get through, they stayed apart. Now the other dials too after 12 s apart.
- A device that had been forgotten showed the other as connected for a few seconds on each try, as it checked only its own list. Now a connection counts once each side has sent a `STATUS`, which only goes to a paired device.

**The main screen** now shows each connected device (up to two) in a green card at the top, with its battery. The other paired devices are listed under it. With nothing connected, a grey card says so. What's chosen for Forget is kept by device, not by its place, as places change.

**A fault in the tests:** two checks in `test-connekt.sh` could never fail (a `$(...)` in a check's name replaced the result it was given). Fixed; with the second dial removed, the check for it now fails.

**Tested:** `test-connekt.sh`, 37 checks, three runs in WSL and one in the Debian VM, all pass; among them a restart of the other device, and each side losing the other's address. `test-shell.sh`, 20 checks, all pass in the VM, now with the mouse too: choosing the card, a row under it, and a found device. `test-linux.sh`: 24 pass, and the known failure.

**Installed in the VM** (1 Dec): both services ran the new build, the disk was kept, and the desktop logged `on, 1 paired` (the old practice phone, which is gone: forget it). A practice phone now runs there as `lkx-practice-phone` and `lkx-practice-net` (port 47952), starting with the VM and keeping what's paired. It says yes to any pairing, which is only safe because nothing outside the VM can reach it. To remove it: `systemctl disable --now lkx-practice-phone lkx-practice-net`, then delete the two units, `/usr/local/lib/lkx-practice` and `/var/lib/lkx-practice`.

**Not yet:** pairing with it, or a real restart of the VM after that.

## Across a restart of the VM (1 Dec 2026)

The owner paired with the lasting practice phone and restarted the VM: the green card came back. In the log, the two connected within about 3 s of starting, before anyone logged in.

**A fault the same log showed:** the working connection was replaced every 12 s. The old practice phone was still paired, saved at the same address and port. Dialling for it reached the new one, which is also paired, and that was taken as a newer connection from it. A router handing one device's old address to another would do the same. **Fixed:** a connection made for a paired device is dropped before anything is said unless that device answers. A new check in `test-connekt.sh` failed before the fix; with it, all 38 pass, in two runs in WSL and one in the Debian VM. **Installed in the VM:** only the two network programs were replaced and their services restarted; the desktop kept running. In the 45 s after, the practice phone reconnected once and nothing replaced it, with the old entry still paired.

## Stage 2 results (1 Dec 2026): sending files, X part

**The rule (the owner's choice):** a paired device belongs to the user who paired it. Files go to it and come from it only while that user is logged in, with the screen unlocked. Pairings made before this have no owner: they connect, but send no files until forgotten and paired again.

- **To a device:** in Files, choose or view a file, then **Send to Phone** in the header (or Ctrl+S). The button is there only when a device can take it. LiteKern X's disk and the user's Linux files both work.
- **From a device:** LiteConnekt opens by itself and asks, **Save** or **Decline** (Y or N; Enter does nothing, and Save counts only after 1.2 s). It goes in the user's `Documents/Received`, never over a file that's there: a second `a.txt` becomes `a (2).txt`.
- **One file at a time, up to 64 MB.** It counts as sent once the other side has all of it, with the right SHA-256, and has saved it. LiteConnekt shows progress, and can cancel.
- **What can't be sent,** whoever asks: `/LiteKern`, another user's folder, files loose in `/Users`, names ending `.session`, and other disks. The shell judges by the names found on the disk. This is stricter than what an admin may open in Files.
- **How it works:** `lkx-connektd` still has no disk. The shell passes it a memory file with its size sealed, to read from or fill. Only numbers say why a transfer failed. The frames are in `connekt/proto.h`.
- Files may now ask for `SYS_CONNEKT`'s status and send; nothing else.
- The practice phone saves what it gets and sends it back as `from-phone-<name>`.

**Disks:** new USB images get a 256 MB area for files (not the 512 MB proposed above: the image has about 860 MB free, wanted for apps too). The VM's disk, and any disk already made, keeps its 64 MB: files that don't fit are refused. Moving a disk to a bigger one is not written.

**Also fixed:** `make-image.sh`'s disk step had two words run together (`KEYBOARD="$keyboard""$work/..."`), so it set a wrong keyboard value and named no target. The corrected `make` line was run on its own; the whole script wasn't.

### Tested

In the 32-bit Debian VM:

- `test-connekt.sh`, 62 checks, all pass (also in WSL, before the last fix, which doesn't touch what it tests). The new ones: 5 MB, 20 MB and empty files, byte for byte; nothing sent or saved before the yes; refusing, cancelling, not sharing, and losing the right to share; over 64 MB; names with folders in them; a stranger offering a file. A hostile device that pairs properly and then sends the wrong bytes, too many, an impossible offer, data before the yes, or hangs up half way: no such file is kept.
- `test-shell.sh`, 33 checks, all pass on a clean build. The new ones go through the hidden desktop: receiving (checked on the disk), the same name twice, 3 MB, declining, a locked screen, another user's pairing, only `lkx-connektd` restarting between two offers, and sending from Files by Ctrl+S and by the header's button. With Files swapped for a hostile stand-in, every forbidden file and call was refused, and an allowed one still went.
- `test-linux-files.sh` (new), 2 checks: one of the user's Linux files arrives byte for byte; a link out of their home, `..` and an absolute name are refused. On throwaway copies of Debian's folders; the VM's accounts were unchanged.
- `test-linux.sh`: 24 pass, and the known failure. `test-root.sh`: 60 pass. Both ran before the last fix, which is only in LiteConnekt's code.
- The Debian build (`WAYLAND=1`) builds. The bare kernel is the same size (865 sectors).

**A fault found by reading the code, and fixed:** if only `lkx-connektd` restarted, it numbered arriving files from the start again, and the desktop could ignore its first offer as one already handled. The check for it fails without the fix and passes with it. Two earlier versions of that check proved nothing: the numbers didn't collide, and then the VM ran a binary built before the file was put back.

The VM froze again during this work (a CPU stuck for 281 s).

### Not tested

- Using it by hand in the VM (see below).
- The 1.2 s wait on Save (the scripted keys can't be timed to an offer), and the Cancel button in the app.
- A file near 64 MB through the desktop (the networking tests send 20 MB), and one too big for the disk's free space.
- Renaming or removing the user who owns a pairing.
- A slow or dropping network, and anything with a real phone.

### Limits

- The desktop waits while it copies a file in or out: with a big one it stops responding for a moment (not measured).
- A paired device that's refused can offer again after 5 s, opening LiteConnekt each time.
- One device's transfer makes the others wait: their offers are refused as busy.

### Installed in the VM (1 Dec 2026)

`install.sh` ran from a clean `WAYLAND=1` build; the disk was kept. Both services and the practice phone were active with no restarts, the installed programs were byte for byte the new build, and the desktop logged `on, 2 paired` and the practice phone connected. The practice phone now keeps what it's sent in `/var/lib/lkx-practice/inbox` and sends each file back as `from-phone-<name>`. Not used by hand yet.

The existing pairings have no owner, so no files go until the device is forgotten and paired again. To go back: stop `litekernx` and `litekern-connekt`, copy `/root/litekernx-lib.before-stage2` over `/usr/local/lib/litekernx`, and start them. The disk from before is `/var/lib/lkx-desktop/disk.img.before-stage2` (root only: putting it back loses what was saved since).

The owner tried it by hand in the VM (1 Dec 2026): paired again with the practice phone, sent a file from Files, and the copy sent back arrived and was saved. It worked.

## The phone and the Eee PC (2026-12-02)

LiteKern Go's side is on its `connekt` branch (see its `docs/LITECONNEKT.md`); the shared code is copied from here by its `tools/sync-connekt.sh`. The phone got the new system over Wi-Fi, and the Eee PC image was built with `linux/debian/usb/make-image.sh` (the whole script, in the VM), checked in a fresh VM, and flashed by the owner. **The owner reports it all worked**: pairing the phone with the Eee PC and what followed. The owner also reports that the pairing survives restarts (the phone's daemon keeps its identity on the extras area when `/extras` is mounted, else in RAM; the owner's phone has it mounted).
