# Sony process · thread · kernel-module map — "what to keep and what can be removed" (Track B)

> Written 2026-11-15, **RE only** (no code commits · firmware modification · real-device contact). All measurements were taken in the **emulator** (`emulator/`,
> QEMU `sony-a5000`, stock firmware 1.10 unmodified, user NAND pristine clone, `A5K_SHELL` UART2 root shell).
> Notation: **[V]** = behavior observed on the emulator, **[S]** = static (decompile/IMDB/symbol) evidence, **[?]** = unconfirmed.
> Background: CLAUDE.md §1 (brick risk) · §2 (two tracks) · §5; `re/NOTES.md` §8·§10·§11; `re/static/SUMMARY.md`;
> `app/docs/NATIVE_PORT_PLAN.md` · `NATIVE_DEPLOY.md` · `TRACKB_RUNTIME.md`; `emulator/docs/RE_USERLAND_SUBCPU.md`.
> **CPU figures are emulator-relative** (the emulator runs at ~0.35× real-device speed, and HZ accounting also differs). Only ratios (%) are meaningful. Memory is measured from /proc (KB).

---

## 0. One-line conclusion + reflecting the user's guidance

Goal = **keep Sony's software "processing" 100% unchanged** (camera engine · image pipeline · JPEG/RAW/movie encoding · AF/AE/AWB ·
lens/sensor control · media DB · image quality) and **replace/remove only the UI layer (stock views/menus), Android, and other cruft**. Each item is
classified as **`[Keep = Sony processing]`** / **`[Replace·Remove = UI/Android/cruft]`**; for kept items we added a column **"Optimizable while guaranteeing identical output?"**
(idea + how to prove equivalence on the emulator) and a **flash-change-required (brick tier, design only)** marker.

**Key measurements (stock Diadem shooting screen, idle, §1):**
- Of total idle CPU, the **av-cam engine (liro, 127 ITRON tasks) ≈ 28%**, **im.elf ≈ 24%**, **kernel threads ≈ 7%**,
  **all of Android ≈ 0.2%** [V]. → Android uses almost no CPU when idle, but **occupies ~77 MB of RAM** (below).
- Memory (PSS): **the sum of the 13 Android processes = 77.3 MB** [V] (44% of the 175 MB total). im.elf's own RSS ≈ 28.8 MB
  (+ the `/dev/stream` engine DMA mapping ~34 MB is a hardware buffer, not net RAM).
- **Runtime removal experiment [V]**: with `kill -STOP`, **zygote · system_server · mediaserver · vold · netd · installd all frozen** →
  **the stock shooting screen kept rendering as is and the engine (liro) · im.elf continued normally** (screen dump `r5/stop.png`, engine 22%/im.elf 19%).
  ⇒ **Android is not on the critical path of the Diadem (shooting) route** = removable at runtime. (However, Scalar "app mode" entry =
  SDCom D2A · the stock launcher UI involves Android — §4.)

---

## 1. Full process/module table (measured + classified)

Memory PSS (KB), CPU = % of total CPU (4 cores) over a 65.7 s idle window. "Removable?" is on a **runtime** basis (no flash writes).

### 1.1 Native (non-Android) user processes

| Process | Role | PSS(KB) | CPU% | Needed by | Class | Runtime-removable? (evidence) |
|---|---|---:|---:|---|---|---|
| **im.elf** (pid≈145) | Sony's main multithreaded process: Rigel Window Server · ScalarDaemon (SDCom) · engine object agents (ObjCamera/Renderer/Player/MovieRecorder) · media/network Infra · **and the stock UI (appFw+MINT+viewUnified)**. Internal breakdown in §3 | 64931\* (RSS 28872) | ~24 | Almost everything | **Mixed** — mostly keep, replace only the UI threads | ✗ Cannot remove as a whole (hosts engine · Rigel · SDCom). Replace only the UI part (§3) |
| **av-cam** (liro-kliro_N, 127 ITRON tasks, run in-kernel by `liro.ko`) | **Camera engine RTOS**: sensor/ISP, AF/AE/AWB, exposure sequence, capture/development, live-view VDF, lens · sub-MCU link | kernel (§1.3) | ~28 | All of shooting | **Keep (Sony processing core)** | ✗ Never (it is the engine itself) |
| **bootin.elf** (130) | im.elf boot-stage forwarder (IMDB `0x940005` system()) | 575 | ~0 | im.elf startup | Keep (boot glue) | ✗ (boot only, harmless when idle) |
| KIKILOG_* (157/566) | Sony log ring buffer | small | ~0 | Diagnostics | Cruft (diagnostics) | △ Removable at runtime but harmless, low cost |

