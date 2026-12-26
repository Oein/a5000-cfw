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

## Power cut during a guarded session (docs/RE/boot/0026 §4)

A power cut means a battery pull or a flat battery: the power goes with none of our code running.
It also ends the session, but without the power-off save.

**The NAND is never involved.** A guarded session never writes the internal flash. After a cut
the camera's NAND is exactly as it was before the launcher ran, and the next power-on is stock
(emulator: byte-identical NAND after every cut tested).

**What is lost** is what existed only in RAM:
- settings changed since the last power-off save. The camera saves settings at power-off, so a
  stock camera loses the same thing on a battery pull;
- a file being written at that moment;
- in the cases marked below, the card's `/setting` image.

**Which writes reach the card in order.** Writes made while the card is in are written through in
the camera's own order, like the stock sync mount. Writes made while the card was out form a
backlog. The backlog is flushed under the `A5KFLUSH` marker: after a re-insert, or at power-off.

| power cut during | card afterwards | next launcher run | lost |
|---|---|---|---|
| normal use (card in) | overlay image consistent up to the last completed write; no marker | accepts | the unsaved tail: settings since the last power-off save, the file in flight |
| the power-off settings save (card in, no backlog) | consistent prefix of the save; no marker. In the emulator test, `BACKUP.BAK` was half written (cookie 0, bad checksum) and `BACKUP.BIN` held the previous valid copy | accepts; the reload takes the valid copy | the settings changed in that session |
| a backlog flush (card was removed and re-inserted; or a power-off with a backlog) | **marker set**: image may be torn | **refuses**: `overlay image may be TORN ... To discard the card's /setting image and re-enroll it ..., run: A5K_REENROLL=1 sh .../LAUNCH.SH` | with `A5K_REENROLL=1`: the whole card `/setting` image. The image is re-copied from the camera's own `/setting`, i.e. the state before the first guarded session, since guarded sessions never write the NAND. Every setting and file saved to the card since the enroll is gone |
| the first-run enroll | image without a header | enrolls again (first run) | nothing |
| the module's one-sector header rewrite (store nonce at load; marker set/clear) | header unreadable | refuses. Store header: run the `a5kstore hdr ...` command it prints (the store keeps no data across sessions, nothing is lost). Overlay header: `A5K_REENROLL=1` as above | store: nothing; overlay: as for the marker |

**The flush-marker window.** The window exists only while a backlog is being written. In the
emulator the flush began 2–4 s after a re-insert, and a 61-row backlog was done 5.6 s after
`CARD BACK` (boot/0026 §4.4, §5).

**What would make that case lossless.** A redo journal:
- the backlog is first written to a spare card area of up to 13 MB (the overlay size), then in
  place;
- the launcher replays it before the header check.

That costs twice the card writes for every flush, a card-layout change and a replay step. It is not
implemented.

The page store (`EMUNAND.BIN`) has no cross-session hazard. Its rows are per-session (never read by a
later session), so a half-written row is never used.

## USB during a session (docs/RE/usb/0002, boot/0028)

In USB Connection **Mass Storage**, and in **Auto** with a computer that takes mass storage, the
camera hands the whole card to the computer as a block device. A guard older than boot/0028 went on
writing the `EMUNAND.BIN` and `SETTING.IMG` extents underneath without noticing; a computer that
deleted those files then had its own files and the camera's overwritten (measured, usb/0002 §3).
In **MTP** the camera keeps the card mounted itself and exposes no `A5K/` file, and MTP cannot
delete, write or format (measured on the emulated a5000).
In **PC Remote** the camera also keeps the card mounted. The emulator
enumerated a single PTP interface and the guard retained both files
through the cable session. The CFW's USB management channel uses MTP.

- The launcher rejects Auto (01) or Mass Storage (02) before starting
  emuNAND. It requires a successful Backup read of MTP (03) or PC
  Remote (04) before it installs the guard.
- After the settings reload, the launcher retains MTP or PC Remote.
  Other restored values fall back to MTP in the card's settings.
