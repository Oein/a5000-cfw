# emuNAND — NAND write-guard (brick-safety substrate)

> **Real-device status (2026-12-11, `docs/RE/boot/0016`): NOT READY — do not load on a camera yet.**
> `rmmod` on a live camera is **brick-class** (diverged FTL handed back to physical NAND): on hardware the
> only exit after `SHADOW active` is a **power-cycle**. Step 4 below ("rmmod") is **emulator-only**.
> The RAM shadow overflows after ~4 MB of writes; fail-closed then crashes the stock FTL
> (NAND stays intact). The `dev` build is non-removable. The only target intended for hardware is `dev` (STRICT, all-or-nothing).

The emuNAND guard makes internal-NAND experiments **brick-safe**: it hooks the
FTL physical leaves so every write/erase lands in a RAM page-shadow instead of
flash. The real NAND returns byte-identical on cold boot (reboot = full
recovery). This is the CLAUDE.md §1 "zero brick risk" foundation for anything
that touches `/setting`, `/android/data`, `/log`, etc. on a real device.

Design + gap analysis: `docs/RE/boot/0007`–`0009`, `0013`, `0014`.
Status: hot write/read/erase path **live-verified on the emulator** (oracle
delta 0); GAPs A/B/C/D/F/G closed, GAP E (SD durability) validated to the
emulator's limit (physical write-back is device-gated). None is a brick risk.

## Build (docker `a5k-cross`)

```sh
cd packages/custom-binary-app
docker run --rm -v "$PWD":/work a5k-cross make -C /work/emunand <target>
```

| target | output | what it is |
|---|---|---|
| `shadow` | `a5k_nandguard_shadow.ko` | **production guard** (FTL page-shadow). Verified, md5 `6c314107…` (re-baselined from `b60fd5bb…` by the overlay/ioctl-guard changes, which do not alter this target's logic; before that from `c57f1c80…` by the SD-store change; earlier `8068055a…` → `c57f1c80…` by the 2026-12-11 fail-closed `-EIO` fix; boot/0014 §9 step 9). |
| `hb`     | `a5k_nandguard_hb.ko` | shadow **+ on-device heartbeat/overflow observability** (GAP G). Use this on real hardware to get a go/no-go without the emulator oracle. `make hb A5K_HB_EVERY=16` lowers the summary cadence. |
| `dev`    | `a5k_nandguard_dev.ko` | shadow + heartbeat + **STRICT** (all-or-nothing identity check of the 16 leaves) + **non-removable** (`[permanent]`, no `cleanup_module`). RAM shadow, so it still overflows after ~4 MB of writes (boot/0016 §5). |
| `emunand` | `a5k_emunand.ko` | `dev` **+ SD-card store** (`A5K_GUARD_SDSTORE`): every guarded page goes to a contiguous 576 MiB extent on the SD card instead of RAM, so a session is not capacity-limited. No card / no `A5KEMUNAND01` header ⇒ `insmod` fails before anything is patched ⇒ stock. boot/0017. Also carries the `/setting` overlay (boot/0019), the logical-erase ioctl guard (boot/0020), the **SD gate** (UDIF suspend order, so a power-off completes and saves settings to the card) and the **card-away mode** (RAM mirrors ≈ 30 MB; card removal + re-insert continue the session; wrong card / 120 s timeout ⇒ fail-closed) — boot/0021. **No HOT resume** (boot/0025): at the end of every power-off a syscore hook sets the hand-off word `pm.sus_error` = 1, so a power-off ends the session and the next power-on is stock (the launcher is run again; the card keeps the settings). The boot/0021 "session survives warm off → wake" result is emulator history. Refuses to load if the gate or the no-HOT hook cannot be installed. boot/0026: the away timeout runs on CLOCK_MONOTONIC (`ktime_get_ts`), not jiffies (periodic tick: jiffies lag when ticks are lost, which made DETACHED late in the emulator); a `/setting` write is written through only if the card already holds every older write (or the flush marker is set), otherwise it joins the backlog that is flushed under the `A5KFLUSH` marker, so a power cut never leaves an out-of-order image without the marker. boot/0028: the state node `/proc/a5k_emunand` (below); a card that comes back is written again only after the ownership checker (`a5kstore watch`) confirmed both files through the card's file system; the USB mass-storage export is detected (the gadget opens the card disk) and stops every card write until the cable is pulled; both headers are re-read every 10 s while up. `EMUX="-D…"` adds TEST-only flags (`A5K_AWAY_DIAG`, `A5K_AWAY_CLOCK_JIFFIES`, `A5K_TEST_NO_WORKER_OVL`, `A5K_TEST_CARDW_DELAY_MS=<ms>`, `A5K_BDO_DIAG_ONLY` = log the card disk's open count, no hand-over hold); empty by default. |
| `bkreload` | `a5k_bkreload.ko` | **one-shot settings reload** (boot/0020): after the overlay is on and `/setting` is mounted again, reloads `backup.ko`'s RAM image from `/setting/Backup.bin`. `insmod` always reports an error by design; success = kernel log `a5k_bkreload: reloaded from file`. Bytes where the live RAM image differs from the pre-flip baseline `/android/a5k/bkphys.bin` (bootloader/boot-time state) are kept (boot/0021 §3). |
| `nohotprobe` | `a5k_nohotprobe.ko`, `a5k_nohotpeek.ko`, `a5k_nohotclear.ko`, `a5k_nohotprobe_bad.ko` | **one-shot `pm.sus_error` check modules for the device** (boot/0025 "smallest safe camera check", boot/0026 §2). Same identity checks as the guard's NOHOT arming (shared source `a5k_nohot.h`). `nohotprobe` writes 1 (the next switch-off → switch-on should be a fresh boot if the bootloader honours the flag), `nohotpeek` only reads, `nohotclear` writes 0 back; `_bad` = negative test (must refuse). `init` always returns an error, so nothing stays loaded; no hook, no NAND, no `/setting`, no card. Result = one kernel-log line `a5k_nohotprobe: RESULT …`. |
| `devbad` | `a5k_nandguard_devbad.ko` | negative test of STRICT (one deliberately wrong identity word; must refuse to load). |
| `sdback` | `a5k_nandguard_sdback.ko` | shadow **+ GAP E SD write-back** (within-boot durability; bio binding proven in emulator). |
| `shtest` | host `test_shadow` | x86 unit tests of the shadow/serialize/restore logic (S1–S10b). No QEMU. |
| `vdisk` / (default) | `vdisk_fat` / `loop_attach` | FAT raw-file → LBA extent resolver + loop attach (SD backing helpers). |

