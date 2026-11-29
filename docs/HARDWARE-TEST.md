# LiteKern X — Testing on the EeePC 1000HE

Phase 1's code is done and tested in QEMU and VirtualBox. The roadmap's Done Criteria need it confirmed on the real machine before Phase 2 starts. This is the checklist for that run, and it takes about 20 minutes.

You need: the EeePC 1000HE, a USB stick **whose contents you don't mind losing**, and a phone camera.

## 1. Build the images
From PowerShell in the project folder:
```
wsl make usb
```
This creates three 1 MiB images in `build\usb\`:
| Image | What it's for |
|---|---|
| `litekernx.img` | The normal boot: bootloader, kernel, drivers, on-screen log, keyboard and touchpad |
| `litekernx-ring3-test.img` | The same kernel plus the ring 3 self-test (12 checks of paging, syscalls and fault isolation) |
| `litekernx-vbios-diag.img` | The same kernel plus a read-only dump of the video BIOS (§4C) |

## 2. Write an image to the USB stick
Use [Rufus](https://rufus.ie) (Windows, portable) or [balenaEtcher](https://etcher.balena.io):
- **Rufus:** select the stick, click SELECT and pick `litekernx.img`, then START. If Rufus asks, choose **DD image mode**.
- **Etcher:** Flash from file, select the target, then Flash.

Writing an image **erases the whole stick**. Double-check you've selected the USB stick and not another drive.

## 3. Boot the EeePC from it
1. Plug the stick in, power on, and tap **Esc** during the ASUS logo. A boot menu appears. Pick the USB stick.
2. If Esc does nothing: press **F2** at power-on to enter the BIOS, disable **Boot Booster** (it skips the key checks), save, and try again. If the stick isn't in the menu, check the BIOS boot device list.

## 4. What to check and photograph

### A. Normal boot (`litekernx.img`)
| # | Check | Expected | Roadmap box |
|---|---|---|---|
| 1 | Screen after boot | **Navy background with the log**. Red means a panic (photograph it). Black means it didn't reach the kernel: look for an `LKX stage1:` / `LKX stage2:` message. | Phase 1 Done: boots to ready |
| 2 | Press **Home** (Fn+←), photograph, then **PgDn** (Fn+↓) and photograph until the end | The whole log, top to bottom | — |
| 3 | `fb ...` line | `fb 1024x600x32 ...`, which means stage 2 found the panel's native mode | §2 VBE mode |
| 4 | `[boot]` lines | The per-phase times and `ready t=...`. These are the real boot-time numbers against the budget in `docs/BOOT-BUDGET.md`. | §2, boot budget |
| 5 | `pci ...` lines | Intel `8086:27xx` devices (945GSE/ICH7) and the Atheros Ethernet. This is the real device list. | §3 |
| 6 | `dev ...` lines | `fb0`, `kbd0` and `mouse0` **bound**. `com1 ... FAILED (ENODEV)` is **correct**: the EeePC has no serial port. | §4, §6 |
| 7 | Type some letters, Shift+letters and Caps Lock | A `kbd: key ...` line per key. Only a key-logging test build shows them (`docs/DEVELOPING.md`, Logs); never type a real password on one | §6.2 |
| 8 | Move on the touchpad and press both buttons | `mouse: (x, y) buttons L--` / `--R` lines. Tapping may not click in this basic mode, so use the physical buttons. | §6.3 |
| 9 | Optional: time from power-on to the ASUS logo disappearing | A stopwatch reading of BIOS POST, just for reference. It's excluded from the budget. | Boot budget |

### B. Ring 3 self-test (`litekernx-ring3-test.img`)
Write this image to the stick and boot it the same way.
| Check | Expected | Roadmap box |
|---|---|---|
| Screen colour | **Navy**, with `selftest: user 12/12 passed` near the end. Red means a check failed: photograph it. | Phase 1 Done: paging + rings, ring 3 syscall + bad pointer |

### C. Video BIOS diagnostic (`litekernx-vbios-diag.img`), for the 1024×600 fix
The EeePC's video BIOS has no 1024×600 mode, so X currently runs at a stretched 800×600. This image changes nothing. It only reads and prints what the fix (patching the BIOS mode table, like `915resolution`) needs.

Write it to the stick, boot it, then press **End** and **PgUp** until you reach the line `diag: vbe modes`. Photograph from there down to `kbd: ready`, making sure every line is sharp and readable. It's about 30–40 lines, so it takes 2 photos.
| Line(s) | What it tells me |
|---|---|
| `vbe: VBE 3.0, '...'` | The video BIOS's name and version, and which 32 bpp modes it offers |
| `diag: vbe modes ...` | Every mode, as mode number, size, colour depth, type and flags |
| `diag: host ... pam 90-96 = ...` | Whether the BIOS copy in RAM can be written (the patch needs that) |
| `diag: mode table at +....` and the `res +....` lines | The Intel table to patch, and the timing record for each resolution |

### D. The 1024×600 fix (`litekernx.img`, rebuilt after the diagnostic)
Boot the normal image again. Pass means:
| Line | Expected |
|---|---|
| `vbe: patched the Intel video BIOS: mode 0x5c is now 1024x600 (panel native)` | Present |
| `fb ...` | `fb 1024x600x32 ...` |
| `console: ...` | `128x37 characters`. The text should look sharp and **not stretched**. |
| Screen | Navy, with the text filling the whole panel width |

If you instead see `vbe: WARNING: could not patch ...`, the shadow RAM stayed locked: photograph the log. If the screen stays black, write `litekernx-vbios-diag.img` again and photograph the `diag:` lines, which now show the patched record too.

### E. Phase 2 GUI and storage (`litekernx.img`, 2026-09-30 and later)
The image is now **68 MiB**: after the kernel comes the ramdisk (apps, wallpapers; read at boot through the BIOS), then a 64 MiB FAT32 partition for files at 4 MiB. Write the whole file, as before. Afterwards Windows should show the stick as a drive called **LITEKERNX**, holding `Welcome to LiteKern X.txt`, `README.TXT`, `Documents` and `Pictures`.

Boot it, then check:
| What | Pass |
|---|---|
| The desktop | The crossing wallpaper fills the screen, with the top bar (clock showing the right time) and the dock |
| **Log** app (dock) | A `wallpaper: 1024x600, ... unpacked and checked in N ms` line: **photo it** (N on the Atom) |
| Log: `dev boot0 driver=bios-disk bound` | Present: the USB stick is reachable through the BIOS |
| Log: `storage: boot0 partition at 8192 (FAT32): FAT32, read/write` | Present |
| Log: `ata0: ...` | The internal disk's model and size, `primary master (read-only)`, then one `storage: ata0 partition ...` line per partition (Windows XP's is `NTFS or exFAT: not supported, left alone`). **Photo these lines** |
| **Files** | Places lists the stick and the internal disk. On the stick, create a folder, a file, rename one, delete one |
| Back on Windows | The stick shows exactly what Files left there. Run Windows' **error check** on it (right-click the drive, Properties, Tools, Check): it should find no problems |

If Files or the log shows a `boot0: BIOS read ... failed (AH=0x..)` line, photo it: the AH code says what the BIOS didn't like.

### F. Phase 3 polish (`litekernx.img`, 2026-10-01 and later)
| What | Pass |
|---|---|
| Boot | The LiteKern X logo on black with a blue bar filling up, then the desktop. No scrolling text |
| Log app: `[boot] desktop t=N` | **Photo it.** N is milliseconds from stage 1 to the desktop; the budget is 5000 |
| Log app: `ramdisk: ... index read in N ms` | **Photo it** (the BIOS reading the stick) |
| Log app: `anim: open ...` / `anim: close ...` | After opening and closing an app: **photo the "slowest frame" numbers.** Over 30 ms means the animation skips itself |
| Text | Smooth, proportional text everywhere except the Log app |
| Settings | Dark ↔ Light, the accent colours and the four wallpapers all change at once, and stay changed when you go back to the desktop |
| Keyboard layout | French AZERTY (the build's default; `make KEYBOARD=qwerty` for US). In the Log, the A key shows `'a'`, the 1 key `'&'`, Shift+1 `'1'`, AltGr+0 `'@'`. Accented keys type the plain letter (é → e): the fonts are ASCII only |
| Calculator and Files | Work with the touchpad and the keyboard. In Files, double-click `Welcome to LiteKern X.txt` to read it |
| Pictures | Copy a phone photo (JPEG) and a PNG into the stick's `Pictures` folder from Windows. In Files, double-click one: it shows the right way up, within about 5 seconds. Left/Right go to the next one. **Set Wallpaper**, then close Files: the photo fills the desktop. The Log app's `files: picture ... decoded in N ms` line: **photo it** |
| Settings kept | In Settings choose Light, another accent and another background, then Shut Down and switch on again: it starts as you left it. Make a photo the wallpaper (Files), restart: it's still there. The Log app's `settings: custom wallpaper, N KB, read in N ms` line: **photo it** (the stick read at every start) |
| Lock screen | Super+L (the Windows key and L) locks: the big clock and the date over a dimmed wallpaper; a key or a click unlocks. In Settings → Lock Screen, pick another background and the 12-hour clock, then lock: they show, and are still so after a restart. The power button on the lock screen shuts down |
| Users | Settings → Users: Change Password, then Add User. Restart: the login screen shows both; a wrong password is refused (the field shakes), the right one slides into the desktop. Super+L, a key, the password: unlocked. **Photo** the Log app's `lock: wrong password` and `anim: unlock` lines (how long a password check takes there) |
| Per-user | With two users, log in as one, change the style or wallpaper, Log Out (power menu), log in as the other: their own look. Files opens in `/Users/<name>`; someone who isn't an admin doesn't see the LiteKern folder at the root |
| Blocksmith | Run makes the ball bounce smoothly (not in jumps once a second). Dragging a block keeps up with the touchpad. Save, close, reopen and Open the project: it comes back the same |
| Windows | Two apps open at once; dragging a window by its title bar keeps up with the touchpad; minimise, maximise and the dock's dots behave as in the videos |
| Shut Down | The power menu's Shut Down switches the EeePC off by itself (the Log app's `acpi:` line says what it found; photo it if it doesn't) |

### G. Hardware Probe (`litekernx.img`, 2026-10-03 and later)
Stage (a) of the monitor and fan control app (`docs/MONITOR.md`). It only reads; nothing is written to the hardware. Run it on mains power first, then again on battery.

| # | Do | Photograph |
|---|---|---|
| 1 | Show Apps → **Hardware Probe**. Wait a second | **Every section** (click each one in the sidebar; scroll with PgDn or the scrollbar until the end). Summary, Processor, Firmware and Embedded controller matter most |
| 2 | **Read EC RAM** (header bar) → **Read**, with the EeePC idle for a minute | The Embedded controller page: its 16 rows of hex |
| 3 | Make the CPU busy: Settings → Screen Saver → **Preview**, and leave it 2 minutes (the ribbons keep the CPU working). Touch the touchpad, then **Rescan** in Hardware Probe straight away | The hex rows again: changed bytes are highlighted, and the footer counts them |
| 4 | Let it cool for 2 minutes with the lid open, **Rescan** | The hex rows, and the EC fields page |
| 5 | Unplug the charger, **Rescan** | The hex rows (the AC and battery bytes change) |
| 6 | Open the Log app | The `probe:` lines and the `ec0:` and `smbios:` lines |

What to look for: the **Firmware** page's BIOS version; whether **Embedded controller** says found (accent dot) and where its ports came from; the **EC fields** count; the **Thermal sensor (DTS)** temperature and whether TjMax was read or assumed; whether **P-states** were found. A red dot anywhere is worth a close-up.

### G2. Finding the fan: Watch and Stress (`litekernx.img`, 2026-10-04 and later)
The first EeePC run mapped the battery, AC and CPU-temperature bytes by hand. This finds the **fan** byte, with the app doing the logging. Run it on the charger, lid open, on a hard surface; nothing is written to the hardware.

| # | Do | Photograph |
|---|---|---|
| 1 | Show Apps → **Hardware Probe**, press **Watch** → **Watch**. Leave it 20 seconds | nothing yet |
| 2 | Press **Stress** (it starts the CPU test, up to 4 minutes; **Stop stress** ends it any time). **Listen to the fan** the whole time and note when it gets louder | the **Watch** page at about 1 minute, and again just before it ends: the bytes that moved, with their lowest and highest values |
| 3 | While it runs, **unplug the charger for 20 seconds, then plug it back** | the **Watch** page: the event lines ("charger unplugged (0xd0 bit 0)") are logged by themselves |
| 4 | When Stress ends (or is stopped), leave Watch on 2 more minutes while it cools | the **Watch** page again |
| 5 | Press **Stop watch**, open **EC fields** | all 3 screens (PgDn between them): about 60 names and current values each |
| 6 | Open the Log app | the `probe: watch ...` lines (one per byte that moved) |

Stress stops by itself if the EC's CPU temperature reaches 85 °C, reads nonsense, or the EC stops answering. The firmware keeps running the fan throughout. Tell me what the fan did: when it got louder, whether it ever started or stopped, and how loud at the end.

## 5. Send back
The photos (or just the answers to the tables). I'll tick the roadmap boxes, fill in the measurements table in `docs/BOOT-BUDGET.md`, and fix anything the real hardware disagrees with.

## If something goes wrong
| Symptom | Likely cause |
|---|---|
| The stick isn't offered as a boot device | The image wasn't written in raw/DD mode, or Boot Booster is on |
| `LKX stage1: no LBA` | The BIOS is emulating the stick as a floppy. Try another stick. |
| `LKX stage1: disk read error` / `LKX stage2: kernel read error` | A flaky stick or write. Rewrite it, or try another stick. |
| `LKX stage2: no usable VBE mode (need 32 bpp LFB)` | The GMA 950's video BIOS offers no 32 bpp mode, so stage 2 needs a 24 bpp fallback. Photograph it. |
| Plain navy or red screen with no text | `console: unavailable`: the video BIOS didn't give a font |
| Keyboard or touchpad lines never appear | Check the `dev kbd0` / `dev mouse0` line for `FAILED (...)` |
