# BOOT_TIME — a5000 boot-time profile and optimization plan (for the custom system)

> Written 2026-11-15. RE agent (measurement, emulator experiments, and design only). No real-device writes/commits.
> Source: cold-booted the **unmodified stock fw 1.10** on `emulator/` (QEMU `sony-a5000`) and measured with
> the snsc boot-time ring (PA 0x834C0000) + klog ring (0x834E0000) + screen dumps + guest shell process tracing.
> Related: `emulator/docs/RE_WARM_RESUME.md` (WBI/HOT snapshot boot), `emulator/docs/BOOT.md` (2-stage boot),
> `emulator/docs/RE_USERLAND_SUBCPU.md` (userland/av-cam sequence), `app/docs/NATIVE_PORT_PLAN.md` (Track B),
> CLAUDE.md §1 (zero brick) · §2 (two tracks).

## 0. Design constraints (confirmed by the user)
- **Keep Sony's processing results 100% identical**: camera engine, image pipeline, encoding, AF/AE/AWB, lens/sensor control,
  media DB, image quality. Boot shortening targets the **UI layer, Android, non-essential bloat + ordering/parallelization/snapshot boot**.
- The **init of processing components itself may be optimized**, but **only when the output is completely identical**
  (engine state and messages identical; for capture operations, A/B proof that the captured bytes are identical). Items that change flash are marked **[design only]**.
- In the emulator, experiments that disable processing are allowed **for measurement purposes only**; the recommendations preserve processing.

## 1. Measurement method · time-axis caveat ⚠️
- **Only guest time is reported.** The host (macOS, many agents running concurrently, load avg 16~47) is slow, so
  **wall-clock time is inflated ~2x versus the real guest** (b1 wall-clock CamReady 16.9s vs icount 8.6s).
  So every figure is **guest seconds** taken from (a) kernel printk/snsc ring timestamps (sched_clock), (b) `jiffies_64` (PA 0x80360240, HZ=100),
  (c) `-icount shift=0,sleep=off` (deterministic time based on the guest instruction count).
- `ic5` (stock cmdline, no shell) T_shoot 8.69s ≈ `ic0` (ttyAM1 shell instrumentation) 8.71s → **instrumentation overhead is negligible**,
  confirming the instrumented values represent the stock boot.
- Instrumentation hook: the stage-1 loader loads a **hooked initrd** (`/sbin/init` = watcher + original init) instead of the stage-2 initrd;
  after the usr mount it logs new PIDs to the kernel log at 200ms intervals (`A5KBT proc …`) and replaces IMDB/Android
  with bind mounts. Stock binaries, NAND, and kernel are **unmodified** (emulator only, zero brick).
- Scratch: `scratchpad/re-boottime/` (`bt2.py` harness, `pbt.py` ring parser, `ana.py` milestones, runs `ic0`~`ic5`).

## 2. Cold-boot timeline and critical path (guest seconds)