### SD store helper (`tools/a5kstore.c`)
Static ARM tool that prepares/locates the store extent (boot/0017 §3):
`arm-linux-gnueabi-gcc -D_LARGEFILE64_SOURCE -O2 -Wall -static -march=armv7-a -o build/a5kstore tools/a5kstore.c -lrt`

| command | effect |
|---|---|
| `find <part-dev> <path>` | read-only exFAT walk; prints the file's first LBA, size, every extent if fragmented, and `ok=` plus `store_*` for the first extent long enough (1179656 sectors) |
| `free <part-dev>` | read-only allocation-bitmap view: free clusters and the free runs long enough for the store (fill the small holes with temporary files first if the card is fragmented) |
| `dump <dev> <lba> <nbytes>` | raw read to stdout (verification) |
| `dump-direct <dev> <lba> <nbytes>` | read-only raw dump at a 512-byte LBA. Requires `O_DIRECT` and fails on unsupported or incomplete reads. Check the exit status before using the output. |
| `usb-backup <disk> <nonce> <store-lba> <store-sectors> <image-lba> <image-sectors>` | uncached read of the durable USB Connection byte from the stock FAT12/BK4 settings image on FAT32 or the verified single-FAT exFAT NoFatChain layout. Supply the current guard nonce and both launcher extents. Prints `usb_mode=NN nonce=...` on success. A guarded caller must keep the existing reader probe and recheck the live session before using the result. |
| `hdr <file> <abs-lba> [<file-offset> <run-sectors>]` | writes the `A5KEMUNAND01` header through the existing file (never creates it) |
| `lovl <file> <abs-lba> <file-offset> <start> <nsect>` | writes the `A5KLOVL01` header of a logical-overlay partition image (boot/0019) |
| `patch <ko> <abs-lba> [<lovl-lba> <start> <nsect>]` | writes the extent's absolute LBA into the module's `A5KCFG01` config word |
| `resolve <disk> <path>` | read-only: MBR → exFAT or FAT32 walk from the whole-disk node; prints `fs= lba= sectors= contiguous=` (absolute LBA). Used by the launcher at every start. |
| `vhdr <disk> <lba> emu <sectors>` / `vhdr <disk> <lba> lovl <start> <nsect>` | verifies a store / overlay header at an LBA (exit 3 = absent, 1 = mismatch) |
| `vimg <disk> <lba> <src> <nsect>` | byte-compares raw card sectors with a source (enroll verification, O_DIRECT) |
| `fput <file> <offset> <src> <nbytes>` | writes into an existing file without creating or truncating it (enroll copy through the card FS) |
| `watch <disk> <store-lba> <store-sectors> <image-lba> <image-sectors> [<card-dir>]` | the guard's **ownership checker** (boot/0028), started by the launcher, daemonizes (log `/android/a5k/watch.log`). Read-only on the card. Through `/proc/a5k_emunand`: `ping` every 2 s; on `sub=verify` re-resolves both files (same LBA, same size, one extent; exFAT: the allocation bitmap still marks them used, when it did at the first check) and answers `verified <token>`, or `detach <why>` after a failed re-try; the same check every 10 s while `UP`; while `AWAY` with the session's card in the slot (same volume serial) and the files gone or moved: `detach` at once; asks for `hold` when the camera's card file system fails twice while `UP`, except when `A5K/` is simply absent (ENOENT) while the disk still reads without our files (in-camera Format, folder deleted): then `detach` at once. Every disk open is bracketed by `probe` / `probe end`. Exits when the guard is `DETACHED` / `LATCHED`. |

### State node `/proc/a5k_emunand` (`emunand` target, boot/0028)

