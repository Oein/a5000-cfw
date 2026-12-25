# Starting the im.elf-free firmware from the SD card

`A5K/REPLACE.SH` starts `engine_host`, the SD guard, the watcher and our UI from the files on
the card. It takes every address from the card in the slot. **It has run in QEMU only, never on
a camera.** Do not run it on hardware without the user's explicit instruction (CLAUDE.md §1).

The UART stager (`scripts/stage-replacement.py`) still works and still knows only the fixture
layouts. It stays the development path.

## 1. Entry precondition

The launcher starts from a bare guest and refuses anything else. In QEMU `a5k_handover.ko`
([boot/0033](<../../../docs/RE/boot/0033. im-elf-free-entry-without-flash-write.md>), section 10)
reaches this state from a normal stock boot, places the two seed files and runs the script:

- `im.elf` is not running and has not left a guard, `liro` or an `engine_host` behind;
- nothing has mounted the card, and `/setting` is the plain NAND partition;
- `/android` is a tmpfs, and it holds two seed files copied from the card:
  `A5K/REPLACE.SH` as `/android/a5k/replace.sh` and `A5K/A5KBOOT` as
  `/android/a5k/a5kstore` (mode 755).

The seed is needed because the card has no power on a bare guest: `/dev/mmca` returns `ENXIO`
until the native media library opens it. The kernel also has no exFAT driver. The handover module
reads both files while stock still powers the card, checks them against `REPLACE.MD5` and keeps them
in the new kernel's ramdisk. In the runs of section 5 below, the test harness typed them in over UART2
instead; everything else came from the card.

## 2. Card files

Built only with `--replacement` (`mkcard.py`, `mkpayload_dir.py`). The default payload is
unchanged. `REPLACE.MD5` is separate from `MD5SUMS` for that reason.

| file | content |
|---|---|
| `REPLACE.SH` | the launcher |
| `A5KBOOT` | `a5kstore` plus the commands below. Installed as `/android/a5k/a5kstore`, the path the UI expects |
| `ENGHOST` | `engine_host-replacement-enroll-shutdown`, used for first enrollment and re-entry |
| `HANDOVER.KO` | optional (`--handover FILE`): the entry module, loaded by hand in the stock session |
| `REPLACE.LOG` | 64 KiB, preallocated; overwritten in place with the last run's log |
| `REPLACE.MD5` | md5 of the three programs above and of `EMUNAND.KO`, `BKRELOAD.KO`, `A5KUI.SO` |

`EMUNAND.BIN` needs its store header first, as for the normal Card CFW (`a5kstore hdr`).
`mkcard.py` writes it. `mkpayload_dir.py` cannot, because the address depends on the real card.

`a5kboot` adds `card-open` (power the card, close it properly on `SIGTERM`), `cat` (read a card
file through the raw disk), `nonce`, `usb-source`, `enroll`, `logpad` and `rawput`. `enroll` and
`rawput` write raw sectors, but only to block device 250:10 and only inside the extent they
resolved themselves; `rawput` accepts only `REPLACE.LOG`. The holder must close its handle: if it
exits without `mcmn_drv_close`, the engine's own open fails with -2147483644.

## 3. Order of the start

Checks come first. `replace.sh --check` stops after step 4.

1. **entry**: the precondition above, and the firmware files it needs. With `im.elf` alive it
   exits 10 and touches nothing.
2. **card**: load the stock kernel modules (RAM), power the card, check the node is 250:10.
3. **payload**: read `REPLACE.MD5` and the files into tmpfs and compare every md5, the running
   script and tool included.
4. **layout**: `resolve` both files (one extent, same file system, large enough, no overlap),
   store header, overlay header. An enrolled card must have no `A5KFLUSH` marker and must pass the
   strict `usb-backup` read. A blank card needs an all-zero 4 KiB header area, and the USB mode is
   read from the NAND copy. Only MTP and PC Remote are accepted. Patch the tmpfs guard copy.
5. **setting**: save `Backup.bin` to tmpfs, remount physical `/setting` **read-only**.
6. **enroll** (blank card): copy the partition into the resolved extent, read it back uncached,
   write the header last. An interrupted copy leaves the header area blank and is redone.
