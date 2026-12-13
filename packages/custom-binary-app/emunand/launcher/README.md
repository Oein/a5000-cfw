# Card launcher: emuNAND + custom UI (docs/RE/boot/0018 §4-9 / §5, 0021, 0022)

One entry point on the SD card brings up the emuNAND and then the Track B custom UI once the
camera UI (`im.elf`) is running:

```sh
sh /android/mnt/sdcard/A5K/LAUNCH.SH
```

Part 1 loads the SD-backed NAND guard (`a5k_emunand.ko`), enables the `/setting` logical
overlay, re-mounts `/setting` on top of it, reloads the settings RAM image (`a5k_bkreload.ko`)
and then makes the camera re-read the reloaded settings (engine resync, `a5kresync.so`,
docs/RE/settings/0005).
If the card payload is missing or invalid, or a step fails before the guard is loaded, the camera
stays stock. Part 2 injects the custom UI (`a5kinproc.so`) into the running `im.elf` with
`a5kinject` (ptrace + `dlopen` inside the process, no file outside tmpfs). Later a launcher app will start this script; in the emulator the test harness runs
it with one guest command.

## Power-off ends the session (docs/RE/boot/0025)

A switch-off (power lever) or an auto power-off of a guarded session **ends that session**:

1. the camera's own power-off save writes the settings to `/setting`, which under the overlay is
   the card image, and the module's SD gate flushes the overlay backlog to the card;
2. at the very end of the power-off the module sets the hand-off word `pm.sus_error` to 1, the
   stock "do not resume this RAM image" signal (the same value the kernel writes when a suspend
   fails, and upm writes for battery/heat offs);
3. the next power-on therefore rebuilds RAM instead of resuming the guarded session in place:
   the camera comes up **stock** (on the device: factory snapshot boot; in the emulator: cold
   boot), with nothing of ours loaded and the NAND as it was before the launcher;
4. run the launcher again: it finds the enrolled overlay image and picks up the settings and
   files the previous session saved.

Why: a guarded session's RAM describes NAND writes that never reached the flash; on the first
device run (boot/0024) a guarded switch-off followed by a switch-on left the camera dead until a
battery pull. What is not on the card when the power-off starts (card removed / `DETACHED`, or
still away) is lost with that power-off; the module logs `*** SDGATE suspend: N /setting overlay
sector(s) could NOT be written ... LOST` in that case. The NAND is never written either way.

History: boot/0021-0022 measured, in the emulator only, a guarded session that survived warm
off -> wake (HOT resume). That is no longer the product behaviour.

## Card layout (`A5K/`, 8.3 upper-case names)

| file | content |
|---|---|
| `EMUNAND.BIN` | physical page store: **one contiguous extent**, ≥ 1,179,656 sectors (576 MiB). Sector 0 holds the `A5KEMUNAND01` header with the file's absolute LBA (`a5kstore hdr`) |
| `SETTING.IMG` | logical-overlay image: one contiguous extent of 8 header sectors + 26,624 sectors (13,635,584 bytes), zero-filled at creation. The launcher enrolls it on the first run |
| `EMUNAND.KO` / `BKRELOAD.KO` | `build/a5k_emunand.ko` / `build/a5k_bkreload.ko`, unpatched |
| `A5KSTORE` | static ARM `build/a5kstore` |
| `A5KUI.SO` | Track B UI, `platform/a5000-inproc/build/a5kinproc.so` (optional: absent = emuNAND only) |
| `A5KRSYNC.SO` | one-shot engine resync, `platform/a5000-inproc/build/a5kresync.so` (absent = no resync, exit 4) |
| `A5KINJ` | static ARM `packages/emulator/tools/a5kinject` (needed by `A5KUI.SO` and `A5KRSYNC.SO`) |
| `ASSETS/` | UI font/icon atlases (`icons.bin` + `font_*.bin` under their 8.3 aliases `FUI12.BIN`, `FOSD15.BIN`, ...), read by the UI itself at start; absent = built-in 5x7 font |
| `keymap.conf` | written by the UI when the user saves a custom key map |
| `MD5SUMS` | `md5  NAME` lines for the executables/modules above (LF line endings) |
| `LAUNCH.SH` | the launcher |
| `LAUNCH.LOG` | appended by the launcher; rotated to `LAUNCH.OLD` above 64 KiB |

## What the launcher does

0. Exits 0 at once if another instance holds the lock `/android/a5k/launch.lock`. If
   `a5k_nandguard` is already in `/proc/modules`, part 1 (steps 1-5) is skipped.
