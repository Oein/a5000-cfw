# Recovery map (RECOVERY MAP) — how far can the main firmware be broken and still be revived over USB

> Scope: covers **only the "reachability" of the recovery path**. How to write to flash (the firmware-writing procedure) is outside the scope of this document and is not described.
> Purpose: a **prerequisite check** for CLAUDE.md §1 (zero brick risk) / §2 (replacement transition only after the recovery path is fully secured). Measured in the emulator: "when the main firmware is eventually replaced, what must not be touched so that USB recovery (= reaching the updater core) is not cut off?"
>
> Environment: QEMU `sony-a5000` machine, **unmodified** Sony a5000 fw 1.10, a **pristine NAND clone** for every experiment (`cp -c pristine.nand`), `backup/` is never touched. Not a real device. Binary `qemu-recov` (= shared/qemu-system-arm-sgc1m), loader = `emulator/provision/loader.cpio` (current tree). Ports 46570–46572.
> Related: `emulator/docs/RE_UPDATER_BOOT.md` (updater core boot contract), `RE_REBOOT.md` (sub-micro power cycle after SWITCH_MODE), `RE_USB_HOST_PATH.md` (USB path), `RE_GUEST_SHELL.md` (guest root shell = emulator-only aid).
> `[?]` = unproven.

---

## 0. One-line conclusion

**The recovery lifeline is two NAND partitions — `nflasha1` (updater core, independent kernel+initrd, 6 MiB plain FAT) and `nflasha2` (`/setting`, the updater flag + Backup.bin).**
Even if the main firmware (`/system`=nflasha3, `/usr`=nflasha15, Android=nflasha16) is **wiped entirely**, the updater core **depends only on those two**, boots independently, and reaches the USB updater shell. However, **to get to the updater the `/setting/updater/mode` flag must be in NAND**, and **the only software path that sets that flag is "when the main firmware is alive enough to run the USB gadget + `up.sh`" (USB `SWITCH_MODE`).** If the main is broken so badly that it cannot even do that — i.e. the screen is black and USB does not enumerate — **there is no software path left to set the flag.** Then one must rely on the real bootloader's own updater entry (key combination / boot-failure counter), which cannot be represented in the emulator → `[?]`.

---

## 1. Experiment results table

Each row was run on an **independent fresh NAND clone**. "UI boot?" = reaching the shooting screen, "USB enumeration?" = whether `pmca-console info -d socket` finds the device, "updater reached?" = whether, with the flag set, `pmca-console updatershell -m ILCE-5000` reaches the updater shell prompt at **054C:03E2** and answers `help`.

| # | Damage level | UI boot? | USB enumeration? | Updater reached? | Evidence (run / log) |
|---|---|---|---|---|---|
| 1 | **Baseline (stock)** | ✅ shooting screen | ✅ MTP **054C:08D3**, `info`→ILCE-5000/fw 1.10 | ✅ `updatershell` SWITCH_MODE → sub-micro power cycle → **054C:03E2** updater shell, answers `help` | e1 |
| 2 | **Flag pre-existing** (`touch /setting/updater/mode; sync` on the pristine clone, then power cycle) | — (straight to updater core) | updater MSC **054C:03E2** | ✅ the loader boots the updater core regardless of main state (`a5k-loader: /setting/updater/mode set -> updater core (nflasha1)`) | e2 |
| 3a | **First 1 MiB of `/usr` (nflasha15) zeroed** = im.elf and all kernel modules lost | ❌ every `/usr/kmod/*.ko` open fails, no im.elf, black screen | ❌ gadget does not come up (`No devices found`) | ⚠️ **impossible** via the USB path (the ❌ above). ✅ if the flag pre-exists (`Sony DSC ... updater mode`, `help`, Done) | e3a |
| 3b | **First 1 MiB of Android (nflasha16) zeroed** = `/android/system` cannot be mounted | ❌ im.elf starts but `zygote` is disabled (`cannot find /system/bin/app_process`), Android dies, black screen | ❌ gadget does not come up | ⚠️ USB path impossible. ✅ if the flag pre-exists | e3b |
| 3d | **First 1 MiB of `/system` (nflasha3, main kernel+initrd+av-cam) zeroed** | ❌ **normal boot fails even to enter stage-2**: the stage-1 loader reports `a5k-loader: FAILED: system mount` → falls to its own fail `/bin/sh` | ❌ | ⚠️ USB path impossible. ✅ if the flag pre-exists (nflasha1 is **fully independent** of nflasha3: the updater loads its own kernel/initrd from nflasha1) | e3d |
| 3c | **im.elf runtime disabled** (libupdaterufp.so bind-mask) | — | — | **Cannot be judged `[?]`**: see §3 | e3c (flake) |
| 4 | **Non-flag updater entry** (key hold at power-on / boot-failure counter) | — | — | **`[?]` cannot be represented in the emulator** — §4 | — |