7. **engine**: close the card, start `engine_host`, wait for its SD gate.
8. **guard**: resolve and compare the card again, unmount `/setting`, load the guard, require its
   four markers, `state=UP` and a new nonce.
9. **overlay**: mount `/setting` read-write, now on the card; reload Backup; compare the live USB
   mode; then release the engine's gate.
10. **watch**, **ui**: native card mount, watcher heartbeat, guarded USB read, UI running.

Started by the handover, a non-zero exit (and a finished `--check`) restarts the camera to stock.
Any failure stops there. Until the guard is proven, `/setting` is left read-only or unmounted, and
the engine leaves by itself when its 120 s gate expires. There is no undo: power-cycle.

The log is `/android/a5k/replace.log`. It is also written to `A5K/REPLACE.LOG` (with the tails of
the engine and UI logs and the guard's kernel messages) before the engine starts, before the
guard loads, at the end, and on every failure once the card is open. A refusal at **entry** is
only printed, or is in tmpfs.

## 4. Limits

- The strict exFAT reader accepts 512-byte sectors, clusters up to 128 KiB, a one-cluster root and
  `A5K` directory, the standard upcase table, and a contiguous allocation bitmap of up to 16
  clusters. Other layouts are refused. `a5kstore` itself keeps its one-cluster bitmap limit
  (128 GiB); only `A5KBOOT` reads larger cards.
- A card with a flush marker (cut during shutdown) is refused, not repaired.
- The guard's cold path is used on every start. HOT resume is still open (SPEC §7.49).
- Kernel module order, timing and card power were checked against the QEMU machine only.
- After an entry through the handover, a lever OFF soon after the start hangs, and later ones sometimes do
  (boot/0033, section 10). Not solved.

## 5. Tests (QEMU, 2026-12-25)

Bare NAND image `ae17d6a7…f63b1c`. Its SHA-256 was the same before and after every run below, and
also when read once with the guard up. The two seed files came over UART2, the rest from the card.

| case | result |
|---|---|
| FAT32 16 GiB, 333 MiB of other data first (store 706688, overlay 1886400): first enrollment | UI running, clean lever OFF |
| same card: cold re-entry; again after the VM was killed while running | UI running, new nonce each time |
| exFAT 32 GiB, 700 MiB of other data first (1471488, 2651392): first enrollment, cold re-entry | UI running both times |
| exFAT 256 GiB, two-cluster bitmap (52480, 1232384): first enrollment | UI running |
| exFAT 128 GiB (44032, 1223936), entered from a stock boot by the handover: `--check`, first enrollment, cold re-entry | see boot/0033, section 10 |
| `im.elf` alive (stock boot) | exit 10; mounts and modules unchanged |
| no card | stops at **card** |
| card without the replacement files, `EMUNAND.KO` missing, wrong md5 | stops at **payload** |
| store header zeroed, overlay header damaged, fragmented overlay, flush marker, USB mode 02 | stops at **layout** |
| guard module that `insmod` refuses | stops at **guard**; `/setting` unmounted, no UI |

In the payload and layout refusals the card was unchanged apart from `REPLACE.LOG`, and `/setting`
was left read-only. The UART stager was run again with the changed `continue-replacement.sh`:
FAT32 enrollment, FAT32 re-entry and the 64 GiB exFAT fixture all reached the UI.

With no card, the first version crashed inside the media library, because its error log needs
`MWF_Init`; this kernel then stops in its exception monitor. `card-open` now calls `MWF_Init`.

Host tests: `python3 packages/custom-binary-app/emunand/tools/test_a5kboot.py` (needs `cc`;
the exFAT cases need `mkfs.exfat`).

## 6. Build

```sh
docker run --rm --user "$(id -u):$(id -g)" -v "$PWD/packages:/work" a5k-cross sh -ec '
  make -C /work/custom-firmware replacement replacement-enroll replacement-shutdown replacement-enroll-shutdown
  cd /work/custom-binary-app/emunand && make boottool'
python3 packages/custom-binary-app/emunand/launcher/mkcard.py card.img --replacement
```

The build fails if a program needs more than `GLIBC_2.4`. The two shutdown variants did need
`GLIBC_2.7` (`__isoc99_sscanf`) before 2026-12-25. Two clean builds gave identical files.