\* im.elf PSS 64931 KB is the smaps sum (includes the 34 MB `/dev/stream` engine DMA mapping). Net anonymous+library RSS is 28.8 MB.

### 1.2 Android (chroot `/android`, pinned to CPU3, memcg 113 MB) — **all "cruft" candidates**

| Process | Role | PSS(KB) | CPU% | Why it exists | Class | Runtime-removable? |
|---|---|---:|---:|---|---|---|
| **system_server** (424, 47 threads) | Android framework (Window/Input/Power/Battery Manager etc.) | **40277** | 0.1 | Foundation for running SF + the app launcher | Replace·Remove | ✓ Engine/UI survive freezing [V] |
| **zygote** (172) | Dalvik VM fork foundation (surfaceflinger built in) | 13633 | 0 | App · SF process creation | Replace·Remove | ✓ [V] |
| **scalaralauncher** (497, 9 threads) | Stock "application list" launcher app | 9872 | 0 | App-mode UI | Replace·Remove | ✓ [V] |
| **arasoftkeyboard** (475, 7 threads) | Soft keyboard (network input etc.) | 6014 | 0 | Text input | Replace·Remove | ✓ [V] |
| **avindex.process** (492, 7 threads) | Android-side media indexing helper | 4301 | 0 | Gallery/sharing | Replace·Remove (※the DB itself is the native InfraDatabase) | ✓ [V] |
| **mediaserver** (173, 5 threads) | Android StageFright (streaming/thumbnail helper) | 2249 | 0 | Wi-Fi transfer/playback | Replace·Remove | ✓ [V] |
| vold/netd/installd/servicemanager/debuggerd/ueventd/init | Android init family | ~1000 total | 0 | Android boot | Replace·Remove | ✓ [V] |
| **Android total** | | **77333** | ~0.2 | | **Replace·Remove** | ✓ Shooting screen · engine normal with everything frozen [V] |

> **Runtime removal experiment (§0)**: after `kill -STOP` of the 6 Android processes, `r5/stop.png` = a complete shooting OSD, engine · im.elf normal.
> **Android is unnecessary on the Diadem path**. The only path where Android is actually required = **Scalar app-mode entry (SDCom D2A/launcher)**,
> and in Track B this is replaced by the **native launcher APK + native UI** (§4, `TRACKB_RUNTIME.md` §3).

### 1.3 Kernel modules (lsmod, 33) — Sony drivers