It is a 2-stage boot (`emulator/docs/BOOT.md`): **stage-1 = NAND loader kernel** (loads MUMIN/Backup/
av-cam.bin into RAM with Sony's NAND stack, then resets) → **stage-2 = the real kernel + UI**. The snsc ring is reset in stage-2 and starts from 0 again.

| Stage | Range (stage-2 guest s) | Duration | Contents | Critical path? |
|---|---|---|---|---|
| **S1** stage-1 loader | separate kernel, 0→1.6 | **~1.6s** | Full Linux boot → NAND module insmod → copy av-cam.bin/Backup.bin → `reboot -f` | ✅ |
| **A** stage-2 kernel | 0→0.30 | 0.30s | initramfs (8MB) unpack, 4×A5 SMP bring-up, basic drivers | ✅ |
| **B** init | 0.30→0.64 | 0.34s | rootfs/usr/system/setting mounts, **33 .ko insmods**, bootin→im.elf fork | ✅ |
| **C** im.elf u+i stage | 0.64→1.10 | 0.46s | dlopen+init of ~60 infra libraries, **liro→av-cam entry_pre/main** (0.68) | ✅ |
| **D** engine internal init + Android wait | 1.10→3.56 | **2.46s** | av-cam internal sequence + **wait for settings DB restore** (zygote at 2.79s, then arbiter BOOT_CMP at 3.56) | ✅ |
| **E** first UI composition | 3.56→3.93 | 0.37s | viewUnified/libObj object creation, panel ON, **OSD shown** (T_osd≈3.6) | ✅ |
| **F** wait for live view YC pin connection | 3.93→8.60 | **4.67s [?]** | `EV PIN_OPEN`→`CamReady`. Waiting for sensor YC output — **suspected emulator exaggeration** (ISP not modeled) | ✅ |

- **stage-2 → shooting screen ≈ 8.7s; cold boot total including stage-1 ≈ 10.3s (guest).**
- **First OSD display (T_osd) ≈ 3.6s (stage-2) / ≈5.2s (total).** Full OSD (T_shoot) ≈ 8.7s / 10.3s.
- Critical path in one line: `stage-1 loader → stage-2 kernel → init (modules/mounts) → im.elf infra → av-cam engine (sensor/SA/YC) → UI composition`.
  The OSD does not wait for CamReady and is already up at 3.6s (E is not blocked by F — good design, keep it).

### 2.1 Consumers on the critical path
- The dominant stretch is **D (2.46s) + F (4.67s) = 7.1s, ~82% of the total**, and both are the **av-cam camera engine** (Sony processing, to be preserved).
  However, D contains a **wait for the Android settings DB restore** and F contains a **wait suspected to be emulator exaggeration**, so there is room to shorten them
  through ordering/parallelization *without touching the processing itself* (§4).
- Android (zygote 2.79s, system_server 2.84s, servicemanager/vold/netd/installd/mediaserver from 0.87s) is
  **CPU3-only** via `taskset 0x8` and parallel to the engine (CPU0-2) → **off the first-frame critical path**. One **exception**: the UI's BOOT_CMP
  depends on `libSyncAndroid`'s settings restore (→ `/android/data` mount, concurrent with Android startup), so **the Android data path
  is on the critical path** (see ic1 in §3).
- The 33 module insmods are cheap at 0.33→0.41 (~80ms). The only heavy thing is liro (av-cam entry_pre, done by ~0.68).

## 3. Experiment results (each on a fresh NAND clone, icount, guest seconds)

| Run | Change | T_osd | T_shoot | i_end | BOOT_CMP(DAC) | CamReady | Verdict |
|---|---|---|---|---|---|---|---|
| **ic0** | Stock (shell instrumentation) baseline | 3.68 | 8.71 | 1.10 | 3.56 | 8.60 | Baseline |
| ic5 | Stock cmdline, no shell | 3.80 | 8.69 | 1.14 | 3.64 | 8.60 | Instrumentation overhead ≈0 confirmed |
| **ic3** | Removed peripheral IMDB entries (8: hdmi/cec/nfc/wlan/gps/compass/geo/usbhost) | 3.58 | **8.71** | 1.09 | 3.38 | 8.60 | **Path shortened by 0** — peripherals are already parallel (CPU3) |
| ic1 | Removed all of Android (s_start_android→tmpfs stub) | — | **none (hang)** | 0.90 | — | — | **UI not reached** (no engine BOOT_CMP/CamReady until 55s) |
| ic2 | Android removed + SyncAndroid (row100) IMDB removed | — | none (hang) | 0.91 | — | — | Still hangs |
| ic4 | Android removed + 24 peripherals/USB/SyncAndroid removed | — | none (hang) | 0.84 | — | — | Still hangs |

**Key findings**
1. **Removing peripheral libraries (ic3) does not shorten reaching the shooting screen** — they already start in parallel on the i2 thread (CPU3, tgt=4), so
   they are off the critical path. However, **RAM/CPU contention is reduced** (host-load sensitivity corroborates this: b1 wall-clock 16.9s vs ic0 8.6s).
   → Rather than *removing* them, *deferring them until after the first frame* relieves only contention while preserving functionality (parity).
2. **Removing Android wholesale makes the UI hang (ic1/ic2/ic4)** — the `/android/data` (vfat)
   mount + cgroup + Android init that s_start_android.sh sets up are **entangled with the camera engine's UI readiness (BOOT_CMP)**. Dropping only SyncAndroid does not fix it →
   simple removal is impossible. **A clean removal must replace the settings DB restore path** (the Track B native UI restores itself from the SD — §4-2).
3. The closeness of zygote 2.79s → BOOT_CMP 3.56s supports the Android-wait nature of segment D (klog: zygote 2.79, bootanim retries 2.85/3.55).

## 4. Custom-system optimization plan (ranked) — preserving Sony processing

### ⭐ 1. Snapshot/WBI boot — the biggest lever [design only]
- Use the fast path the stock firmware already uses, for our system: **take the fully booted state as a NAND snapshot (WBI) and, at power-on,
  restore that image to DDR** (boot mode 11=SS), or, if power is maintained, **HOT resume** (boot mode 2, DDR self-refresh maintained).
- Effect: **skips all of S1+A+B+C+D (≈6~7s).** `RE_WARM_RESUME.md`: HOT resume = device resume 2.4ms + task
  thaw, giving "return to the shooting screen within seconds, continuous uptime, no stage-1, no Linux banner". **The snapshot is itself the initialized engine state,**
  so identical Sony processing is guaranteed by definition (snapshot = proof).
- Estimate: cold ~10s → **snapshot boot ~1~2s**. (This SS/HOT is exactly why the stock camera feels fast.)
- Emulator feasibility: HOT resume is **already confirmed working** with `warm-resume=on` (RE_WARM_RESUME §7). The WBI generation machinery
  also exists in the fw (cmdline `cmpr.path=/system/sabin/ssboot.bin`, nflasha5 `WBI1`). A custom WBI is generated after our boot.
- Needed: WBI partition writes + a bootloader SS branch → **it changes flash, so design only** (real-device work only after the replacement-stage conditions of CLAUDE.md §2 are met).

### 2. Replace the UI layer (Track B native) → no Android startup
- With a native standalone UI, zygote/system_server/launcher/mediaserver/servicemanager/vold/netd/installd are
  **not started at all** → removes the CPU3 parallel load and the RAM (cgroup 113M).
- **However, the settings DB restore must be replaced** (cause of the hang, §3-2). NATIVE_PORT_PLAN §3: the native UI **re-applies the last settings itself
  from the SD `ILCEREMO/`** (equivalent to the A2D restore) → cuts the SyncAndroid dependency.
- Path savings: the Android-wait portion of D (1.1→2.8, **~1.7s [?]**) — recovered if our UI does not tie the first frame to the DB restore.
- Emulator feasibility: the native UI itself is the Track B M0~M2 task. For measurement, A/B the path that launches the UI SDCom-only and draws the OSD without BOOT_CMP.

### 3. Merge the 2-stage boot (remove the stage-1 loader) [design only / bootloader]
- Stage-1 **boots full Linux one more time (~1.6s) only to copy av-cam.bin/Backup.bin/MUMIN**, then resets.
  If the bootloader/board does this copy directly, the second kernel boot is unnecessary.
- Effect: **~1.6s saved.** Emulator: the board (`sony_a5000.c`) can already preload → a single-kernel path can be designed.
- On the real device this belongs to the bootloader (not in the update package) → **design only**. HOT resume already skips stage-1 (reference pattern).

### 4. Defer non-essential services (until after the first frame) — preserve functionality
- Wi-Fi (ath6kl+supplicant), NFC, HDMI, CEC, USB gadget, orb-server/WebApi, DLNA, audio ALM, etc. start **after CamReady**.
  As ic3 shows, removing them does not shorten the path (already parallel), but **deferred startup reduces CPU/RAM contention in the cold-boot segment**
  (lower host-load sensitivity on the shared 4×A5). All functionality is kept (parity) — only the start time is delayed.
- Implementation: use the IMDB "on demand" (msg 0x940021) path — take the row out of the i-stage and invoke it from the CamReady handler.

### 5. Tidy init scripts / kernel cmdline (minor)
- The mke2fs/dd (ram8/9) and chk_bkfile in s_start_android.sh run **only when bk.bak is absent (first boot)** → normal boots already skip them.
- Kernel: the stock firmware already uses `console=ttynull` (zero serial spam) and only the klog ring. **Do not use `console=ttyAM1` in production**
  (UART cost + resume deadlock, RE_WARM_RESUME §7 "Known issue"). The delay calibration is already skipped by fixing `lpj=`.
- Effect: tens to hundreds of ms. Low priority.

### 6. Optimize Sony processing init (guaranteeing identical output + A/B proof) — speed only, processing preserved
- **SA defect table / ZIT cold-job cache**: reuse the defect table that av-cam computes on every cold boot (idt_cam/sa_dfdet results,
  `RE_RAW_DEVELOP`/`RE_COLD_BOOT_MODE`) as an **initialized SA state snapshot** (no recomputation each time).
  Proof: compare still/defect-correction output on capture operations for **byte identity**.
- **Guarantee overlap of sensor YC startup (F) and UI composition (E)**: even now the OSD (3.6s) appears before CamReady (8.6s) (E is not blocked by F).
  The 4.67s of F is **suspected emulator exaggeration [?]** (ISP not modeled → presumably an infinite wait for YC output followed by a timeout). On the real device, sensor startup is
  typically ~0.5~1s, so **a separate real-device measurement is needed**. Keep and strengthen the stock behavior in which the UI enables the OSD/controls first without waiting for live view frames.
- **Do not re-run the stage-1 copy on HOT resume**: already skipped (RE_WARM_RESUME). Keep it in the design.
- **Methodology for proving identity of engine init reordering/parallelization (mandatory)**: every reordering/cache is A/B-checked in the emulator for
  (a) **identical sequence** of engine events in the snsc ring (Os/Oc/Og objects, PIN_CONNECT, SET_PANEL_OUT, CamReady),
  (b) **identical full SDCom parameter dump** after boot (`native/sdcom` sdprobe getparams),
  (c) once capture becomes possible, **byte-identical captured frames/stills**. If any one differs, that optimization is discarded.

## 5. Target estimates (guest time, all Sony processing preserved)

| Configuration | Cold boot → shooting screen (guest, estimated) | Notes |
|---|---|---|
| Stock (measured baseline) | **~10.3s** (emulator; includes F exaggeration [?]) | stage-1 1.6 + stage-2 8.7 |
| +native UI (no Android startup) + service defer | OSD ~2~3s, shooting = depends on measured F | Recovers Android wait ~1.7s + contention |
| +single kernel (stage-1 merge) [design] | Additional **−1.6s** over the above | Bootloader work needed |
| **+snapshot/WBI boot** [design] | **~1~2s** | Skips all init stages, preserves processing-state snapshot → the practical target |

**Recommendation summary**: (1) The final goal is **custom WBI/HOT snapshot boot (~1~2s)** — identical processing is guaranteed by the snapshot.
(2) Until then, the practical shortening is **native UI with no Android startup + non-essential service defer + (bootloader) single kernel**.
(3) Leave Sony's engine processing alone, applying only the **defect-table cache and init reordering** under identity A/B proof.
(4) Peripherals (Wi-Fi/NFC/HDMI/audio, etc.) are to be **deferred, not removed** — preserving functionality while only reducing contention.

## 6. Open items · follow-up [?]
- **Whether F (live view YC 4.67s) is emulator exaggeration or a real-device property is unconfirmed** — possible timeout in an emulator without an ISP model.
  The sensor YC startup needs real measurement from a real-device cold-boot klog/snsc dump (the device is currently powered off).
- **The exact gate** for the hang on Android removal (ic1/2/4) — apart from SyncAndroid, it is not separated which of the `/android/data` mount/cgroup/Android init
  blocks the engine BOOT_CMP. One more experiment is recommended before the native UI design (a stub that keeps only `/android/data` alive).
- Emulator reproduction of the custom WBI **generation** path (creating the ssboot image after our boot) has not been started — RE_WARM_RESUME verified only **resume**.
- Because host load inflates wall-clock by 2x, **even the absolute guest seconds are an emulator upper bound** — real-device absolute time is separate (stock perceived ~1.4s range).