1. **Checks only; the camera is not touched yet.** It checks that `im.elf` is alive, `/setting` is the stock
   `nflasha2` vfat mount, and `/dev/mmca` is block device 250,10 (the device the module opens).
   It copies the tool and both modules to tmpfs `/android/a5k/` and checks their md5 against
   `MD5SUMS`. It re-resolves both files from the card filesystem through the whole-disk node
   (`a5kstore resolve`: MBR, then exFAT or FAT32, path walk, O_DIRECT reads); a stored LBA is
   never used. Each file must be contiguous, large enough and not overlap the other. The store
   header must be valid at the resolved LBA. The overlay header must be valid there, or absent
   (first run). Its flush marker must be clear: the module writes `A5KFLUSH` into bytes
   0x20..0x27 of the overlay header sector while it flushes the overlay backlog (card return,
   suspend) and clears it afterwards, so a marker still set means the last flush was
   interrupted and the image's FAT may be torn. The launcher then refuses (exit 1, camera
   stock) and logs how to re-enroll: `A5K_REENROLL=1 sh /android/mnt/sdcard/A5K/LAUNCH.SH`
   re-copies the camera's `/setting` into the image (the card's `/setting` contents are
   discarded) and writes a fresh header. It never re-enrolls on its own. Finally it patches the tmpfs copy of the module (`a5kstore patch`) and checks
   the patch output.
2. `sync; umount /setting`. If this fails, nothing has changed.
3. First run only, **enroll**: copy `/dev/nflasha2` into `SETTING.IMG` through the card
   filesystem (`a5kstore fput`: no create, no truncate). Then compare the raw sectors at the
   resolved LBA with the partition (`a5kstore vimg`). Only then write the overlay header through
   the file (`a5kstore lovl`) and confirm it raw (`vhdr`). The header is written last, so an
   interrupted enroll is simply redone on the next run.
4. `insmod` the guard. If it fails, `/setting` is mounted stock again and the script exits 1.
   The module loads only if it can arm its no-HOT-resume hook (`NOHOT armed` in the kernel log,
   copied into `LAUNCH.LOG`; see "Power-off ends the session" below); if it cannot, it refuses to
   load with a `*** NOHOT cannot be armed ... -- not loading` line and the camera stays stock. A
   loaded guard without that line makes the launcher exit 2 with a loud "do NOT switch the camera
   off" message (only possible with a foreign module build).
5. Mount `/setting` again (now served from the card image) and `insmod` the one-shot reload.
   Success is the `a5k_bkreload: reloaded from file` kernel-log line. The launcher then writes
   the tmpfs marker `/android/a5k/bkreload.done`.
5b. **Engine resync.** `im.elf` built its setting models from the internal NAND at boot, so after
   the reload the camera still shows the NAND values, and the next setting change (stock menu or
   ours) would store some of them back over the card values (docs/RE/settings/0005 §3). The
   launcher copies `A5KRSYNC.SO` and `A5KINJ` to tmpfs, checks their md5 and injects
   `a5kresync.so` into `im.elf` (`a5kinject ... c37cc`, as for the UI). Its constructor starts a
   thread that waits (up to 60 s) for the shooting screen and calls the stock set-init for the
   current mode, `CmnViewBigModelUtil::setInitForRec(view, 0, 1, 2)`: the call the stock mode
   selector makes. It re-reads the store and writes nothing of the old engine state back (the
   only store write is the init-state flag `0x10708B9 = 2`, the value a stock mode selection
   leaves). The result is the line in `/android/a5k/resync.res` (`OK ...` / `NOTNOW ...` /
   `FAIL ...`), copied into `LAUNCH.LOG` together with `resync.log`; success also writes
   `/android/a5k/resync.done`. The launcher waits `A5K_RESYNC_WAIT` seconds (default 70). A
   resync failure never stops the camera or part 2; it gives exit 4. The library stays mapped
   and idle; a second launcher run in the same boot does not inject it again.