- The custom UI offers a confirmed one-time Auto or Mass Storage hand-off
  from an UP session. Connect and disconnect once in MTP, then return to
  shooting and select the desired mode with the cable disconnected.
  The UI asks to end the card session before it saves settings and requests
  the drain. Connect USB after the prompt. Unplug restores the previous
  safe live mode. Switch off and relaunch for another guarded session.
  [Release QEMU evidence](<../../../../docs/RE/usb/0002. usb-modes-in-emunand-sessions-and-channel-hardening.md#52-one-time-usb-storage-export-from-the-card-cfw-menu>)

## Format during a session

Select Format to open a prompt to end the card session. If you confirm,
the guard drains its SD operations and gives up its card files while
keeping NAND protected. Settings changed after detachment stay in RAM.
Select Format again after detachment to open the camera's own Format
confirmation. Cancelling that dialog preserves the card and leaves the
session detached. Confirming formats the card, including the CFW files
on it.

The launcher records the ownership checker PID in tmpfs. The CFW opens
the native Format view after a fresh `format=ready` acknowledgement
and after the checker exits.

## USB handover defence

A guarded session refuses every native Auto or Mass Storage gadget start while the guard
owns the card (UP or AWAY), whichever menu chose the mode. The cable then does not connect.
Choose MTP or PC Remote.
- `a5kresync.so` (step 1b, injected **before** the guard loads) installs a refuse-all start
  gate and keeps it for the rest of the boot. It lets starts through while no guard is loaded,
  refuses them from the moment the guard owns the card, and lets them through again once the
  guard is DETACHED or LATCHED. There is no window without the gate. This covers
  `A5K_PARTS=emunand`, a launcher that ends with `UI NOT UP`, and a UI stopped through
  `/android/a5k/stop`. Its lines (`usb-gate: ...`) are in `/android/a5k/resync.log`. Without the
  gate payload, or when the gate does not report itself installed, the launcher does not load
  the guard (exit 1, camera stock).
- While the custom UI runs, it takes that slot over and refuses every start except its
  confirmed one-time hand-off. It hands the slot back when it stops. This also covers the stock
  Setup menu, which the CFW opens after a USB session returns the camera to stock playback,
  and a session where the hand-off is unavailable (no port observer, or an earlier storage
  start in the same boot).
[usb/0005 §8-§9](<../../../../docs/RE/usb/0005. guarded-mass-storage-and-auto.md#8-refuse-all-gate-for-the-whole-guarded-session-7-first-item>)

The defence when Mass Storage happens anyway (an older build), since boot/0028 [emu]:
- the guard sees the export (the USB gadget opens the card disk: its open count rises) and stops
  every card write at once: `CARD HANDED OVER ... stopping card writes`, state `AWAY`, `sub=hold`;
- when the cable is pulled it re-reads both headers and the session nonce and then waits for the
  ownership checker (`a5kstore watch`) to re-resolve both files through the card's file system;
  only then does it write (`CARD BACK #n ... ownership verified`);
- if the computer deleted, moved or replaced either file, or formatted the card, the checker tells
  the guard to detach: `DETACHED` for the rest of the session, nothing more is written to the card
  (settings changed from then on are lost at power-off; the NAND is never written).
A computer session longer than the away timeout (120 s) ends in `DETACHED` too.

A Format from the **stock** menu during a session (reachable while the launcher waits for the
shooting screen, or without the custom UI) formats the card and detaches the session within a few
seconds (the camera re-creates the disk, the store header is gone, the checker finds no `A5K/`);
nothing more is written, the NAND is untouched, but the card's earlier contents are gone
(boot/0028 §3.5).

## Card layout (`A5K/`, 8.3 upper-case names)

| file | content |
|---|---|
| `EMUNAND.BIN` | physical page store: **one contiguous extent**, ≥ 1,179,656 sectors (576 MiB). Sector 0 holds the `A5KEMUNAND01` header with the file's absolute LBA (`a5kstore hdr`) |
| `SETTING.IMG` | logical-overlay image: one contiguous extent of 8 header sectors + 26,624 sectors (13,635,584 bytes), zero-filled at creation. The launcher enrolls it on the first run |
| `EMUNAND.KO` / `BKRELOAD.KO` | `build/a5k_emunand.ko` / `build/a5k_bkreload.ko`, unpatched |
| `A5KSTORE` | static ARM `build/a5kstore` |
| `A5KUI.SO` | Track B UI, `platform/a5000-inproc/build/a5kinproc.so` (optional: absent = emuNAND only) |
| `A5KRSYNC.SO` | the session's resident USB storage gate and the engine resync, `platform/a5000-inproc/build/a5kresync.so`. **Required** for the emuNAND: absent or bad md5 = exit 1, camera stock |
| `A5KUSBX.SO` | USB command channel, `usb/build/a5kusbx.so` (optional: absent = no channel; `packages/custom-binary-app/usb/README.md`) |
| `USBX.KEY` | the channel's shared secret, 16..64 bytes (optional; without it the channel answers only PING/INFO). Not in `MD5SUMS` |
| `A5KINJ` | static ARM `packages/emulator/tools/a5kinject` (needed by `A5KUI.SO`, `A5KRSYNC.SO` and `A5KUSBX.SO`; required for the emuNAND) |
| `ASSETS/` | UI font/icon atlases (`icons.bin` + `font_*.bin` under their 8.3 aliases `FUI12.BIN`, `FOSD15.BIN`, ...), read by the UI itself at start; absent = built-in 5x7 font |
| `keymap.conf` | written by the UI when the user saves a custom key map |
| `WPA.CNF` | card copy of the camera's Wi-Fi access point file (`/android/data/misc/wifi/wpa_supplicant.conf`), written by the launcher's sync loop (step 5d). It holds the access point passwords: treat the card as a secret. `WPA.TMP` is its short-lived staging copy |
| `MD5SUMS` | `md5  NAME` lines for the executables/modules above (LF line endings) |
| (tmpfs) `extents`, `watch.log` | `/android/a5k/extents` = the two extents of this session (for the ownership checker); `watch.log` = the checker's log |
| `LAUNCH.SH` | the launcher |
| `LAUNCH.LOG` | appended by the launcher; rotated to `LAUNCH.OLD` above 64 KiB |

### Optional: im.elf-free start (`--replacement`)

`mkcard.py --replacement` and `mkpayload_dir.py --replacement` add `REPLACE.SH`, `A5KBOOT`,
`ENGHOST`, `REPLACE.LOG` and `REPLACE.MD5`. Without the option the payload is unchanged, and
`LAUNCH.SH` never uses these files. `REPLACE.SH` starts the im.elf-free firmware from the card on
a guest where `im.elf` is not running; it refuses otherwise. **QEMU only so far, never run on a
camera.** Order, limits and tests: `packages/custom-firmware/docs/CARD_START.md`.
`--handover FILE` also adds the module that enters that state from a stock boot (`docs/RE/boot/0033`).

`REPLACE.SH` waits up to 60 one-second polls for the native shooting view to admit the UI.
The admitted worker gets a cumulative 60 polls for ordinary setup. A current worker trace
showing the pending panel OSD wait can extend that phase through the 210th worker poll.
Readiness requires a fresh UI-ready record, a live engine and the strict guard check for
the same session. On the tested HDMI-connected cold boot, a normal half-shutter from the
native preview admitted the worker. See the QEMU timings and limits in the
[replacement UI readiness report](<../../../../docs/RE/boot/0038. replacement-ui-readiness-on-hdmi.md>).

## What the launcher does

0. Exits 0 at once if another instance holds the lock `/android/a5k/launch.lock`. If
   `a5k_nandguard` is already in `/proc/modules`, part 1 (steps 1-5) is skipped.
1. **Checks only; the camera is not touched yet.** It checks that `im.elf` is alive, `/setting` is the stock
   `nflasha2` vfat mount, and `/dev/mmca` is block device 250,10 (the device the module opens).
   USB Connection (Backup `0x0107001F`, read with `/usr/bin/bk.elf r`) must be MTP (03)
   or PC Remote (04). Auto (01) and Mass Storage (02) make it exit 1 with the reason
   (see "USB during a session").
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
   discarded) and writes a fresh header. It never re-enrolls on its own. An unreadable overlay
   header (a power cut during its one-sector rewrite) is refused the same way and accepts the same
   `A5K_REENROLL=1`. An unreadable store header is refused with the `a5kstore hdr` command that
   re-creates it (no data lost: the store keeps nothing across sessions). See "Power cut during a
   guarded session". Finally it patches the tmpfs copy of the module (`a5kstore patch`) and checks
   the patch output.
1b. **USB storage gate** (usb/0005 §9). Still before any change: `A5KRSYNC.SO` and `A5KINJ` are
   copied to tmpfs and md5-checked, and `a5kresync.so` is injected into `im.elf`
   (`a5kinject ... c37cc`). Its constructor installs the refuse-all start gate (see "USB
   handover defence") and logs `usb-gate: resident storage start gate installed`. A missing or
   bad payload, a failed inject or a missing line is exit 1 with the camera stock: the guard is
   never loaded without its gate. A rerun in the same boot does not inject it again.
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
   the tmpfs marker `/android/a5k/bkreload.done` after confirming the reloaded USB Connection
   is MTP or PC Remote. Other values trigger an MTP write and readback (`bk.elf w 0107001F 03`
   affects the card-backed settings). The launcher exits 2 if it cannot confirm the correction.
   Reruns with a resident guard also require a verified MTP or PC Remote setting before
   continuing to resync and payload loading.
5b. **Engine resync.** `im.elf` built its setting models from the internal NAND at boot, so after
   the reload the camera still shows the NAND values, and the next setting change (stock menu or
   ours) would store some of them back over the card values (docs/RE/settings/0005 §3).
   `a5kresync.so` is already in `im.elf` (step 1b). Its worker thread waits for the reload marker
   `/android/a5k/bkreload.done` that part 1 writes last, then waits for the shooting screen and
   calls the stock set-init for the
   current mode, `CmnViewBigModelUtil::setInitForRec(view, 0, 1, 2)`: the call the stock mode
   selector makes. It re-reads the store and writes nothing of the old engine state back (the
   only store write is the init-state flag `0x10708B9 = 2`, the value a stock mode selection
   leaves). It waits for a shooting screen **without a time limit** (docs/RE/settings/0006 §6);
   its progress is the line in `/android/a5k/resync.state` (`WAIT <reason>` / `OK` / `FAIL`), its
   outcome the line in `/android/a5k/resync.res` (`OK ...` / `FAIL ...`), copied into `LAUNCH.LOG`
   together with `resync.log`; success also writes `/android/a5k/resync.done`. The launcher waits
   `A5K_RESYNC_WAIT` seconds (default 15) for the outcome. Still `WAIT` then = **pending**
   (`RESYNC PENDING: ...`, result `resync pending`, exit 5): a menu, playback or a dialog is in
   front; the resync runs by itself the moment a shooting screen opens. A resync failure never
   stops the camera or part 2; it gives exit 4. The library stays mapped; a second launcher run in
   the same boot does not inject it again and reports the earlier run's state (OK / pending / FAIL).
5a. **Ownership checker** (boot/0028). Right after the guard loads, `a5kstore watch <disk> <store
   lba> <sectors> <image lba> <sectors> <card dir>` is started (it daemonizes; log
   `/android/a5k/watch.log`). Through `/proc/a5k_emunand` it pings the guard, re-resolves both
   files through the card's file system when the guard asks (card back: `sub=verify`) and every
   10 s while the card is up, and tells the guard to detach when they no longer own the session's
   extents. It also asks for a hold while the camera's own card file system is gone. A later
   launcher run starts it again if it is not running. Without it a card removal ends in `DETACHED`
   (the guard writes nothing back to a returned card unless the checker confirmed it).

5d. **Wi-Fi access points** (docs/RE/connectivity/0009). Stock builds its access point list at
   every Wi-Fi start from `/android/data/misc/wifi/wpa_supplicant.conf`; Backup
   `0x013E0002`/`0x013E0003` (in `/setting`, so in the card image) only adds metadata to the
   SSIDs in that file. `/android/data` is outside the overlay: under the guard its writes go to
   the per-session shadow rows in `EMUNAND.BIN` and are gone at the next session. Right after
   step 5, and only while `/proc/a5k_emunand` reports `state=UP`, the launcher writes
   `A5K/WPA.CNF` over that file in place, once per boot (tmpfs marker `wpa.restored`). The
   write goes through the guard like any other `/android/data` write and never reaches the NAND.
   A missing card copy leaves the camera's own file. A card copy without the stock
   `ctrl_interface=` line or larger than 64 KiB is refused. It then starts `wpasync.sh`, which
   is written to tmpfs and runs from there, so it holds no file open on the card. Every 2 s
   the loop checks whether the file changed. If so, and the file is unchanged for one more
   interval with the guard still `UP`, the loop copies it to `A5K/WPA.TMP`, checks the md5
   and renames it over `WPA.CNF`. A later launcher run in the same boot leaves both alone.
   None of this is fatal, and nothing runs without a resident guard in `state=UP`. The log
   lines start with `WPA:` and record only network counts, never the file content. The card
   copy takes precedence over the camera's own file, as the card's `/setting` image does.
   An access point registered in a stock session after the card's first guarded session is
   therefore not seen in guarded sessions.
5c. **USB channel** (part `usbx`). If `A5KUSBX.SO` is on the card and `a5kusbx` is not yet
   mapped in `im.elf`, it is copied to tmpfs, md5-checked and injected like the UI; it counts as
   up when it is mapped and `/android/a5k/usbx.log` has its `a5kusbx proto` line. Absent file =
   `usbx absent`; a failure is logged (`USBX FAIL: ...`) and never changes the exit code. The
   result line reports it (`usbx up|already|absent|failed|not requested`).
   The step is **non-fatal by design** (docs/RE/usb/0004): `a5kinject` bounds the `dlopen` call
   to `A5K_USBX_INJ_TIMEOUT` seconds (default 20; passed to the injector as `A5K_INJ_TIMEOUT`).
   On a timeout or a fault it puts `im.elf`'s thread back where it was and returns 3 (fault in
   `dlopen`), 4 (no return in time), 5 (`im.elf` could not be stopped to abort; released in the
   background) or 6 (`im.elf` did not stop for the attach; nothing injected). Each is logged as
   `USBX FAIL: a5kinject rc N: ...`, `usbx failed` goes on the result line, and the launcher
   continues with the UI (part 6). Emulator check with a hanging stand-in library: boot/0029 §B.

6. **Custom UI.** Nothing to do if `a5kinproc` is already mapped in `im.elf`
   (`/proc/<pid>/maps`), so a second run is a no-op. If `A5KUI.SO` and `A5KINJ` are both
   absent, the run ends with exit 0 (emuNAND only, logged). Otherwise both are copied to
   tmpfs (`/android/a5k/a5kinproc.so`, `/android/a5k/a5kinject`), md5-checked and made
   executable, a stale `/android/a5k/stop` is removed, and `a5kinject <im.elf pid>
   /android/a5k/a5kinproc.so c37cc` runs. The inject counts as done only if the `dlopen`
   handle is non-zero, `im.elf` is still alive with the same pid, the `.so` is mapped in it,
   and the UI writes `inproc: uicore UI running` to `/android/a5k/ui.log` within
   `A5K_UI_WAIT` seconds (default 180). This includes the worker's panel OSD wait,
   which can run to its limit when HDMI is already connected. The first 40 lines of `ui.log` are copied into
   `LAUNCH.LOG` (the UI's own log is RAM only). Part 2 is not tried when part 1 failed.
   At its start the UI repeats the resync if `bkreload.done` exists but `resync.done` does not,
   and before its first setting write it tries again; while the engine is not re-synced it
   refuses setting writes.

Exit codes: 0 = everything requested is up, or already up, or the UI payload is absent
(emuNAND only). 5 = everything requested is up, the engine resync is **pending** (see 5b): not a
failure; until it runs the camera shows the internal-NAND values, and a stock-menu change of image
size / aspect / quality made before it is repaired to the card values (other settings changed then
are logged, docs/RE/settings/0006 §4). 1 = failed, camera stock (`/setting` mounted from physical NAND, module not
loaded, no UI). 2 = failed **after** an irreversible step: the guard loaded (the NAND stays
protected), or `im.elf` was lost during the inject; a power-off (which ends the session, see above)
returns the camera to stock.
3 = the UI is not up (copy, md5, inject or verification failed) while `im.elf` is alive; part 1
is unaffected (the emuNAND stays up). 4 = everything requested is up, but the engine was not
re-synced after the reload (the resync failed or was held by `A5K_FAULT=resync`, and the UI
did not manage it either): the camera shows the internal-NAND values and a setting change in the
stock menu would store them over the card values. The card values stay intact until such a
change. Selecting a shooting mode in the stock mode selector also re-syncs.

`A5K_PARTS` selects the parts: `emunand,ui,usbx` (default), `emunand` (no UI), `ui` (UI without the
emuNAND; `/setting` stays on the physical NAND), `usbx` (only the USB channel on a stock camera, so
that a computer can read the status and start the CFW: `a5k_usbx.py launch`).

Teardown of the UI without a reboot: `touch /android/a5k/stop` (the UI restores the stock hooks
and exits its loop; the `.so` stays mapped, so a re-inject of the same file is not possible until
a power cycle, and the launcher treats it as "already injected").

Nothing goes to `/setting` except the mount itself. Nothing runs from the card or from `/tmp`.
The Wi-Fi sync loop (step 5d) writes only `A5K/WPA.CNF` and `A5K/WPA.TMP` on the card, and
`/android/data/misc/wifi/wpa_supplicant.conf` once at launch, which the guard keeps in its shadow.
The UI writes only to tmpfs `/android/a5k/` (`ui.log`, `ctor_ran`, `ui_shot.ppm`, debug
markers) and, when the user saves a key map, to `A5K/keymap.conf` on the card; the opt-in probe
log goes to `A5K/rprobe.log` on the card or to tmpfs. Settings it changes go through the
engine like a stock MENU change, so the camera saves them to `/setting` itself, which under the
overlay is the card image.

`A5K_REENROLL=1` forces a re-enroll of an enrolled image (also without a marker).

Test-only knob: `A5K_FAULT=insmod` patches a wrong store LBA, so the module refuses after the
umount. `A5K_FAULT=enroll` fails right after the enroll copy. Both exercise the stock-restore
path. `A5K_FAULT=resync` injects the gate library as usual but holds its resync (tmpfs
`/android/a5k/resync.hold`, exit 4); a later run of the launcher (part 1 is then skipped)
releases the hold and collects the resync, so a test can capture the stale state in between.
The USB storage gate is active throughout.

## Emulator

`mkcard.py OUT.img [--build DIR] [--ui-so FILE] [--ui-inject FILE] [--no-ui] [--resync-so FILE]
[--no-resync] [--usbx FILE] [--no-usbx] [--usbx-key FILE] [--assets DIR] [--no-assets]
[--damage emuhdr,fragment,truncate,noko,badmd5,uibad]` writes an MBR + FAT32 card
(SDHC layout from `packages/emulator/tools/mksd.py`) with the layout above, from the repo build
outputs (`--build` for the emuNAND files, `platform/a5000-inproc/build/a5kinproc.so` and
`a5kresync.so`,
`packages/emulator/tools/a5kinject`, `uicore/build/assets`). `uibad` flips one byte of
`A5KUI.SO` on the card while `MD5SUMS` keeps the good sum. `mkcard.py --damage-existing emuhdr|lovlhdr IMG` damages a card that has
already been used. Boot it with `A5K_SD=OUT.img`. The emulated camera's own media stack mounts it
at `/android/mnt/sdcard` (`fuse.FuFsys`). The whole disk is `/dev/mmca` (250:10, `mmca10`) and
partition 1 is `/dev/mmca1`, starting at LBA 8192.

Run `mkcard.py OUT.img --filesystem exfat` to build a sparse 64 GiB SDXC
image with the same payload options. This requires `mkfs.exfat` (exfatprogs)
and a destination filesystem that supports sparse extent discovery and hard
links. The output path must be new. The partition starts at LBA 32768 and uses
128 KiB clusters. Use `--size-gib` to choose a different capacity, up to 128 GiB.
Fragmentation damage and `--damage-existing` require FAT32.

On exFAT the builder stores the optional UI assets under uppercase
`A5K/ASSETS` with their packaged 8.3 filenames. FuFsys exposed that layout
and the release UI loaded its fonts and icons. FuFsys hid the corresponding
directory named lowercase `assets` in the matched fixture.
[exFAT acceptance](<../../../../docs/RE/boot/0029. card-cfw-final-acceptance-emulator.md#release-card-cfw-on-a-64-gib-exfat-sdxc-fixture>)

## Real camera: what differs

- The card is **exFAT**. `a5kstore resolve` handles it: the parser is the one `find` uses, and
  `find` was verified on the device (boot/0017 §3); a synthetic exFAT image also passes. Create
  the files through the camera mount, or on a PC on a freshly formatted card, so that
  `EMUNAND.BIN` is contiguous (boot/0017 §7: fill the small holes first). Then run
  `a5kstore resolve /dev/mmca A5K/EMUNAND.BIN` followed by
  `a5kstore hdr /android/mnt/sdcard/A5K/EMUNAND.BIN <lba>`. Create `SETTING.IMG` as 13,635,584
  zero bytes.
- The mount path is the same, `/android/mnt/sdcard` (FuFsys inside `im.elf`, noexec).
- USB Connection is read and set with the stock `/usr/bin/bk.elf` (`r 0107001F`, `w 0107001F 03`).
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