Read (any user), one line, `why=` always last:
`state=UP|AWAY|DETACHED|LATCHED sub=-|hold|verify|flush away=<n> back=<n> dirty=<rows> odirty=<sectors> wr=<n> rd=<n> hdrchk=<n> vtok=<n> vok=<n> hold=<0|1|2> watch=<s since the checker's last ping, -1 never> opn=<card disk open count> base=<at load> prb=<0|1> awayms=<ms> nonce=<16 hex> why=<reason>`.
`sub`: `hold` = writes stopped for a hand-over (1 = asked from user space, 2 = the card disk gained an opener: USB mass storage); `verify` = card back, headers and nonce match, waiting for the ownership check; `flush` = verified, backlog being written.

Write (root; mode 0644 on a root-only system), one command per write:

| command | effect |
|---|---|
| `detach [why]` | M1: requests terminal detachment and waits for `DETACHED` or `LATCHED` (`-EAGAIN` after 30 s). An in-flight operation or handle drop can outlast that state transition. |
| `format-detach` | Queues a strict drain from a clean `UP` state. A later read reports `format=waiting`, `format=ready` or `format=failed`. The worker reports ready after dropping its card handles and draining references. A timed-out BIO disables this path for the session. The NAND guard stays active. |
| `hold [why]` / `release` | stop card writes (state `AWAY`, the away timeout runs) / end a user-space hold (a hand-over hold ends by itself when the extra opener is gone) |
| `verified <token>` | the ownership check of return `<token>` passed (`-EINVAL` for a stale token); valid 15 s |
| `ping` | the checker is alive |
| `probe` / `probe end` | the checker has the disk open (one opener above the base allowed, 5 s at most) |

The node is the last step of the load and cannot fail it. Without it (resolve failure, logged loudly) no card return can be confirmed, so a removal ends in `DETACHED`.

**Launcher** (`launcher/`, boot/0020–0022): `LAUNCH.SH` on the card (`A5K/`) is the single entry point — checks everything first, then unmount → (enroll) → guard → mount → settings reload; any failure before the guard loads leaves the camera stock. It then injects the Track B custom UI (`A5K/A5KUI.SO` via `A5K/A5KINJ`, boot/0022); UI payload absent = emuNAND only, UI failure = exit 3 with the emuNAND left up. `mkcard.py` builds an emulator card image. See `launcher/README.md`.

`shtest` runs on the host (`cc`), not in the cross image:
`cd emunand && cc -O1 -g -Wall -Wno-unused-function -DA5K_GUARD_SHADOW -DA5K_SHADOW_HOSTTEST -o build/test_shadow test_shadow.c && ./build/test_shadow`

## Use (load → verify → experiment → recover)

The guard is a headerless, kallsyms-resolved module (no symbol versioning) that
patches the live `nand.ko`/`lld.ko`/`mumin` FTL leaves under `stop_machine` and
restores them on `rmmod`. It needs root; delivery/transport is the usual
route-b chain (RAM tmpfs `/android/a5k/`, never flash).

1. **Load.** `insmod a5k_nandguard_hb.ko`
2. **Go/no-go (this is the real-device oracle substitute, GAP G):**
   `dmesg | grep a5k_nandguard`
   - **GO** requires `SHADOW active, 15 leaves hooked`. **Fewer than 15 = an
     unhooked NAND path — do NOT run the experiment.**
3. **Experiment.** Do the NAND-touching work. The guard prints, live:
   - `HB live (N pages shadowed, 0 overflow), w=../.. e=../.. ...` — the guard is
     capturing writes; `overflow` must stay `0`.
   - `*** OVERFLOW *** ... writes FAIL-CLOSED` — **STOP**: the shadow table is
     full, further writes are refused. This is NAND-safe (zero flash writes,
     oracle delta 0 confirmed). Fail-closed returns `-EIO` to the writer (fixed
     2026-12-11, `A5K_FTL_WRFAIL=-0x20001`; the old `1` made the FTL hang) so the
     operation *fails* rather than *hangs* — recover by freeing the condition or
     `rmmod`/reboot (reboot restores stock NAND). Size the shadow (`SH_N`) to the
     experiment to avoid overflow; at production `SH_N=2048` it needs ~8.4 MB of
     distinct pages in one session.
4. **Recover.** `rmmod a5k_nandguard_hb` (prints the final summary and restores
   the original leaves), **or** power-cycle. Either returns NAND to stock.

> The shadow is **not** reboot-surviving by design (a cold FTL rescan re-keys the
> physical `(pblk,page)` map): that is the brick-safety property, not a bug —
> reboot always recovers stock. Persistent CoW belongs to the later
> replacement-transition phase, not to the safety guard.

## Emulator validation

The guard is validated with the `sony-a5000` QEMU machine using the acceptance
oracle `xp/6x 0x2ff00` (the model's physical write/erase/mark/extra counters):
a guarded `/setting` write must leave all counters at **delta 0**. See
`docs/RE/boot/0014` §9 (E1 runs) for the recorded passes and
`packages/emulator/run.sh` (`A5K_SHELL`, `A5K_SD`) for the harness.