6. **Custom UI.** Nothing to do if `a5kinproc` is already mapped in `im.elf`
   (`/proc/<pid>/maps`), so a second run is a no-op. If `A5KUI.SO` and `A5KINJ` are both
   absent, the run ends with exit 0 (emuNAND only, logged). Otherwise both are copied to
   tmpfs (`/android/a5k/a5kinproc.so`, `/android/a5k/a5kinject`), md5-checked and made
   executable, a stale `/android/a5k/stop` is removed, and `a5kinject <im.elf pid>
   /android/a5k/a5kinproc.so c37cc` runs. The inject counts as done only if the `dlopen`
   handle is non-zero, `im.elf` is still alive with the same pid, the `.so` is mapped in it,
   and the UI writes `inproc: uicore UI running` to `/android/a5k/ui.log` within
   `A5K_UI_WAIT` seconds (default 60). The first 40 lines of `ui.log` are copied into
   `LAUNCH.LOG` (the UI's own log is RAM only). Part 2 is not tried when part 1 failed.
   At its start the UI repeats the resync if `bkreload.done` exists but `resync.done` does not,
   and before its first setting write it tries again; while the engine is not re-synced it
   refuses setting writes.

Exit codes: 0 = everything requested is up, or already up, or the UI payload is absent
(emuNAND only). 1 = failed, camera stock (`/setting` mounted from physical NAND, module not
loaded, no UI). 2 = failed **after** an irreversible step: the guard loaded (the NAND stays
protected), or `im.elf` was lost during the inject; a power-off (which ends the session, see above)
returns the camera to stock.
3 = the UI is not up (copy, md5, inject or verification failed) while `im.elf` is alive; part 1
is unaffected (the emuNAND stays up). 4 = everything requested is up, but the engine was not
re-synced after the reload (`A5KRSYNC.SO` absent, or its inject or the resync failed, and the UI
did not manage it either): the camera shows the internal-NAND values and a setting change in the
stock menu would store them over the card values. The card values stay intact until such a
change. Selecting a shooting mode in the stock mode selector also re-syncs.

`A5K_PARTS` selects the parts: `emunand,ui` (default), `emunand` (no UI), `ui` (UI without the
emuNAND; `/setting` stays on the physical NAND).

Teardown of the UI without a reboot: `touch /android/a5k/stop` (the UI restores the stock hooks
and exits its loop; the `.so` stays mapped, so a re-inject of the same file is not possible until
a power cycle, and the launcher treats it as "already injected").

Nothing goes to `/setting` except the mount itself. Nothing runs from the card or from `/tmp`.
The UI writes only to tmpfs `/android/a5k/` (`ui.log`, `ctor_ran`, `ui_shot.ppm`, debug
markers) and, when the user saves a key map, to `A5K/keymap.conf` on the card; the opt-in probe
log goes to `A5K/rprobe.log` on the card or to tmpfs. Settings it changes go through the
engine like a stock MENU change, so the camera saves them to `/setting` itself, which under the
overlay is the card image.

`A5K_REENROLL=1` forces a re-enroll of an enrolled image (also without a marker).

Test-only knob: `A5K_FAULT=insmod` patches a wrong store LBA, so the module refuses after the
umount. `A5K_FAULT=enroll` fails right after the enroll copy. Both exercise the stock-restore
path. `A5K_FAULT=resync` skips step 5b (exit 4); a later run of the launcher (part 1 is then
skipped) does the resync, so a test can capture the stale state in between.

## Emulator

`mkcard.py OUT.img [--build DIR] [--ui-so FILE] [--ui-inject FILE] [--no-ui] [--resync-so FILE]
[--no-resync] [--assets DIR] [--no-assets] [--damage emuhdr,fragment,truncate,noko,badmd5,uibad]` writes an MBR + FAT32 card
(SDHC layout from `packages/emulator/tools/mksd.py`) with the layout above, from the repo build
outputs (`--build` for the emuNAND files, `platform/a5000-inproc/build/a5kinproc.so` and
`a5kresync.so`,
`packages/emulator/tools/a5kinject`, `uicore/build/assets`). `uibad` flips one byte of
`A5KUI.SO` on the card while `MD5SUMS` keeps the good sum. `mkcard.py --damage-existing emuhdr|lovlhdr IMG` damages a card that has
already been used. Boot it with `A5K_SD=OUT.img`. The emulated camera's own media stack mounts it
at `/android/mnt/sdcard` (`fuse.FuFsys`). The whole disk is `/dev/mmca` (250:10, `mmca10`) and
partition 1 is `/dev/mmca1`, starting at LBA 8192.

## Real camera: what differs

- The card is **exFAT**. `a5kstore resolve` handles it: the parser is the one `find` uses, and
  `find` was verified on the device (boot/0017 §3); a synthetic exFAT image also passes. Create
  the files through the camera mount, or on a PC on a freshly formatted card, so that
  `EMUNAND.BIN` is contiguous (boot/0017 §7: fill the small holes first). Then run
  `a5kstore resolve /dev/mmca A5K/EMUNAND.BIN` followed by
  `a5kstore hdr /android/mnt/sdcard/A5K/EMUNAND.BIN <lba>`. Create `SETTING.IMG` as 13,635,584
  zero bytes.
- The mount path is the same, `/android/mnt/sdcard` (FuFsys inside `im.elf`, noexec).
- The script uses only these BusyBox applets: `mkdir rm cp mv chmod ls md5sum grep date sync
  umount mount insmod dmesg sleep dd`, always called as `busybox <applet>`. It avoids `head`, `tail`,
  `wc`, `pidof`, `ps`, `stat` and `od` (`im.elf` is found through `/proc/*/comm`). All of them are
  in the applet table of the firmware's own `/bin/busybox` (v1.13.4, 2012-07-17; the emulator
  runs that same binary, from `nflasha7`).
- The no-HOT-resume behaviour (power-off ends the session) is verified in the emulator only; its
  premise, that the Sony bootloader does not HOT-resume when `pm.sus_error` = 1, is inferred from
  the kernel/upm code (the bootloader has not been dumped). See boot/0025 for the device check.
- The device has not been tested yet: FuFsys write-through timing before the raw `vimg` check,
  `insmod` from a launcher-app context (root path), and the whole sequence with the operator
  present.
