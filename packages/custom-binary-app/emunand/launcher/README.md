# emuNAND launcher (experiment 9, docs/RE/boot/0018 §4-9 / §5)

One entry point on the SD card brings the emuNAND up once the camera UI (`im.elf`) is running:

```sh
sh /android/mnt/sdcard/A5K/LAUNCH.SH
```

It loads the SD-backed NAND guard (`a5k_emunand.ko`), enables the `/setting` logical overlay,
re-mounts `/setting` on top of it and reloads the settings RAM image (`a5k_bkreload.ko`).
If the card payload is missing or invalid, or a step fails before the guard is loaded, the camera
stays stock. Later a launcher app will start this script; in the emulator the test harness runs
it with one guest command.

## Card layout (`A5K/`, 8.3 upper-case names)

| file | content |
|---|---|
| `EMUNAND.BIN` | physical page store: **one contiguous extent**, ≥ 1,179,656 sectors (576 MiB). Sector 0 holds the `A5KEMUNAND01` header with the file's absolute LBA (`a5kstore hdr`) |
| `SETTING.IMG` | logical-overlay image: one contiguous extent of 8 header sectors + 26,624 sectors (13,635,584 bytes), zero-filled at creation. The launcher enrolls it on the first run |
| `EMUNAND.KO` / `BKRELOAD.KO` | `build/a5k_emunand.ko` / `build/a5k_bkreload.ko`, unpatched |
| `A5KSTORE` | static ARM `build/a5kstore` |
| `MD5SUMS` | `md5  NAME` lines for the three files above (LF line endings) |
| `LAUNCH.SH` | the launcher |
| `LAUNCH.LOG` | appended by the launcher; rotated to `LAUNCH.OLD` above 64 KiB |

## What the launcher does

1. **Checks only; the camera is not touched yet.** Exits 0 if `a5k_nandguard` is already in
   `/proc/modules` (so a second run does nothing), and also if another instance holds the lock
   `/android/a5k/launch.lock`. It then checks that `im.elf` is alive, `/setting` is the stock
   `nflasha2` vfat mount, and `/dev/mmca` is block device 250,10 (the device the module opens).
   It copies the tool and both modules to tmpfs `/android/a5k/` and checks their md5 against
   `MD5SUMS`. It re-resolves both files from the card filesystem through the whole-disk node
   (`a5kstore resolve`: MBR, then exFAT or FAT32, path walk, O_DIRECT reads); a stored LBA is
   never used. Each file must be contiguous, large enough and not overlap the other. The store
   header must be valid at the resolved LBA. The overlay header must be valid there, or absent
   (first run). Finally it patches the tmpfs copy of the module (`a5kstore patch`) and checks
   the patch output.
2. `sync; umount /setting`. If this fails, nothing has changed.
3. First run only, **enroll**: copy `/dev/nflasha2` into `SETTING.IMG` through the card
   filesystem (`a5kstore fput`: no create, no truncate). Then compare the raw sectors at the
   resolved LBA with the partition (`a5kstore vimg`). Only then write the overlay header through
   the file (`a5kstore lovl`) and confirm it raw (`vhdr`). The header is written last, so an
   interrupted enroll is simply redone on the next run.
4. `insmod` the guard. If it fails, `/setting` is mounted stock again and the script exits 1.
5. Mount `/setting` again (now served from the card image) and `insmod` the one-shot reload.
   Success is the `a5k_bkreload: reloaded from file` kernel-log line.

Exit codes: 0 = up, or already up. 1 = failed, camera stock (`/setting` mounted from physical
NAND, module not loaded). 2 = failed **after** the guard loaded: there is no way back, the NAND
stays protected, and a power cycle returns the camera to stock.

Nothing goes to `/setting` except the mount itself. Nothing runs from the card or from `/tmp`.

Test-only knob: `A5K_FAULT=insmod` patches a wrong store LBA, so the module refuses after the
umount. `A5K_FAULT=enroll` fails right after the enroll copy. Both exercise the stock-restore
path.

## Emulator

`mkcard.py OUT.img [--build DIR] [--damage emuhdr,fragment,truncate,noko,badmd5]` writes an MBR +
FAT32 card (SDHC layout from `packages/emulator/tools/mksd.py`) with the layout above, from the
repo build outputs. `mkcard.py --damage-existing emuhdr|lovlhdr IMG` damages a card that has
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
  umount mount insmod dmesg`, always called as `busybox <applet>`. It avoids `head`, `tail`,
  `wc`, `pidof`, `ps`, `stat` and `od` (`im.elf` is found through `/proc/*/comm`). All of them are
  in the applet table of the firmware's own `/bin/busybox` (v1.13.4, 2012-07-17; the emulator
  runs that same binary, from `nflasha7`).
- The device has not been tested yet: FuFsys write-through timing before the raw `vimg` check,
  `insmod` from a launcher-app context (root path), and the whole sequence with the operator
  present.