Supporting facts:
- The SWITCH_MODE flow of the baseline (e1) is reproduced as in `RE_REBOOT.md`: sub-micro off data `factor 13(OFF_BY_UPDATE), next 0x20(restart), cold` → `power-off line p0.10 low` → `sub-micro power cycle` → DDR/IRAM clear → cold boot → nflasha1 updater (977 820 B kernel @0x81528000, 3 809 280 B initrd @0x80628000).
- UFP mode **deletes `mode*` by itself** at startup if `comp` exists (`execute_ufp.sh`), so a normal camera is back to **normal on the next boot** after an updater round trip (RE_UPDATER_BOOT §5). That is, the flag is a "one-shot toggle for the recovery round trip", not permanent state.
- The nflasha1 md5 is unchanged in every damage experiment (`c06cc96d...`): wiping the main does not touch the updater partition (confirmed).

---

## 2. Why this happens (structure of the recovery path)

```
Power on
  └─ (real) bootloader  ─┐
       stage-1 loader    │  Is there /setting/updater/mode?
                         ├─ yes → load updater kernel+initrd from nflasha1 → updater core
                         │          └─ sauu → USB gadget 054C:03E2 (MSC) → PMCA updater shell
                         └─ no  → nflasha3 (/system) main kernel+initrd → stage-2
                                    └─ mount /usr (nflasha15) · Android (nflasha16) → im.elf · zygote → UI · USB (MTP)
```

- **The updater core is self-contained with only nflasha1 + nflasha2 (flag).** It takes its own kernel, initrd, and `sauu` entirely from nflasha1 and **references none** of the main's `/system`, `/usr`, or Android. → This is why 3a/3b/3d in the table are all "updater ✅ if only the flag exists".
- Conversely, **whether the main firmware opens USB depends entirely on the main-side software.** The USB MTP gadget comes up only when the app framework of im.elf/libObj (`ModelUsbMtp…`) raises it. In e3b, even with im.elf running, the gadget did not come up once Android died → **for USB enumeration, im.elf being alive is not enough; the app/model tree is also needed** (observed).
- There are only two normal paths that **write** the flag `/setting/updater/mode`:
  1. **USB `SWITCH_MODE` (0x30)** → the main fw's `libupdaterufp.so` → `system("up.sh user")` creates the flag + sub-micro restart. **The main must be alive enough to run USB + up.sh.**
  2. **`touch` from a root shell** (OpenMemories telnet or the emulator-only `A5K_SHELL`). This too requires the main fw (or at least a shell) to be up.

→ **Key safety proposition:** recovery (reaching the updater) requires either "the flag already exists" or "the main is alive enough to set the flag". **If the main is broken all the way to 'black screen + no USB enumeration', there is no way to set the flag by software alone.**

---

## 3. Why e3c (im.elf runtime disabled) cannot be judged `[?]`