| Module | Size | Role | Class | Removable? |
|---|---:|---|---|---|
| **dmm** | 2.41 MB | **DRAM manager** (allocates the engine's physically contiguous buffers) | Keep (engine-required) | ✗ |
| **liro** | 50 KB | av-cam engine loader / in-kernel execution host | Keep (engine) | ✗ |
| **backup** | 59 KB | `/setting/Backup.bin` propId R/W (persistent settings) | Keep (settings persistence) | ✗ |
| **osal_uipc/osal_utm/osal_ulogio/utimer** | 86 KB | OSAL IPC message queues · timers (transport layer for SDCom · Rigel · engine) | Keep (IPC backbone) | ✗ |
| **grm_ma / grm_gles** | 27 KB | GPU memory (physically contiguous) · GLES2 kernel | Keep (compositing/display) | ✗ |
| **nand / lld / ldec / dmac / devno** | ~190 KB | NAND FTL · LZ decoder · DMA | Keep (storage/boot) | ✗ |
| **ms_drv / mmc_drv / mcmn_drv** | 319 KB | SD/MS card drivers | Keep (storage media) | ✗ |
| **sprop** | 10 KB | Sensor props | Keep (sensors) | ✗ |
| **input / indctr / sircs / i2c / udate** | 64 KB | evdev input · indicators · remote · I2C · RTC | Keep (input/HW) | ✗ (input = our UI also uses event0) |
| **hdmi / cec** | 171 KB | HDMI output · CEC | Keep (processing/IO) | △ Could be left unloaded if HDMI is unused (boot trimming, flash) |
| **usb_portMonitor / usbg_sen / usb_extcmd** | 51 KB | USB gateway (MTP/charging/extension commands) | Keep (USB) | △ |
| **nfc** | 9 KB | NFC resources | Keep (wireless) | △ Could be left unloaded if NFC is unused (flash) |
| **accel / mag / compass** | 18 KB | Gyro/magnetometer (shake/level/geotag) | Keep (processing) | △ |
| **stream / stream2** | 3 KB | Engine video stream nodes (`/dev/stream*`) | Keep (live view/capture) | ✗ |
| **kikilog** | 24 KB | Diagnostic log | Cruft (diagnostics) | △ (flash trimming) |

**Conclusion (modules)**: of the 33, **none is "UI-only"**. All are engine · storage · input · IO processing layers. The only removable ones are
**unused peripherals (HDMI/CEC/NFC/kikilog), and even that — leaving them unloaded in IMDB — is a flash change (brick tier)**. Runtime gain ≈ 0.

---

## 2. Classification summary: "Sony processing — keep" vs "UI/Android/cruft — replace·remove"

### 2.1 Keep (Sony software processing, identical output must be guaranteed)
- **The entire av-cam engine** (liro 127 tasks): sensor/ISP, AF/AE/AWB, exposure · capture sequences, RAW development, live view.
- **Processing services inside im.elf**: ObjCamera/ObjRenderer/ObjPlayer/ObjMovieRecorder/ObjStillRecorder/ObjAudio* (engine object
  agents), libmpr (movie/still codecs · DCF media manager), InfraStillPool/Database/CacheMgr (media DB), InfraMediaConfig/
  Common/Fsys/Mount/Detect (storage), InfraAvbbc/MovieEncoder/StillEncoder/Decoder (encoding), libsencore (sensor core),
  libScalarDaemon (SDCom server), **Rigel Window Server + libObj GPU driver** (compositing/display), InputServant (evdev creation),
  network/USB/HDMI Infra (IO).
- **32 of the 33 kernel modules** (§1.3).

### 2.2 Replace·Remove (UI layer + Android + diagnostic cruft)
- **All of Android (77 MB)**: zygote/system_server/scalaralauncher/arasoftkeyboard/avindex/mediaserver/vold/netd/installd/…
  → replaced by the Track B native UI + (if needed) a native launcher APK. Fully removed in the final standalone stage.
- **The stock UI layer inside im.elf** (§3.2): appFw.so + MINT (libmintx) + viewUnified2-8 + cmn_view_*/BizFw + Caution*.
  → replaced by our UI (Rigel client). **But replacing im.elf as a whole = flash (brick tier)**; at runtime only "idling" is possible (§3.3).
- **Diagnostics**: kikilog/KIKILOG (low cost, optional flash trimming).

### 2.3 Mixed (caution)
- **im.elf**: processing services (keep) and UI (replace) live in **the same address space** in one process. They cannot be separated at runtime — killing the process
  kills the engine glue · Rigel · SDCom as well. See §3.
- **libObj.so** (15 MB file, RSS 8 MB): GPU driver + Rigel WindowServer + engine object agents + some rendering = **mostly keep**.
  The pure "view tree" is on the viewUnified*/appFw side, and libObj is the processing/compositing layer beneath it.
- **avindex.process** (Android): merely an indexing "helper"; **the media DB itself is the native InfraDatabase/StillPool** (keep). Remove avindex.

---

## 3. Breakdown inside im.elf (UI threads/libraries vs services our UI needs)

im.elf = 158 threads. Names and owning libraries were cross-checked with `re/ida/libIMDB.imdb_raw.txt` (IMDB stage table) + `/proc/145/maps`
smaps + measured thread names (`r1`, `r5`).

### 3.1 im.elf threads that use CPU on the idle shooting screen [V]

| Thread (tid name) | Total-CPU% | Owner | Nature |
|---|---:|---|---|
| **THREAD_INFRA0** | ~11 | libObj/Infra worker | Compositing/display · engine glue (OSD→GRM→VDF every frame). **Mostly keep** |
| **Appframework** | ~11 | **appFw.so** | **Stock UI application framework** (view/menu engine). Redraws the OSD even when idle. **Replacement target** |
| grm_dn_vdf_if | ~1 | libObj (grm) | GRM→VDF display interface. Keep (Rigel path) |
| I-InputRepeat / monio (input) | ~0.5 | InputServant | evdev input. Keep |
| uipc_proxy_0..3 | ~0 | osal_uipc | IPC. Keep |

> **Meaning**: even on a shooting screen with no operation, the stock **Appframework constantly burns ~11% CPU** (redrawing OSD state). This is
> the core of the CPU that a UI replacement can cut. The engine (28%) and compositing (THREAD_INFRA0 11%) stay because they are kept.

### 3.2 The **stock UI libraries** in im.elf's address space (= replacement targets) [S, smaps]

| Library | File size | RSS(KB) | Contents |
|---|---:|---:|---|
| **appFw.so** | — | (small) | App framework (Application_System_Init, loads AppConfig.so) — UI lifetime/view system |
| **libmintx.so** (MINT) | 1.49 MB | 868 | Sony **MINT UI toolkit** (MintUser/MintString/MintMap, widgets/scenes) |
| **viewUnified2.so** | 4.72 MB | 3136 | **Main menu/view tree body** (6 tabs/20 pages/106 items; ViewBase/CmnView) |
| viewUnified3-8.so | 0.23–0.55 MB | ~0.2 each | Sub-views (playback/settings/network etc.) |
| cmn_view_processDataMgr / cmnviewViewModel / CmnViewIroiroConDataMgr / cmnviewMRUtil | 0.56 MB+ | small | View data model/utilities |
| libBizFw.so / libBizFw2.so | 0.31 MB | 260/196 | View–business logic |
| CautionConfig / CautionRsrcConfig / ModelCautionConfig | 1.61 MB | 1404 | Warning/caution dialogs |
| `/usr/share/app/*.uxc,.uxb` | — | ~1.4 MB (disk) | UI resources (images/strings/styles/layouts) |

These are the **pure UI** = replaced in Track B by our Rigel-client UI. Total RSS ≈ 6–7 MB + resources.

### 3.3 im.elf service libraries (= our UI depends on them, keep)
libObj (Rigel WS+GPU+engine agents), libScalarDaemon (SDCom), libmpr/libmprctrl/libclema (codecs · media), libSysDef,
libMWF, InputServant, libInfra* (Database/StillPool/CacheMgr/Media*/Fsys/Usb*/Hdmi/Nfc/Wlan/Net/LiveViewClient…),
libHapiLib/libStm (Scalar HAPI = Android camera HAL bridge), libsencore, arbiter (ABT), libosal_*.

### 3.4 Can the im.elf UI be **idled at runtime**? vs. flash required
- **Possible at runtime (brick risk 0)**: to make the UI "stop drawing", **enter Scalar (app) mode** = im.elf composites an external
  client (our Rigel window) instead of the stock view. Then appFw's main surface is dropped (`ctx+8=0→valid`) and our window is composited
  topmost [V, `TRACKB_RUNTIME.md` §1.3]. The stock view thread (Appframework) remains resident but **stops foreground drawing, lowering CPU**.
  However, the official trigger for switching to "app mode" is the launcher APK (Android) or an external `ABT SET_A` ([V] but with the risk of damaging the state machine, see the §4 caution).
- **Flash required (brick tier, design only)**: to make appFw/viewUnified **not load at all**, modify the IMDB stage table (stage `a`,
  row 102 `appFw.so Application_System_Init`) → **replace im.elf or `/usr` flash**. This is CLAUDE.md §1 **highest risk (a real
  brick)**. Forbidden until the standalone switch-over stage. Since runtime idling already recovers most of the CPU, the priority is low.

---

## 4. The only path where Android is actually needed + Track B replacements

| Stock feature | Android dependence | Track B replacement | Status |
|---|---|---|---|
| Scalar app-mode entry (SDCom `connect` allowed = D2A state 5) | im.elf, on "app list" entry, arbiter `SET_A`→ScalarDaemon open | **Native sends ABT cmd=2 directly** (SDCom opens without an app) [V] / officially a transparent launcher APK | [V] (a lone SET_A risks damaging the state machine → the launcher APK is safe, `TRACKB_RUNTIME.md` §3.3) |
| Receiving all keys (MENU/shutter/playback/zoom) | Foreground app's `AppInfoReceive`→ABT cmd 3 | Transparent launcher APK + native event0 reading (+ direct ABT cmd 3) | [V] (§`TRACKB_RUNTIME.md` §2.3) |
| SurfaceFlinger compositing | zygote/system_server | **Unnecessary** — directly a Rigel WindowClient (`rglCreateWindow("UX_DEBUG_CLIENT")`) | [V] (SF is just one Rigel client) |
| Screen output | — | libObj/libdihal dlopen (bionic, run as root inside the chroot) | [V] |
| Running the native UI process | OpenMemories backdoor (nativeExec, root outside the chroot) | APK-bundled binary → tmpfs → exec | [V] (`NATIVE_DEPLOY.md`) |

⇒ **Realistic Track B** (real-device brick risk 0): **most** of Android (system_server/launcher/keyboard/avindex/mediaserver) can be idled via
`kill -STOP`/not started, and is harmless to the engine · UI [V]. But **one thin Android launcher APK** is kept
to handle app-mode entry · all keys · backdoor execution (transparent Activity). **Fully standalone (Android 0)** requires the RE of the entry message for im.elf to attach
ScalarBase+surface without Android (incomplete [?], `TRACKB_RUNTIME.md` §3.3 clues) + WBI cold-boot RE → flash tier.

---

## 5. Per "keep" item — optimizable while guaranteeing identical output? (+ emulator equivalence proofs)

> Principle: the **output/behavior of Sony processing must be bit-identical**. Below are resource-saving ideas under that premise and **how to prove it**.
> A **flash** marker = brick tier (design only, forbidden until standalone).

| Kept item | Optimization idea (output unchanged) | Equivalence proof (emulator A/B) | flash? |
|---|---|---|---|
| **av-cam engine** | Do not touch (engine = the output itself). The only room: reduce non-engine load by leaving unused modules unloaded | N/A (engine code unchanged) | — |
| **im.elf UI constant redraw (Appframework 11%)** | Switch to app mode to stop the stock view's foreground drawing; our UI posts **only changed frames** (dirty-rect) | A: stock OSD / B: our UI. Compare **frame counts A/B** via `p3d-draw <target>` in `-trace dmp_smaph_job` → ours should be fewer, and the **SDCom message trace identical** (settings/shooting commands) | Runtime (app mode) = no / full non-load = **flash** |
| **Rigel compositing (THREAD_INFRA0/grm 11%)** | Keep. But if our UI does not cover the live-view plane with a **transparent region (alpha0)**, only a small amount of OSD is composited | Confirm panel register `0xF3440144` (YUV/OSD-on bits) + ch51/ch53 base are **identical A/B** (live-view plane unchanged), compare only the OSD compositing amount | No (runtime) |
| **Media DB (InfraDatabase/StillPool)** | Keep. Remove only Android's `avindex.process` helper | Byte-identical **DB files (DCF/index)** diff created on SD (with/without avindex A/B) | No |
| **Movie/still encoding (libmpr/Avbbc/Encoder)** | Keep (image quality unchanged). Remove only Android's mediaserver (StageFright) helper | With identical shooting input, confirm **generated JPEG/MP4 bytes/hash identical A/B** | No |
| **Settings apply path (SDCom)** | Keep. Make our UI→SDCom messages use **the same msgId/param** as stock | **SDCom trace + Backup.bin diff** before/after a stock menu toggle vs. our command → byte-identical (`re/scalar/*.tsv` map) | No |
| **Unused peripherals (HDMI/CEC/NFC)** | Leave the corresponding Infra stages · `.ko` unloaded in IMDB → RAM · boot time ↓ | Boot log · lsmod A/B, confirm **no functional regression** in shooting/playback/settings (assuming those features are unused) | **flash** (IMDB/`/usr` modification) |
| **Diagnostic logs (kikilog/ULOGIO)** | Leave unloaded or suppress at `dmesg -n 1` level | No functional regression + RAM/CPU A/B | **flash** (non-load) / runtime (suppression) |
| **All of Android (77 MB RAM)** | Idle (kill -STOP) → finally don't start | §0 experiment: after freezing, **shooting screen · engine · SDCom A/B normal** (`r5/stop.png`) | Runtime = no / not starting at boot = **flash** (init script) |
| **Rewrite im.elf itself as a lightweight process** | A slim im.elf containing only the processing services (excluding UI libraries) → RAM ↓ | **Message traces of all SDCom/Rigel/engine + capture output bytes A/B identical** | **flash** (binary replacement = a real brick, forbidden until standalone) |

---

## 6. Recommended minimal set for the Track B standalone stage

### 6.1 Keep (required, feasible on a real device with brick risk 0)
- Kernel + 33 modules (excluding unused peripherals is flash, so **keep everything for now**).
- **av-cam engine** (liro) — inviolable.
- The whole **im.elf** process (Rigel WS · ScalarDaemon · engine agents · Infra · HAPI). UI libraries **stay resident but idle** (app mode).
- **Our native UI**: bionic binary (run as root in the chroot `/android`) = Rigel client + event0 + SDCom (glibc helper).
- **One thin launcher APK** (transparent Activity): handles app-mode entry · all keys · backdoor exec.

### 6.2 Runtime removal (brick risk 0) — immediately applicable on a real device
- Idle or don't start the Android **system_server/scalaralauncher/arasoftkeyboard/avindex/mediaserver** →
  **reclaim ~65 MB RAM** (assuming the minimum zygote for the launcher APK is kept). Engine · UI survive [V].

### 6.3 Flash change required (brick tier — design only, forbidden before full verification · securing a NAND recovery path)
- **Don't load appFw/viewUnified** in the IMDB stage table (complete removal of the stock UI) → replace im.elf or `/usr` flash.
- **Don't start Android at all** (modify init `s_start_android.sh`) → reclaim all 77 MB.
- Leave unused modules (HDMI/CEC/NFC/kikilog) unloaded → RAM · boot time.
- Rewrite a slim im.elf (excluding UI) → additional RAM.
- **All are `/system` · `/usr` · NAND flash = CLAUDE.md §1 highest risk**. Only at the standalone switch-over stage, after the WBI regeneration RE is complete.

---

## 7. Reproduction (this session)
- Binary: `<scratchpad>/re-procs/qemu-procs` (= shared `qemu-system-arm-sgc1m`), pristine NAND clone per run.
- Startup: `A5K_SHELL=46581 A5K_NAND=… A5K_QEMU=… ./run.sh -display none -monitor tcp:127.0.0.1:46580,server,nowait -M usb-socket=127.0.0.1:46582`.
- Measurement tools (scratch `re-procs/`): `src/psnap.c` (single-process /proc snapshot: dumps stat/smaps for all tasks without hundreds of forks —
  ARM musl static, `psnap c`=CPU, `m`=memory, `s PID`=per mapping), `tools/parse.py` · `agg.py` (CPU window · group aggregation), `tools/run.py`.
- Data: `r5/cw_a.txt` · `cw_b.txt` (65.7 s CPU window), `r5/mem_diadem.txt` (memory), `r5/stop_*.txt` · `r5/stop.png` (Android freeze experiment),
  `r2/smaps_im.txt` (im.elf per mapping), `re/ida/libIMDB.imdb_raw.txt` (stage table).
- Caution: under high host load the engine oops `PC 0x4394aa4c, liro-kliro_113` (emulator vCPU starvation, `emulator/docs/RE_ENGINE_OOPS.md`,
  unrelated to firmware/our code) → drops to the Exception monitor. After 5 minutes idle, power saving (keep alive via key injection).

## 8. Remaining unknowns [?]
1. The official Scalar-entry message without Android (im.elf attaches ScalarBase+surface) — the standalone crux (`TRACKB_RUNTIME.md` §3.3 clues).
2. WBI cold-boot/snapshot regeneration (standalone boot) — `re/static/SUMMARY.md` §5.
3. The exact breakdown of THREAD_INFRA0's 11% into "compositing (keep)" vs "appFw render glue (replace)" — thread names are not granular enough.
4. Whether leaving unused modules unloaded has engine side effects (whether HDMI/CEC/NFC are implicit dependencies of engine initialization) — needs measurement before flash.