- The method tried (bind-mounting an empty file over `libupdaterufp.so` from the root shell) is a **tmpfs runtime change that disappears on reboot** → it cannot show "recoverability of the next boot". The method is inappropriate.
- Also, many of those runs hit the av-cam **task-113 NULL memcpy oops** (`PC 0x4394aa4c / LR 0x437dee4d`), which is the **emulator CPU starvation artifact** recorded in `emulator/docs/RE_ENGINE_OOPS.md` (unrelated to the real device; it worsens when load avg is 30+ with many parallel QEMUs on the host). It is not a recoverability signal.
- A clean stand-in for the situation "im.elf does not come up" is already provided by **3a (/usr wiped)**: the im.elf binary and kernel modules are all in `/usr`, so wiping /usr means im.elf cannot start and → both UI and USB die. Hence "im.elf unusable → loss of the USB recovery path" is established by 3a.

---

## 4. Non-flag updater entry (key hold / boot-failure counter) `[?]`

- The emulator's stage-1 loader (`provision/loader.sh`) decides on the updater **only by whether the file `/setting/updater/mode` exists**. A fallback updater entry on boot failure is **not in the model**: as 3d shows, when the main fails to come up the loader just falls to a fail `/bin/sh` and does not switch to the updater automatically.
- The real Sony bootloader binary has not been obtained/modeled (RE_UPDATER_BOOT §3, open items 1 and 2 of §7). So **whether the real device has key-combination / boot-failure-counter entry cannot be confirmed in the emulator** → `[?]`. It is a problem that only one real-device cold boot (flag only, without `ud_send_lsi`) could settle (RE_UPDATER_BOOT open item 1).
- Holding HMP `sendkey` during power-on is also **meaningless without a bootloader** (input arrives only through the kernel uinput `event0`, which is after boot). Concluded as not representable.

---

## 5. What must never be touched to keep recovery (conclusion)

When designing the replacement transition (the final goal of CLAUDE.md §2), **the following must be preserved to keep USB recovery alive**:

1. **`nflasha1` (updater core) — absolutely inviolable.** No matter how much the main is changed, if this is intact then "with only the flag" it comes back to life. If replacement work overwrites nflasha1 or breaks its validity, it is a **real brick**. (In the experiments nflasha1 had an unchanged md5 throughout, confirming its role as a safe zone.)
2. **`nflasha2` (`/setting`) — home of the flag and Backup.bin.** If the FAT is broken, there is no place to set the flag and Backup recovery is shaky too.
3. **Preserving the "ability to set the flag".** In practice the most dangerous point. If the replaced main UI/app cannot keep the **USB SWITCH_MODE path (load libupdaterufp → run `up.sh user` → sub-micro restart) or a root shell** alive to the end, then when something goes wrong in a later stage **there is no software path to set the flag and recovery is cut off.** → To have a safety margin, the replacement firmware must "always be able to answer the USB command/shell that hands over to the updater, before it breaks itself".
4. Therefore **mandatory prerequisites before starting the replacement transition:** (a) guarantee nflasha1/nflasha2 integrity + secure an external (NAND dump) recovery path, (b) guarantee that **flag entry (USB or shell) remains** whatever state the replacement dies in, or, if that is impossible, **first confirm on the real device that non-flag bootloader entry (§4 `[?]`) exists**. If any of these is missing, replacement is forbidden under CLAUDE.md §1.

## 6. Open items / limits `[?]`

- §4: key-combination / boot-failure-counter updater entry of the real bootloader — cannot be represented in the emulator; one real-device cold boot is needed.
- Damage was simulated only as **zeroing the first 1 MiB** of each partition (no host-side raw image writing tool was used; guest shell `dd` was applied only to the clone NAND). Deeper damage that makes the kernel/initrd itself "unbootable" (e.g. all of nflasha3 malformed) was represented by 3d (head wipe → `FAILED: system mount`), and only confirmed that the loader cannot go to the stage below. What the real bootloader does in that situation is `[?]`.
- `/usr` and `/system` are read-only squashfs/ext2/LZPT, so the clone was broken by writing **directly to the block device** with guest `dd`, **without runtime host modification** (write success and md5 change confirmed). It takes effect after a power cycle (the damage effect was observed on reboot in all of 3a/3b/3d).
- e3b: USB did not enumerate even though im.elf was alive — the precise boundary of "how much of the app/model tree is needed to bring up the USB gadget" was not measured `[?]` (no effect on this document's conclusion: either way, severe damage = USB loss).
