# Track B path (b) — driving our UI from inside im.elf (in-process), without app mode/SDCom

> Written 2026-11-15, **RE only** (no code commits · firmware modification · real-device contact). All dynamic observations are on the **emulator**
> (`emulator/`, QEMU `sony-a5000`, stock fw 1.10 unmodified, user NAND pristine clone, `A5K_SHELL` UART2 root shell).
> Notation: **[V]** = emulator observation, **[S]** = static (decompile/IMDB/symbol/binary string) evidence, **[?]** = unconfirmed.
> Background: CLAUDE.md §1 (brick 0) · §2 (two tracks); `app/docs/SONY_PROCESS_MAP.md` (im.elf breakdown · Appframework 11%),
> `app/docs/TRACKB_RUNTIME.md` (Rigel/SDCom/input runtime), `app/docs/NATIVE_DEPLOY.md` (backdoor deployment),
> `app/docs/NATIVE_PORT_PLAN.md` · `app/native/uicore/` (uicore adapters), `cfw/docs/RECOVERY_MAP.md` (recovery invariants),
> `cfw/docs/BOOT_TIME.md` (boot profile), `cfw/docs/A6400_PORTABILITY.md` + ivica00/sony-a6400-research (reference implementation).

---

## 0. At-a-glance summary / conclusion

**Path (a)** (current): installed APK launcher → enter app mode (D2A/state 5) → an **external process** controls the engine over SDCom (osal_uipc IPC) +
composites through a Rigel `UX_DEBUG_CLIENT` window. App mode is needed only for the "external" process. The a6400 has no APK platform, so (a) is impossible there.

**Path (b)** (this document): load our UI code **inside the im.elf address space**, suppress the stock UI (appFw/MINT/viewUnified), and
drive the engine with **the same in-process internal calls as stock**. App mode/launcher APK/SDCom are all unnecessary. Same shape as the a6400's only path.

Key findings (emulator pid 147 = im.elf):
- im.elf is a single **glibc** process (`/lib/ld-2.11.2.so`), and the UI libraries **viewUnified2/8 · libmintx (MINT) · libMWF ·
  libObj · libScalarDaemon · libsdcom are all loaded in the same address space** [V]. The stock UI is
  dlopen+init'ed via the **IMDB stage table** (row 102 `appFw.so Application_System_Init`), and the engine is driven by **internal calls within the same process**.
- The stock UI's **in-process control API = `viewManagerIf/ViewBase/LkmBase::requestModelExecute("model/<NAME>", len, ParamList*)`**
  (namespaces model/CAMERA, model/STILL_REC, model/DISPLAY, model/MOVIE_REC_MANUAL, model/MEDIA …), with parameters as MWF `ParamList/ObjMsg` [S].
  This is the **in-process equivalent of SDCom msgIds**. In-process we can simply call it directly.
- The in-process compositing target = **`UX_MAIN_WINDOW`** (the server's own main surface). The app-mode gating of (a) (`ctx+8==0`) applies **only to external
  clients** — being inside the server, we can **composite over the live view directly in Diadem (stock shooting) mode**.
- **RAM-only injection = ptrace** (a root backdoor process attaches to im.elf → dlopens a tmpfs `.so` + patches functions). Brick 0, recovers on reboot.
  This is the same method that ivica00 proved on a real a6400 (freeze 174 threads → patch → resume, `.so` hooking).
- **Persistence (production)**: unlike the a6400, the a5000's `/etc` and `/usr` are **ro flash**, so there is **no** writable `/etc/ld.so.preload` [V].
  Lowest-brick-tier persistence = **the installed APK (low tier, deletion = full revert) boot autorun re-runs the ptrace injection on every boot** + (optional) **the `/setting/mode/dmode` LD_PRELOAD hook
  that stock already uses** (§6). The recovery invariant (updater reachable) is strictly preserved.
- We set **boot time ≤ stock** as the acceptance criterion. The injection hook fires lightly in im.elf's startup phases (B/C), and the stock UI work we suppress
  (appFw/viewUnified init + constant 11% OSD redraw + waiting for the Android settings-DB restore) outweighs our added cost, so **net equal-to-faster** holds (§7).

---

## 1. How is the stock UI coupled to im.elf? (question 1)

### 1.1 IMDB stage table = in-process plugin/registration registry [S][V]
`im.elf` (21KB loader) processes `libIMDB`'s **stage table** (`re/ida/libIMDB.imdb_raw.txt`, 147 rows) in order to bring up
all subsystems. Each row:
- `type` = kind: `10000001`=`.ko` insmod, `20000001/2`=library dlopen + `init=` call, `20000004`=app.
- `file=` target, `init=` entry function, and the `sus=/res=/inact=/act=` lifetime callbacks (suspend/resume/inactive/active).

Key UI-related rows:
| row | type | file | init | Meaning |
|---|---|---|---|---|
| 30 | 20000002 | **libMWF.so** | `MWF_Init` | Registers **Model/Framework** (engine-control middleware) |
| 102 | 20000004 | **appFw.so** | **`Application_System_Init`** | Starts the app framework (`act=AppConfig.so`, `inact=AdjChkConfig.so`). UI lifetime/view system — **the stock UI entry point** |

That is, the stock UI is coupled as a **dlopen+init-based plugin**. `appFw.so`'s `Application_System_Init` loads `AppConfig.so`
to build the view system (viewUnified*/MINT) and runs the **"Appframework" thread** (even idle on the stock shooting screen it redraws the OSD at ~11% CPU —
`SONY_PROCESS_MAP.md` §3.1).

### 1.2 Emulator confirmation — the whole UI in one address space [V]
Simultaneously mapped in im.elf (pid 147) `/proc/147/maps` (emulator):
```
/usr/bin/im.elf  /lib/ld-2.11.2.so(glibc)
/usr/lib/libObj.so  /usr/lib/libMWF.so  /usr/lib/libmintx.so
/usr/lib/viewUnified2.so  /usr/lib/viewUnified8.so
/usr/lib/libScalarDaemon.so  /usr/lib/libsdcom.so
```
→ **The processing services (libObj = Rigel WS + GPU + engine agents, libScalarDaemon = SDCom server) and the UI (viewUnified/MINT/libMWF/appFw) are in the
same process · same address space.** Code placed in here can call everything directly. (libsdcom is also loaded but unnecessary in-process — §2.)

### 1.3 Where "plugin/registration" happens
- **Engine registration**: the engine object agents inside libObj (ObjCamera/ObjRenderer/ObjPlayer/ObjMovieRecorder etc.) are
  the in-process proxies of the av-cam engine. The UI calls them indirectly through **MWF models** (model/CAMERA etc.) (§2).
- **Rigel registration**: libObj's `rigel::WindowServer(_DI/EGL)` is the **server body**. The stock UI draws in the **same process** as the server
  on the main window `UX_MAIN_WINDOW` (`aUxMainWindow`, libObj .rodata) — no external window-creation protocol (Communicator queue) needed.
- **Input registration**: `InputServant` creates uinput `/dev/input/event0`, and the foreground view routes keys via ABT. The in-process UI
  intercepts the stock view handlers or reads event0 directly (§5).

---

## 2. In-process control API (question 2) — the internal equivalent of SDCom

The way the stock UI drives the engine is **execution of named models**. Rather than sending numeric msgIds to an osal queue like SDCom,
it **directly calls functions in the same address space**.

### 2.1 The central call — `requestModelExecute` [S]
libObj/viewUnified symbols (`re/ida/libObj.so.names.tsv`, `viewUnified2.so.names.tsv`):
```
viewManagerIf::requestModelExecute(char const* name, ulong len, ParamList*)   // libObj .text 0x3948e0
ViewBase::requestModelExecute(char const*, ulong, ParamList*)                 // libObj .text 0x392912
LkmBase::requestModelExecute(char const*, ulong, ParamList*)                  // libObj .text 0x3864d0
CmnViewModelIfWrapper::requestModelExecute(...)  LkmBase::pushEvent(Event*)
AbstractUtilityManager::createRequestModelExecuteEvent(int, ulong, ParamList*)
View::requestModel(int)   ViewBase::requestModel(char const*)   View::setModelRequest(bool)
```
viewUnified calls these through `.plt` (e.g. `CmnViewFocus::requestModelExecuteSetAfAreaModeFlex(int,int,bool)`).

### 2.2 Model namespace — the internal version of the "SDCom command table" [S]
`model/*` in the viewUnified2 string table (`viewUnified2.so.strings.tsv`) (= the first argument of `requestModelExecute`):
```
model/CAMERA  (most referenced = shooting-control body)   model/STILL_REC   model/MOVIE_REC_MANUAL
model/DISPLAY   model/MEDIA   model/HISTOGRAM   model/LED   model/POWER   model/AUTO_POWER_OFF
model/USB_POWER model/REMOTE  model/CLOCK  model/SPEAKER model/CEC model/AIRPLANE model/JET
model/ROOT  model/HANDOVER  model/INH_WRAPPER  model/WATER_DEPTH  model/BROWSE_REPAIR  …
```
→ All areas — settings/shooting/display/power/media — are exposed as models. **Our in-process UI can call `requestModelExecute` on these models directly**
(settings read/set, shutter/AF/zoom, live-view layout, power, etc.).

### 2.3 Parameters/messages = MWF [S]
`MWF::ParamList`, `MWF::ObjMsg`, `MWF::Param`, `MWF::ParamStd_Template<T,Type>`, `MWF::ParamArray_Template<…>`,
`MWF::Struct::GetValue`. libMWF (`MWF_Init`) registers this scheme. Model execution results/state are also read via `ObjMsg::GetParam(uint)`.

### 2.4 Events
Engine events are delivered in-process from libObj object agents → MWF `pushEvent(Event*)` → View handlers. (Unlike the external path's
SDCom `RegisterEvent 0x0001`, registration/reception are all callbacks.) The received-ID meaning table is approximated by `re/scalar/event_dispatch.tsv`.

### 2.5 External (SDCom) ↔ internal (model) correspondence — both converge on the same engine agents
| Action | Path (a) external SDCom | Path (b) in-process model |
|---|---|---|
| Settings read/change | `0x1002`/`0x1003`/Shift `0x101a…` | `requestModelExecute("model/CAMERA", …)` |
| Shooting/AF/zoom | `0x1006/0x1008/0x102e…` | `model/CAMERA` + `CmnViewFocus::…` helpers |
| Live-view layout | `0x0604/0x0603/0x0606` | `model/DISPLAY` |
| Movie | `0x3002/0x3003` | `model/MOVIE_REC_MANUAL`, `model/STILL_REC` |
| Composited output | Rigel `UX_DEBUG_CLIENT` (external, needs app-mode) | Rigel `UX_MAIN_WINDOW` (in-process, no gating) |

> Note: the "command name ↔ ParamList layout ↔ model routing" of `requestModelExecute` was **identified from static symbols**, but each model's
> exact argument schema **needs to be confirmed by decompilation + emulator calls** [?]. The SDCom request table (`re/scalar/request_params.tsv`) and
> `settings_sdcom_map.tsv` are the cross-validation sources for the value mapping (since both converge on the same engine agents).

---

## 3. Injection mechanism ranking (question 3) — RAM-only vs flash, by brick risk

> Common premise: we already hold **native root** via the backdoor (telnet/`nativeExec`, outside the chroot, `NATIVE_DEPLOY.md` §1).
> im.elf = glibc `ld-2.11.2.so` (honors LD_PRELOAD, non-setuid) [V]. Kernel 3.0.27_nl-rt106 RT = same family as the a6400.

| # | Mechanism | flash write? | Brick risk | Impact on recovery (updater) | Reversibility | Emulator verification | Assessment |
|---|---|---|---|---|---|---|---|
| **(b)** | **ptrace code injection (running im.elf)**: a root process attaches → freezes threads → makes im.elf `dlopen` a tmpfs `.so` and patches UI functions → detaches | **None** (tmpfs `.so` + ptrace) | **None** (recovers on reboot) | None | Reboot/unpatch | Kernel ptrace API support needs confirmation [?], proven on a real a6400 (E0205: im.elf 174 threads freeze/patch/resume) | **★ RAM-only #1**. The right answer for development and runtime application |
| (a-restart) | **LD_PRELOAD + im.elf restart**: kill im.elf and relaunch with `LD_PRELOAD=/android/a5k/our.so` | None (env + tmpfs) | **High→medium** (im.elf = host of engine glue/Rigel/SDCom; if restart fails: black screen · USB not enumerated = `RECOVERY_MAP` e3a type) | **Dangerous**: while im.elf is dead the USB gadget vanishes → cannot set the flag at that moment | Reboot | Unverified, risky | Not recommended (cuts the engine host) |
| (dmode-preload) | **`/setting/mode/dmode` LD_PRELOAD hook**: stock bootin.elf looks at dmode and sets LD_PRELOAD on im.elf | **None** (/setting only, low tier) | Low | None (/setting retained) | Delete dmode | Under verification in §6 | Persistence candidate (but the preload path is hardcoded to `/usr` — §6) |
| (preload-usr) | **Replace `/usr/tool/LeakTracer.so` with our `.so` + dmode=lt** | **`/usr` flash** | **High (real brick tier)** | If `/usr` is corrupted im.elf cannot run = USB recovery lost | Restore `/usr` (flash) | Forbidden | **Design only** (forbidden until standalone) |
| (ldso-preload) | **Add our `.so` to `/etc/ld.so.preload`** (a6400 method) | **rootfs flash** (a5000 `/etc` = ro ext2, not writable in the first place [V]) | High | If rootfs is corrupted recovery is lost | Restore rootfs (flash) | `/etc` ro confirmed [V] | **Not applicable to the a5000** (§6) |
| (thread-entry) | **Replace the UI thread entry**: after entering via (b), hook the Appframework thread/view draw functions | None (follow-up to injection) | None | None | Unpatch | Bundled with (b) | The **"what to hook"** step of (b) — §5 |

**Conclusion**: only **(b) ptrace injection** is RAM-only · brick 0 · reversible · recovery-safe. LD_PRELOAD presupposes an "im.elf restart", which
cuts the engine host and is dangerous. All persistent preloads are flash (the only exception is the low-tier /setting one, with the hardcoded-path constraint — §6).

### 3.1 ptrace injection recipe (design)
1. Deploy tmpfs `/android/a5k/a5kui_hook.so` (glibc, `-march=armv7-a -mthumb -mfpu=vfpv3-d16`) via the backdoor root.
2. The root loader does `PTRACE_ATTACH im.elf` → confirms all threads are stopped (`/proc/147/task/*` are traced) → saves registers.
3. Sets PC to the address of `__libc_dlopen_mode` (or `dlopen`) inside im.elf to make it load `our.so` (ivica's method), and restores after return.
4. The `our.so` constructor resolves the `requestModelExecute`/`UX_MAIN_WINDOW` symbols via the **process symbol table / mapping base + offset**,
   installs the stock-UI suppression hooks (§5), then starts our UI thread → `PTRACE_DETACH`.
5. Crash safety (CLAUDE.md §1): our thread restores hooks and releases buffers in the SIG handler; the loader detaches immediately on attach failure/timeout.

> **Caution vs. the a6400**: the a6400 even patches kernel text slots (E0205, `.ko` for UVC), but our UI goal needs only **userland function hooking**
> (ivica's touch mode is also a **userland ptrace patch** of `InputService::setTpEventSw`/`PAS_MenuSelectMode::setTouchable`).
> Kernel patching is out of scope (brick tier).

---

## 4. Suppressing the stock UI (question 4) — runtime, RAM-only

Goal: stop appFw/viewUnified's **foreground drawing and input ownership** while keeping the engine · Rigel · SDCom server · object agents **alive as is**
(cannot kill since it is a mixed process — §1.2). Our `.so` entered via (b) hooks one of the following:

1. **Suppress view draw**: intercept the Appframework thread's view-render entry (ViewBase/viewManagerIf per-frame draw) or the `UX_MAIN_WINDOW`
   post point to make **stock OSD drawing a no-op**, and post our back buffer to the same main surface. → recovers the constant 11% CPU.
2. **Intercept input**: divert events to our UI in front of the stock view's key handlers (ScalarView EventHandler family). (Or read event0 in parallel.)
3. **Share only the models**: engine control is not suppressed — our UI drives it with `requestModelExecute` as is.

Key point: **being in-process, there is no app-mode/live-view occlusion problem.** (The issue in (a) where the YUV live view was
hidden by the opaque SF `DI_ANDROID_APP` window (`TRACKB_RUNTIME.md` §4.2) is specific to the external path.) In-process we draw on the same `UX_MAIN_WINDOW` as stock, so OSD compositing over the live-view
plane is natural.

> The "complete non-load" possible only via flash (not loading IMDB row 102 appFw) = replacing im.elf/`/usr` = brick tier [design only]. Runtime suppression
> recovers most of the CPU, so the priority is low.

---

## 5. Recommended safe (b) design + uicore adapter mapping + a6400 counterpart

### 5.1 Recommended design (brick 0, RAM-only development + low-tier persistence)
```
[Installed APK: dev.oein.a5knative]  (low tier, deletion = full revert; transparent Activity optional)
   boot autorun (§6) → via the backdoor root:
      root loader a5kinject (glibc, outside chroot)
        └─ PTRACE_ATTACH im.elf → dlopen(/android/a5k/a5kui_hook.so) → DETACH
[a5kui_hook.so]  inside im.elf:
   - stock-UI suppression hooks (§4)
   - our UI loop: canvas → in-process post to UX_MAIN_WINDOW
   - engine control: requestModelExecute("model/*", MWF ParamList)   ← no SDCom needed
   - input: intercept stock handlers or event0 in parallel
```
- **SDCom/app mode/launcher all unnecessary.** The live view is naturally exposed through in-process `UX_MAIN_WINDOW` compositing.
- State-changing commands keep the EXP gate. Dangerous actions such as format/DB stay disabled.

### 5.2 uicore adapter mapping (`app/native/uicore/include/uicore/platform.h`)
uicore has zero platform headers. Path (b) replaces the SDCom adapter with a **new in-process adapter**:
| uicore interface | a5000 path (a) adapter | **a5000 path (b) in-process adapter (new)** |
|---|---|---|
| `CameraControl` | SDCom (`connect 0x1540432`→`sendSync`) | Direct **`requestModelExecute("model/CAMERA"/…", ParamList)`** calls; `getSetting/setSetting/shutter/autofocus/zoom`→model mapping |
| `Display` | Rigel `UX_DEBUG_CLIENT` (bionic, app-mode) | **In-process post to Rigel `UX_MAIN_WINDOW`** (ws_hal_* symbols resolved within the process) |
| `Input` | event0 + ABT notification (launcher) | Intercept stock view handlers / event0 in parallel (no ABT needed) |
| `Storage` | SD `ILCEREMO/` | Same (SD) — self-restoring settings cut the Android DB dependence (§7) |
- `CameraControl` keeps the **settings-catalog-id-level** abstraction: a5000 (b) = model mapping, a6400 = per-model mapping. `platform/a5000-inproc/` and
  `platform/a6400/` both implement this interface → **one UI core serves both models**.

### 5.3 a6400 counterpart (question 5) — the same design covers both models
1:1 correspondence with path (b) that ivica00/sony-a6400-research **proved on a real device**:
| Element | a5000 (b) | a6400 (ivica00) |
|---|---|---|
| Injection (RAM) | ptrace attach→dlopen hooking | **ptrace userland patch** (`touch_native_guarded_v1.so` patches `InputService::setTpEventSw`/`PAS_MenuSelectMode::setTouchable`) + the mod linked into libObj RX padding (`menu_touch_full` trampoline) |
| Control API | `requestModelExecute("model/*")` + MWF | In-process calls to libObj/libMWF/viewUnified2 (same-named libraries, only offsets differ) |
| Compositing | Rigel `UX_MAIN_WINDOW` (grm_gles/dmpgles2) | Common grm_gles/dmpgles2 path (no Rigel strings → main window directly) |
| Persistence | §6 (APK autorun / dmode) | **`/etc/ld.so.preload` (nflasha10, writable config partition) → registers 2 `/setting/*.so`** |
| Backdoor | OM telnet/`nativeExec` | USB Debugger v2 (`/tmp_bt`→`/setting`) |
- **Design commonality**: both are "root backdoor → inject `.so` into im.elf (ptrace) → hook libObj/MWF/viewUnified in-process → persistence is a
  low-tier config-partition `.so` + a boot launcher". The **one difference** is that the a5000's `/etc` is ro, so there is no ld.so.preload slot (§6).

---

## 6. Persistence / autostart (production) — lowest brick tier, reversible, recovery invariant preserved

> Production needs our UI up on every power-on, so **some disk write** is required. Principle: **only the config/setting tier (low),
> rootfs/usr/system/kernel forbidden (brick tier)**, fully revertible by delete/restore, **updater reachability (recovery invariant) never changes** (`RECOVERY_MAP.md`).

### 6.1 OpenMemories-Tweak does not persist telnetd [S]
`tools/OpenMemories-Tweak`: `DeveloperActivity` merely starts it via `Shell.exec("busybox telnetd -l sh")` **while the app is running**, and there is
**no** boot-autorun persistent record (corrects the coordinator's assumption). That is, the a5000 has no "boot telnetd" planted by OM, and persistence is for us to design.

### 6.2 a5000 partition write tiers [V] (emulator /proc/mounts)
```
/ (dnflasha7 ext2)   ro      ← includes /etc, not writable (touch /etc/x → Read-only FS) [V]
/usr (dnflasha15 ext2) ro    ← /usr/tool/LeakTracer.so exists but ro [V]
/setting (nflasha2 vfat) rw  ← Backup.bin, mode/, updater/, appfw_infra/ … writable · persistent [V]
/tmp (nflasha10 vfat) rw     ← but treated as NAND-write-forbidden by CLAUDE.md policy
```
→ **The a5000 has no writable `/etc/ld.so.preload`** (the a6400 has one on its nflasha10 config). Low-tier persistence candidates are `/setting` and `/data` (Android apps).

### 6.3 The stock LD_PRELOAD hook — `/setting/mode/dmode` + bootin.elf [S][V]
String analysis of `bin/bootin.elf` (the boot stage that forks im.elf, interp `/lib/ld-linux.so.3`):
- Usage `bootin.elf {file=<mode_file>} {dmode=…}`, **default mode_file = `/setting/mode/dmode`**.
- If dmode has the LeakTracer flag, before forking im.elf it sets **`LD_PRELOAD=/usr/tool/LeakTracer.so` + `LT_CHECK_PROCESS=1`**
  (normally it **clears the env** of `LD_PRELOAD/MALLOC_OPTIONS/LT_CHECK_PROCESS`).
- `change_mode.sh 7` → writes `3L` to dmode. The gdb modes (`a`/`b`) use `gdbserver`/`gdb --args im.elf`.
- **Meaning**: stock itself **executes, on every boot, a mechanism that LD_PRELOADs an arbitrary `.so` into im.elf via a single /setting file**.
  However, the **preload path is hardcoded to `/usr/tool/LeakTracer.so`** → it cannot point directly at our `.so`.
- **Emulator verification complete [V]**: wrote `/setting/mode/dmode=3L` · sync → `system_reset` (same NAND) → **after reboot the new im.elf
  (pid 183)'s `/proc/183/maps` has `/usr/tool/LeakTracer.so` loaded (3 mappings)**, and dmode · the marker also survived. That is, **we directly proved that a single /setting file
  makes bootin.elf LD_PRELOAD a `.so` into im.elf on every boot, and that it is re-applied across reboots** (this is the
  evidence for the "/setting autostart that restarts across reboots" the coordinator requested). **/setting persistence itself is also confirmed** (marker re-read from NAND matched).

### 6.4 Persistence option ranking
| Option | Write location (tier) | Reversibility | Recovery invariant | Assessment |
|---|---|---|---|---|
| **A. Installed APK + boot autorun → ptrace injection** | `/data` (Android, low tier) + runtime ptrace (RAM) | App deletion = full revert | Unchanged (/usr·/system·/etc·NAND·Backup untouched) | **★Recommended**. 0 writes to the flash UI area, deletion returns to stock |
| B. `/setting/mode/dmode=gdb` + a boot root agent injects via gdb | `/setting` (low) | Delete dmode | Unchanged | Reuses the stock hook, but im.elf boots modified waiting for gdb + needs something to launch the agent |
| C. Replace `/usr/tool/LeakTracer.so` with our `.so` + dmode=lt | **`/usr` flash (brick tier)** | Restore /usr (flash) | **Dangerous** (/usr corruption = recovery lost) | **Design only**, forbidden before standalone |
| D. Create rootfs `/etc/ld.so.preload` (a6400 style) | **rootfs flash (brick tier)** + /etc is ro in the first place | Restore rootfs | Dangerous | Not applicable to the a5000 |

**A's "boot autorun" needs confirmation [?]**: whether an installed PMCA/Android app auto-starts at boot on the a5000 (Scalar autorun or
`BOOT_COMPLETED`) is unverified. If not, (i) the user runs the app once (the app injects) or (ii) combine with B (dmode). **Either is low-tier · reversible.**

### 6.5 Recovery-invariant check (for recommended option A, `RECOVERY_MAP.md`)
- `nflasha1` (updater core) · `nflasha2` (/setting + Backup.bin) **untouched**. `/usr`/`/system`/rootfs/kernel **untouched**.
- "Ability to set the flag" preserved: the stock USB `SWITCH_MODE`/root shell path **as is** → the updater is always reachable.
- Removal path: delete the app (+ delete dmode if it was used) = **completely stock**.

---

## 7. Boot time ≤ stock — acceptance criterion (user requirement)

> **Acceptance criterion (ACCEPTANCE)**: the injected UI's **cold boot → shoot-ready OSD guest time must be at or below stock**. Measurement =
> emulator A/B (unmodified stock vs. injected), guest time only (`BOOT_TIME.md` §1: wall clock is exaggerated ~2× by host load → snsc/klog
> timestamps · `-icount shift=0`). A/B metrics: T_osd (first OSD), T_shoot (full OSD), BOOT_CMP, CamReady.

### 7.1 Stock critical path (guest seconds, `BOOT_TIME.md`)
```
S1 loader 1.6 → A kernel 0.30 → B init 0.34 → C im.elf infra 0.46 → D engine init + Android DB restore wait 2.46 → E UI first composite 0.37 → F live-view YC 4.67[?]
T_osd≈3.6(stage-2)/5.2(total),  T_shoot≈8.7/10.3.  Dominant segments D+F=7.1s(82%)=av-cam engine (preserved).
```
E (UI first composite, appFw/viewUnified) is 0.37s + **constant 11% CPU when idle**. D's OSD (3.6s) is held up waiting for the **Android settings-DB restore (BOOT_CMP)**.

### 7.2 Injection hook firing time & added cost
- The (b) ptrace injection hook fires **after im.elf starts (B/C phase or just after)**. It **does not serialize in front of the engine/first-frame critical path
  (D+F=av-cam)** — av-cam proceeds independently on CPU0-2 as a liro kernel task, and our ptrace loader is on the backdoor side (parallel).
- Added cost: ptrace attach/dlopen/symbol resolution/hook installation = **a few to tens of ms** (one-time). The drawing cost up to our UI's first frame is designed as a
  **lighter UI** than the stock viewUnified first composite (E 0.37s) (Track A spec, RSS≤6MB) → ≤ E.

### 7.3 Stock UI work we skip (= net gain)
1. **Suppressing the full appFw/viewUnified init + constant 11% OSD redraw** (§4) → replaces the UI-layer cost (lighter).
2. **Bypass the Android settings-DB restore wait**: our UI **self-restores the last settings** from SD `ILCEREMO/` (`NATIVE_PORT_PLAN` §3,
   `BOOT_TIME` §4-2) → removes D's Android wait (~1.7s[?]) from the **first-frame critical path**. (Simply not starting Android would stall the engine's BOOT_CMP (ic1/2/4), so
   **the DB-restore replacement is a prerequisite** — `BOOT_TIME` §3.)
3. Defer non-essential services (Wi-Fi/NFC/HDMI/audio) — deferral, not removal → less CPU/RAM contention in the cold phase (parity maintained).

### 7.4 Net boot-time target & trade-offs
- **Runtime (RAM-only) injection**: since injection happens **after** im.elf starts, we suppress after some of appFw init has already progressed → the UI-layer
  net gain is concentrated in "constant 11% + live-view OSD redraw". Achieving **stock parity (≤3.6s)** for T_osd is the realistic first goal.
- **Faster = earlier entry via a persistent hook**: entering at **the im.elf load point (C phase)** via dmode/preload would intercept the full appFw
  init **before it even starts**, leaving room to be **net-faster** (reclaiming 0.37s + the DB wait). But this is the §6-C (flash) or §6-B (dmode)
  path → the low tier is B (dmode); the big gain is C (flash = design only).
- **Biggest lever = snapshot/WBI·HOT boot** (`BOOT_TIME` §4-1, ~1~2s): snapshotting the state with our injected UI already up → processing identity is guaranteed
  by definition of the snapshot. **Flash (design only)**, standalone stage.
- **How to judge acceptance**: in A/B, (a) identical snsc engine event sequence (proves processing is unchanged), (b) our T_osd ≤ stock T_osd,
  (c) T_shoot (shoot-ready) ≤ stock. If RAM-only misses (b), use the earlier entry of §6-B (dmode); if still insufficient, use the snapshot.

---

## 8. Emulator PoC plan (question: demonstrate minimal in-process hooking)

M0-inproc (fresh NAND clone per stage, guest-time A/B):
1. **ptrace availability**: the root loader does `PTRACE_ATTACH`→`PTRACE_PEEKTEXT`→`DETACH` on im.elf. Confirm threads survive.
2. **dlopen injection**: load a tmpfs `.so` via `__libc_dlopen_mode` inside im.elf, confirm the constructor log. (Port ivica's E0205 recipe.)
3. **In-process Rigel rectangle**: the injected `.so` posts one rectangle via the `UX_MAIN_WINDOW` path — **without app mode**, over the Diadem screen.
   (Record the screen-dump path.)
4. **model call**: read one setting with `requestModelExecute("model/CAMERA", …)` → confirm the value matches SDCom getparams.
5. **Stock UI suppression**: after hooking Appframework draw, A/B the 11% CPU reduction (`psnap`).
6. **Boot A/B**: injected T_osd/T_shoot ≤ stock, identical snsc engine sequence (§7 judging method).
7. **Persistence**: one successful re-injection after reboot via §6-A (app autorun) or §6-B (dmode).

---

## 9. Emulator observation record (this session)
- Binary `re-inproc/qemu-inproc` (= shared `qemu-system-arm-sgc1m`), pristine NAND clone `re-inproc/run1/t.nand`, ports 46650–46651.
- **im.elf = pid 147, glibc `/lib/ld-2.11.2.so`** [V]. libObj/libMWF/libmintx/viewUnified2/8/libScalarDaemon/libsdcom loaded in one address space [V].
- mounts: `/` · `/usr` (ext2) **ro**, `/etc` **ro** (writes refused), `/setting` · `/tmp` (vfat) **rw** [V]. `/etc/ld.so.preload` **absent** [V].
- `/usr/tool/LeakTracer.so` (31128B) exists (bootin's hardcoded LD_PRELOAD target) [V]. gdbserver is not on PATH (bootin launches it in debug mode).
- `/setting` persistence: wrote marker `inproc_marker` → **re-read from the NAND backing file matched** [V] → persistence across reboot confirmed.
- After writing `/setting/mode/dmode=3L` (leaktracer) and `system_reset` → **after reboot the new im.elf (pid 183) `/proc/183/maps` shows
  `/usr/tool/LeakTracer.so` loaded (3 mappings)** [V]. dmode=3L · marker survived → demonstrated that **a /setting-tier file LD_PRELOADs a `.so` into im.elf on every boot
  and is re-applied across reboots** (persistent autostart vector confirmed).

### 9.1 Unconfirmed [?]
- The exact ParamList schema of each `requestModelExecute` model — confirm via decompilation + emulator calls.
- (Resolved [V] §11) ptrace→`__libc_dlopen_mode` injection succeeds on the a5000 kernel/im.elf — emulator demonstrated (handle non-NULL, inj.so 4 mappings, in-process drawing, reboot revert).
- Whether an in-process `UX_MAIN_WINDOW` post can use external symbols (ws_hal_*/rgl*) as is within the process (libObj uses these
  internally — need to confirm whether the symbols are exported · the calling convention).
- Whether an installed Android app can auto-start at boot (§6-A).
- (Resolved [V]) The `/setting/mode/dmode` LD_PRELOAD takes effect on im.elf after reboot — proven in §6.3/§9. What remains is **specifying an arbitrary `.so` path**
  (currently hardcoded to `/usr/tool` → to use our `.so` needs §6-C (flash) or a §6-A/B combination).
- Real measurement of the boot A/B acceptance criterion (§7).

---

## 10. PoC: in-process OSD drawing — **pixel path demonstrated end-to-end** [V] (2026-11-15)

> Goal (the core of the coordinator's M0-inproc §8.3): prove on the emulator that "our code draws a known rectangle on the OSD layer and it **actually reaches the screen**".
> This session **fully confirms the pixel path (question 1)**, and injection was demonstrated first with in-guest
> userspace, per the **poke-first** principle (the ptrace/dlopen chain is the next step). All **RAM-only** (0 flash · NAND writes). Emulator only.
> Binary: new NAND COW clone, frozen qemu `qemu-system-arm` (HEAD f2d9c2d), `A5K_SHELL` (UART2) + HMP monitor, `-display none`.

### 10.1 OSD buffer semantics — confirmed live from real-hardware registers [V]
The scanout of the stock shooting-screen OSD layer = **AIF ch53** (panel OSD, `RE_DISPLAY_SCANOUT.md` §2). Values read via the monitor during live view:

| Register | Value | Meaning |
|---|---|---|
| `0xF3441320` (ch53 +0x20) | `0x8f758000` ↔ `0x8f7ee000` | **OSD framebuffer base — double buffer** (flips between two reads). The two buffers are **back-to-back** (0x96000 B each; 0x8f7ee000−0x8f758000=0x96000) |
| `0xF3441324` (ch53 +0x24) | `0x500` | bytes/line = **stride 1280** (640px×2B) |
| `0xF344132C` (ch53 +0x2C) | `0x1df` | lines−1 = **480 lines** |
| `0xF3441348` (ch53 +0x48) | `0x500` | signed pitch 1280 (positive = no flip) |
| `0xF3440144` (0x144) | `0x01000233` | bit0=YUV on, **bit1=OSD on** both ON |
| `0xF3440404` (0x404) | `0x0` | **16bpp** (bit0=0 → 2 B/px) = **RGBA4444** |
| `0xF344014C`/`0x150` | `0x260026`/`0x2060206` | OSD active window (38,38)–(518,518) [the emulator model draws the panel OSD 1:1 and does not apply it] |

**RGBA4444 byte order** (confirmed from the emulator `cxd90014_vph.c` `vph_compose` + measured decoding): in the 16-bit LE word `v`,
`R=v[15:12], G=v[11:8], B=v[7:4], A=v[3:0]`, each nibble ×17. Memory bytes: **byte0=(B<<4)|A, byte1=(R<<4)|G**.
Alpha is straight-over compositing `out=(c·a+dst·(255−a))/255`, nibble 0xF = fully opaque.
→ opaque red = `0xF00F`, opaque green = `0x0F0F`.

**No commit/flush needed** [V]: on every vsync (60Hz, IRQ 101/102) the VPH **re-DMAs** the buffer from the AIF ch53 base.
Without calling Rigel/VDF's `vdf_if_port_send_update` or an OSD update message, **writing directly to the buffer memory shows on the next frame**.
However, the stock UI keeps overwriting the same buffer by constant redraw (the 11% CPU in §4), so sustained display presupposes the §4 stock-draw suppression (below it is demonstrated with continuous refill under the race).

### 10.2 Injection (poke) — in-guest userspace `/dev/mem` write [V]
`emulator/tools/osdpoke.c` (new): freestanding ARM (no libc · raw EABI syscalls, runs directly on the stock glibc userland).
`open("/dev/mem")` → `mmap2` (both buffers contiguous 0x12c000 B, pgoff `0x8f758`) → continuously fills a rectangle (x120 y80 w200 h120) in both buffers in
RGBA4444 (~9s, red/green blink). Uploaded to tmpfs `/android/a5k/` with `a5kshell push` and run in the background.
→ **This is the same pixel path as exactly what the injected `.so` will do** (write directly to the OSD buffer mapped within the process).
More faithful than a QEMU monitor poke (HMP has no physical-memory write command) — the real software path (userspace→/dev/mem→physical RAM→AIF DMA).

### 10.3 Verification results [V] (screen dump `screendump … vph 0`, 640×480 PPM, rectangle region x120–320 y80–200 = 24000px)
- **before**: all 24000px of the rectangle region are black (0,0,0) — the stock shooting screen (NO CARD/RAW+J/exposure scale/ISO AUTO).
- **after (running)**: 24000px **100% solid color**. Red frame center=(255,0,0), green frame center=(0,255,0).
  `0xF00F`→exactly (255,0,0), `0x0F0F`→exactly (0,255,0) — **byte order · alpha compositing formula matched by measurement**.
  Both phases of the blink were captured (14 red frames · 10 green frames) → the screen **tracks our live data** (not a fixed artifact).
- **Outside the rectangle**: before↔after difference **0/31560 px** → the stock OSD (icons/text, 1829 non-black px) **completely unchanged**.
  That is, our write is **local and additive**, coexisting with the stock UI (0 functional loss). After the run ends the stock OSD reclaims the region (RAM-only · reversible).

### 10.4 Injection-chain reach & safety
- **Pixel path (question 1)**: ✅ Fully confirmed. OSD buffer address · stride · bpp · RGBA4444 byte order · alpha · no commit needed · double buffer, all [V].
- **Injection (question 2)**: poke stage ✅ = **in-guest userspace /dev/mem direct write** (equivalent to the injected `.so`'s action). ⬜ The **ptrace attach→load `.so` into
  im.elf via `__libc_dlopen_mode`** chain is not started (next step) — §3.1 recipe, proven on a real a6400.
- **Recovery/boot safety (question 3)**: ✅ Write targets are only **tmpfs `/android/a5k/` (vanishes on power-off) + `/dev/mem` (RAM)**. **Flash/NAND/`/setting`/`/usr`/`/etc` untouched** →
  updater-reachability invariant preserved, brick 0, full revert on reboot. Injection runs **after boot completes (shooting screen up)** → does not interfere with the boot critical path (boot A/B is a separate milestone in §7/§8).

### 10.5 Next concrete steps
1. **Demonstrate the ptrace/dlopen chain** (§8.1–8.2): the root loader `PTRACE_ATTACH`es im.elf → freezes threads → loads a tmpfs `.so` via `__libc_dlopen_mode` → constructor log.
   That `.so` maps the ch53 base within the process (or resolves the Rigel main-window buffer symbol) and draws the same rectangle **in the im.elf address space**.
2. **Stock draw suppression** (§4): hook Appframework view draw/`UX_MAIN_WINDOW` post → sustained display + 11% CPU reclaim A/B.
3. **model call** (§8.4): read one setting via `requestModelExecute("model/CAMERA", …)` ↔ cross-validate with SDCom getparams.

### 10.6 Deliverables
- `emulator/tools/osdpoke.c` — reproduction PoC (build/run recipe in the file header). (emulator repository)
- Screenshot evidence: before (black region) · green rectangle frame — session scratch (not committed to the repository).

---

## 11. PoC 2: in-process `.so` injection — **ptrace→dlopen→drawing inside im.elf demonstrated** [V] (2026-11-16)

> With the pixel path and external poke confirmed in §10, this time is the **core of route (b)**: have our `.so` loaded **into the running im.elf address space**
> via ptrace and draw the same rectangle **from inside im.elf** (= the osdpoke result, but now inside the im.elf process). Common path with the a6400.
> All RAM-only. Emulator only (frozen qemu, new NAND COW clone, `A5K_SHELL`+HMP, `-display none`).

### 11.1 Injection chain (measured) [V]
`emulator/tools/a5kinject.c` (not freestanding — an **a5k-cross glibc static** ARM loader) + `emulator/tools/inj_so.c` (glibc ARM `.so`).
1. **Confirm the dlopen address**: guest rootfs libc (`/lib/libc-2.11.2.so`) `readelf -s` → `__libc_dlopen_mode` st_value `0x000c37cd`
   (**LSB=1 = Thumb**; code offset `0xc37cc`), FUNC/GLIBC_PRIVATE. First LOAD (vaddr 0) → remote address = **libc text base + 0xc37cc** [S].
   The libc base **differs on each boot** (observed: 0x4253000 / 0x4230000) → the loader **resolves it live** from `/proc/<pid>/maps`.
2. **attach/hijack**: `PTRACE_ATTACH` (no Yama ptrace_scope, root) → `wait` for stop → save `PTRACE_GETREGS` (ARM 18 words: r0–15 · cpsr · orig_r0) →
   `POKETEXT` the `.so` path string onto the remote stack → set registers `{r0=path, r1=RTLD_NOW(2), sp=aligned scratch, lr=0, pc=0xc37cc(Thumb), cpsr|=T(0x20)}` →
   `SETREGS`→`CONT`.
3. **Catching the return**: the call returns with `lr=0`→ an **intentional SIGSEGV** at `pc=0` → the loader's `wait` catches it. `GETREGS` r0 = dlopen handle.
   **Restore the original registers** (`SETREGS`)→`DETACH` → im.elf resumes in its pre-hijack state.
4. **Engine non-blocking**: the `.so` constructor **only starts a worker thread with `pthread_create` and returns immediately** → the hijacked im.elf thread exits dlopen right away, not blocking the engine.
   The worker mmaps `/dev/mem` and draws the rectangle into the OSD double buffer.

Observed (measured): `a5kinject: returned, stopsig=11 pc=0x0 handle=0x268e48` → **handle non-NULL = dlopen succeeded**, SIGSEGV-return as designed, clean detach.

### 11.2 Evidence of execution inside im.elf [V]
- **In-process log**: `/android/a5k/inj.log` written by the `.so` constructor/worker inside im.elf = `ctor in im.elf, spawning worker` →
  `worker mapped, drawing` → `worker done`.
- **Mapping evidence**: `/proc/<impid>/maps` shows `/android/a5k/inj2.so` with **4 mappings (r-xp text / ---p gap / r--p rodata / rw-p data)** → our `.so` is loaded in the im.elf address space.
- **Screen evidence** (`screendump vph 0`): the rectangle region (x340–520, y300–410 = 19800px) is **100% blue** (center=(0,0,255)) — `0x00FF`→exactly (0,0,255) (re-confirms the §10.1 byte order).
  The stock UI (shooting/gallery view thumbnails · icons) **keeps rendering normally**, and our rectangle is **composited** over it (coexistence · 0 functional loss). The **same result as osdpoke (external process) reproduced from inside im.elf**.
- **Engine health**: im.elf pid alive · uptime continuous (81s→138s, no oops/reboot). Oops (`liro-kliro_113`) · crash **did not occur**.

### 11.3 Recovery invariant — power-reboot cross-check [V]
After `system_reset` (cold) → reboot: `/android/a5k` gone (tmpfs), the new im.elf (pid 147) `maps` has **0 mappings of inj2.so**,
the stock shooting screen **restored identically** (nonblack 16599px = matches before injection, rectangle 0). → **The entire injection is RAM-only (tmpfs `/android/a5k` + `/dev/mem` + dlopen mappings),
flash/NAND/`/setting`/`/usr`/`/etc` untouched, full revert on reboot**. Updater-reachability invariant preserved, brick 0.

### 11.4 Injection-chain reach (updated)
- Pixel path (question 1): ✅ (§10). **Injection (question 2): ✅ ptrace→`__libc_dlopen_mode`→`.so` drawing inside im.elf fully demonstrated** (this session). External poke and internal dlopen both [V].
- Safety (question 3): ✅ RAM-only · reboot revert · engine non-blocking · recovery invariant preserved (including the reboot cross-check).
- a6400 counterpart (§5.3): same shape (ptrace userland injection + libObj/MWF/viewUnified in-process) — only the live libc-base resolution · Thumb dlopen differ per model on the a5000.

### 11.5 Unconfirmed / caveats [?]
- **OSD reconstruction after warm-resume**: one observation where, after idle 5-minute power saving (factor 8 warm off), the OSD layer (0x144) re-activation was delayed on `system_wakeup` — unrelated to injection (stock warm-resume path, `RE_WARM_RESUME` area). Needs re-confirmation.
- The hijack target is **1 main thread** (if it is in a blocking syscall at that moment, there is a subtle risk in the restart semantics after restore) — harmless in this observation. A production loader should pick a safe thread and detach on timeout (§3.1-5).
- Next: **stock draw suppression** (§4, the worker hooks `UX_MAIN_WINDOW`/viewUnified draw → sustained display + 11% CPU reclaim), and real measurement of `requestModelExecute` internal calls (§2).

### 11.6 Deliverables
- `emulator/tools/a5kinject.c` — ptrace `.so` injection loader (build/run · dlopen offset derivation recipe in the file header). (emulator repository)
- `emulator/tools/inj_so.c` — payload `.so` that draws inside im.elf. (emulator repository)
- Screenshot evidence (blue rectangle composited over the stock UI · clean restore after reboot) — session scratch (not committed to the repository).

---

## 12. Stock draw suppression + CPU reclaim — **in-process hook demonstrated + A/B measurement** [V] (2026-11-16)

> The goal of §4: suppress the stock draw inside the injected worker so that (1) our OSD **persists** across frames and (2) the constant CPU of viewUnified/appFw is
> **reclaimed**. RAM-only. Emulator only (frozen qemu, new NAND clone, `A5K_SHELL`+HMP, `-display none`, standalone run).
> Result: **CPU reclaim · sustained display fully proven (exceeding the goal)**, but **runtime reversibility is conditional** (§12.4 below) — reported honestly.

### 12.1 Hook point confirmed (question 1) [S]
The **only confluence point** where the stock OSD reaches the screen (VPH) = libObj `vdf_if_port_send_update` (RE_DISPLAY_SCANOUT §5):
- From the `re/ida/libObj.so.c` decompile, **`sub_5DC3D4(const void* rec, int n)`** is confirmed (matches the error string in the function
  `"DMPNative_Error vdf_if_port_send_update(update_osd_record*, int)"`). libObj vaddr **0x5DC3D4**, **Thumb** (all libObj FUNC LSB=1).
- Body: `osal_wai_sem_tmo(…,-1)` (semaphore wait) → acquire message buffer → `type=5` · OSD record memcpy · count → `send` (sub_5DB934) → semaphore release, `return 0`.
  **void-like fire-and-forget** (the caller set_data ignores the return value). The engine/live-view YUV pin is on a **separate path** (VphUpdateYuvCall), so unrelated.
- Runtime address = **libObj r-xp base + 0x5DC3D4** (the base differs on each boot, observed 0x05b15000 → target 0x060f13d4). Resolved live from `/proc/self/maps`.

### 12.2 Implementation (question 2) — in-process code patch, reversible design
`emulator/tools/supp_so.c` (injected into im.elf by a5kinject). The worker:
1. mmaps the OSD double buffer via `/dev/mem` → draws the rectangle (magenta `0xF0FF`→(255,0,255)) **only once** (persistence test: no refill).
2. **Patch**: `mprotect(RW)` the libObj text page → save the target's 2 bytes (`b0 b5`=`PUSH{r4,r5,r7,lr}`) → write **`70 47` (Thumb `BX LR`)** → `__clear_cache` → `mprotect(RX)`.
   → `send_update` returns immediately = stock OSD records are **not sent** to VDF → VPH scanout is **frozen** on the last buffer → our rectangle **persists**.
3. After holding for HOLD (22s), **restore** the original bytes. (Patch/restore are all in im.elf's own memory — flash untouched.)

### 12.3 A/B measurement (question 3) — per-thread CPU of im.elf (`/proc/147/task/*/stat`, guest uptime basis, HZ=100)
| State | THREAD_INFRA0 | Appframework | grm_dn_vdf_if | im.elf total |
|---|---:|---:|---:|---:|
| **baseline (stock UI active)** | **22.0%** | **19.4%** | 1.1% | **~42.8%** |
| **suppressed (send_update no-op, patch LIVE)** | **<0.3%** | **<0.3%** | — | **~0.5%** |
| reboot (clean restore) | 27.7% | 25.0% | 1.1% | ~54% |

→ **Both stock UI axes (appFw redraw + INFRA0 compositing) converge to ~0**. Cutting the flip made **double-buffer backpressure** block the entire compose→composite→flip
pipeline → **~42% reclaimed** (far exceeding §3.1's ~11% target; reclaims not only appFw but also the INFRA0 compositing **serialized** with it).
(Absolute % varies per run with host load — the invariant is "two UI threads 20%+ → <0.3%".) Persistence: the magenta rectangle, **drawn once with no refill**, held 100% on both frames for 10s+ (scanout base 0x8f7ee000 fixed), and the stock OSD (shooting screen) **stalls on that frame** while our rectangle is composited over it.

### 12.4 Safety/no-regression (question 4) — honest report
- **Engine · live view · input undamaged** [V]: during suppression VM running, **no oops**, SYSV frame counter advancing (0x28dc→0x28fb), 0x144 bit0 (YUV)=1 maintained, I-InputRepeat alive. Suppression is **limited to the UI render path**.
- **Full revert on cold reboot** [V]: after `system_reset`, magenta 0%, the stock shooting screen restored, libObj bytes reloaded from flash, both UI threads normal. **RAM-only · flash untouched**.
- ⚠️ **Runtime reversibility is conditional (key limitation)**: even after restoring the original bytes and injecting keys, the **stock UI does not resume**. Cause = the `send_update` no-op **starves the OSD flip/semaphore handshake** (`osal_wai_sem_tmo`) **mid-frame** → the appFw/INFRA0 compose threads block permanently. Unpatching **cannot retroactively replay the missed flip**. ⇒ This hook is a **FREEZE** (best for CPU · persistence) but at runtime it is **recoverable only by reboot**, not detach-reversible.
  - Complies with the coordinator's rule ("if the state machine is shaken, record it rather than forcing on"): the engine is not unstable, but the **UI render path deadlock** is recorded precisely. Not forced.

### 12.5 Evaluation of the chosen hook & safer alternatives
- **Adopted hook**: `vdf_if_port_send_update` no-op. **Pros**: confirmed address · single function · engine-independent · **complete CPU reclaim + persistence immediately proven**. **Cons**: runtime-irreversible (flip deadlock).
- **detach-reversible production hook (recommended next)**: **gate appFw's redraw trigger upstream** (without cutting the flip handshake, appFw **idles with no work**). Then the flip stops cleanly at a frame boundary and can resume without deadlock. But **appFw.so decompilation is needed** (not currently in `re/ida` — RE is a prerequisite). viewUnified's `PAS_MenuSelectMode::update`/`PAS_MenuListAccessPoint::update` are menu-only, not idle-redraw triggers (not candidates).
- **Reversible · no-CPU-reclaim alternative** (immediately possible): **address-redirect** send_update (keep the handshake + replace the OSD record's target buffer with our buffer) → the pipeline keeps running so it is **detach-reversible** · sustained display, but no CPU reclaim. Trade-off recorded.

### 12.6 Deliverables
- `emulator/tools/supp_so.c` — §4 suppression PoC (patch/measurement/reversibility caveat in the file header). (emulator repository)
- CPU A/B · screenshot (magenta rectangle persisting over the stalled stock OSD) — session scratch (not committed to the repository).

### 12.7 Next steps
1. **RE of the appFw redraw trigger** (obtain the appFw.so decompile) → achieve **detach-reversible + CPU reclaim** via an upstream gate.
2. Real measurement of **§2 `requestModelExecute("model/CAMERA", …)` internal calls** → cross-validate settings read ↔ SDCom getparams (the path by which our UI drives the engine).

---

## 13. In-process camera/engine control (`requestModelExecute` path) — RE + **safe READ demonstrated** [V] (2026-11-16)

> §2 goal: the injected UI reads (and then drives) engine state via **the same in-process path as stock**, showing equivalence with the SDCom path.
> This session: **whole-path RE confirmed + the safest in-process READ succeeded on the (emulated) device** (read engine/view state inside im.elf and confirmed it tracks live).
> Reversible SET (parameter change) is **not forced** because of **two blockers** (§13.4 below); the recipe · safe path are recorded. RAM-only, emulator only.

### 13.1 In-process control API — symbols/addresses/global singletons [S]
Confirmed from the `re/ida/libObj.so.c` · `viewUnified2.so.c` decompiles (all libObj FUNC = Thumb):
| Function | libObj vaddr | Role | Notes |
|---|---|---|---|
| `viewManagerIf::requestModelExecute(name,cmd,ParamList*)` | **0x3948E0** | Model execution (SET/command) | global `dword_EEDDDC` (**AbstractUtilityManager** singleton) → `createRequestModelExecuteEvent(mgr,id,cmd,list)` → event pump |
| `viewManagerIf::getModelInfo(name, numList, &outList, 0, …)` | **0x39485C** | Model parameter **READ** | global `dword_EEDDD8` (**ViewManager** singleton) → `ViewManager::getModelInfo(id, numList, outList)` |
| `viewManagerIf::getCurrentFuncEventMode()` | **0x394924** | Current func/event mode READ | `sub_70A734(dword_EEDDD8)`: virtual-function getMode of the view stack top. **No arguments** |
| `LkmBase::requestModelExecute` / `ViewBase::…` | 0x3864D0 / 0x392912 | View-routed wrappers | Internally `this[2]`→`sub_388D44`→the same singleton path |

**Key point**: requestModelExecute/getModelInfo read the **process-global singletons** (`dword_EEDDDC`/`dword_EEDDD8`) internally → **no live view object (this) needed**. Passing the model name as a string (`"model/CAMERA"` or code name `"@M00B"`) makes `IdGenerator::Get` hash it to an id.

### 13.2 ParamList/IntParam ABI (SET recipe) [S]
Stock SET reference = `CmnViewFocus::requestModelExecuteSetAfAreaModeFlex` (viewUnified2 0x1808E0):
```
v9 = operator new(8); ParamList::ParamList(v9)             // libObj 0x70912E, ParamList=8B
p  = operator new(0x10); sub_EA468(p, intval)             // IntParam ctor (0x10B) + value
ParamList::add(v9, 0x153, p)                              // libObj 0x7095D6: add(id, ParamBase*)
ParamList::add(v9, 0x10E, p2) … (0x443,0x2F4 …)
ViewBase::requestModelExecute(view, "@M00B", 0x16, v9)    // model "@M00B" (AF area), cmd 0x16
ParamList::~ParamList(v9)                                  // libObj 0x7091F8
```
READ reference = `sub_17F798` (viewUnified2): `ParamList pl; getModelInfo("model/CAMERA", numList, &pl, 0, pl[0]); p=sub_EA4B0(&pl, 0x12C); val=sub_EA4A8(p);` → reads an integer from model/CAMERA's param **0x12C** (capture mode).
- Related addresses: ParamList ctor 0x70912E / dtor 0x7091F8 / add 0x7095D6 / clear 0x709066; calls with a nullptr ParamList also exist (`@M0E9`, cmd 0xD04/0xD05).

### 13.3 **In-process READ demonstrated** [V] — `emulator/tools/mdl_so.c`
Injected via a5kinject → the worker resolves the libObj base live → calls `(base+0x394924)|1` (Thumb) = `getCurrentFuncEventMode()`
**inside** im.elf, 20 times at 1-second intervals. A MENU key was injected externally in the middle.

| Interval | Observed funcEventMode | Screen state |
|---|---:|---|
| t0–5 (shooting screen) | **8** | shooting |
| t6–11 (MENU entry) | **23** | menu |
| t12–19 (MENU return) | **8** | shooting |

→ **Our injected code reads the live func/event mode through the stock ViewManager singleton, and the value accurately tracks the real UI/engine state (MENU entry/return)**.
Engine health: VM running, **no oops**, SYSV frame clock advancing (0x9d1→0x9eb), im.elf alive, shooting screen maintained.
No code patch (pure read) → safer than §4, tmpfs only → full revert on reboot (self-evident).

### 13.4 SET + SDCom cross-validation — **blockers & safe path** (not forced)
Reversible parameter SET (requestModelExecute) and SDCom 0x1002 cross-validation are deferred this session because of **two blockers**:
1. **getModelInfo arg3 = a per-model `PrmNumberList`** (the reference's `&byte_9[6]`) — an IDA-local global of viewUnified2, so the **address cannot be confirmed**. A wrong one crashes. (requestModelExecute SET needs only a ParamList so this blocker does not apply, but #2 remains.)
2. **Thread safety**: stock drives these calls **only from the Appframework thread** (assuming the global singletons · event pump are single-threaded). A **READ** (getCurrentFuncEventMode) from a worker thread succeeded while idle, but a **SET** (event-queue mutation) risks a **race** with the appFw pump → possible crash/state corruption.
- **Safe path (recommended)**: run SET **in the Appframework thread context rather than the worker thread** (hook one appFw function and call our ParamList + requestModelExecute from that thread) → framework locks/context are valid. Then cross-validate before/after with SDCom `0x1002` (getparams, adapter param 267 etc.). **No flash/Backup persistent writes** remains in force.

### 13.5 model ↔ SDCom equivalence [S]
- **model path** (in-process): requestModelExecute → AbstractUtilityManager (`dword_EEDDDC`) event → engine object agents (ObjCamera etc.).
- **SDCom path** (external/in-process): ScalarDaemon → the same engine object agents.
- The value getModelInfo reads = **the very state the UI displays**, held by ViewManager (`dword_EEDDD8`) (demonstrated by tracking MENU in §13.3) = the same engine state SDCom 0x1002 returns. ⇒ The two paths **converge on the same engine agents** (cross-validation source for doc §2.5).

### 13.6 Deliverables
- `emulator/tools/mdl_so.c` — in-process engine-state READ PoC (addresses · recipe in the header). (emulator repository)
- `mdl.log` (8→23→8) — session scratch.

### 13.7 Next steps
1. **Hook the appFw thread → requestModelExecute SET** (reversible parameter) → SDCom 0x1002 before/after cross-validation (safe path §13.4).
2. Or **§4 appFw reversible suppression** (upstream trigger gate) / **§3 autostart** (boot re-injection, §6-A/B).

---

## 14. appFw hook points: redraw-gate + appFw-thread callback — **static RE confirmed** [S] (2026-11-16)

> The **two blockers of §12.5 (reversible suppression) · §13.4 (safe SET) both converge on "appFw.so decompilation needed"** (§12.7-1, §13.7-1). This section completes that RE.
> RAM-only · flash untouched · real device not used. Every claim is backed by libObj.so addresses/symbols; guesses are marked `[?]`.

### 14.0 ⭐ Premise correction — appFw.so is not a separate file (statically included in libObj.so) [S][V]
`appFw.so` **does not exist on disk** (full survey of the firmware's 155 `/usr/lib` .so files: **0 hits** for `appFw.so`/`AppConfig.so`/`AdjChkConfig.so`/
the string `Application_System_Init`; im.elf = a 23KB thin loader so not included there). It is merely the **logical module name** in the IMDB stage table (row 102 `file=appFw.so
init=Application_System_Init`) — the actual code is **statically compiled into libObj.so**.
- Evidence: `emulator/docs/RE_UI_BRINGUP.md` L6 — *"all of appFw/grm/gs/uxengine/Rigel/dmpNative/DMP-EGL is statically inside libObj.so"*,
  and its §2 (appFw = `Application_System_Init` @ **libObj 0x7029E8**). libObj `.rodata` has the string `"appFw.so"` (0xB288EC) + `IdSoTable::add(Instance,-2,"appFw.so",nullptr)`.
- ⇒ **We already have the appFw decompile** (`re/ida/libObj.so.c`, 59MB). No need to obtain a separate binary / pull from the device. All addresses below = **libObj.so vaddr, all Thumb** (all libObj FUNC LSB=1, re-confirmed in §12.1).

### 14.1 appFw thread main / event pump (question 1 — appFw-thread callback for safe SET) [S]
**Entry chain** (im.elf `main` a_thread → libObj): `Application_System_Init (0x7029E8)` → `osal_create_thread` (descriptor @0xEE8D68,
field 0x83=appFw `me`) → thread entry **`sub_702978`** (0x702978) → uxengine root window (`sub_4F03C8`) → **AppSystem ctor `sub_7031A8`** (0x7031A8,
gate A semaphore 0x83037A) → **main loop `sub_702E3C`** (0x702E3C) → `sub_70332C`.

**Event pump = `AppSystem::Main` = `sub_702E3C` @ libObj 0x702E3C** (a single-threaded event pump — the very pump §13.4 refers to). Loop skeleton:
```
while (sub_702E1C(a1)==0) {            // termination condition = EVENT_APP_SYSTEM_END
  blog "sleep"; sub_702B54(v4);        // internal pipe poll (blocks, woken by EventManager::push)
  blog "wake";  sub_70A2DA(a1[3]);     // ← exactly once unconditionally every iteration, appFw thread
  // event dequeue/dispatch loop:
  while ((v5=sub_702BE0(a1)))          //   take an Event from the queue
     { sub_704110(a1[4]); sub_702C60(a1, ev); }   // ← sub_702C60 = Event dispatcher (appFw thread)
  // (IsViewModeDiadem && draw gate) → updateWidget → sub_70CD64(a1[2]) [draw, §14.2]
}
```
Related addresses: loop guard `sub_702E1C`=0x702E1C, poll `sub_702B54`=0x702B54, event dequeue `sub_702BE0`=0x702BE0 (→`EventManager::sub_DEA58`),
**event dispatcher `sub_702C60`=0x702C60**, per-iteration processing `sub_70A2DA`=0x70A2DA.

**Recommended hook (safe SET): a `sub_702C60` @ 0x702C60 trampoline** (or per-iteration `sub_70A2DA` @ 0x70A2DA). Both run **only on the appFw thread** →
mutations of the global singletons (`dword_EEDDDC`/`dword_EEDDD8`) are **serialized** with the pump, resolving §13.4 blocker 2 (race).
- Recipe: the worker thread sets a `ParamList` (§13.2 ABI) + `g_pending=1` in shared memory → wakes the pump (inject one arbitrary event via the existing key-injection path, or `EventManager::push`) →
  when the trampoline, running on the appFw thread, sees `g_pending` it executes **`viewManagerIf::requestModelExecute`** (libObj 0x3948E0, §13.1), sets `g_pending=0`, and tail-calls the original function.
- The §13.3 READ (`getCurrentFuncEventMode` 0x394924) succeeded from a worker thread **without code patching**, but a SET mutates the event queue so it **requires this thread context** — this hook satisfies that requirement.

### 14.2 Stock redraw trigger (question 2 — reversible suppression without the §12 deadlock) [S]
**Draw chain** (all appFw thread, libObj): pump `sub_702E3C` draw block → **`sub_70CD64`** (0x70CD64) → **`sub_4EFADE`** (0x4EFADE, dirty-gated frame post)
→ `sub_66D442` (0x66D442, dirty test) → (if dirty) eglSwapBuffers path → begin_swap → … → `vdf_if_port_send_update` (§12's `sub_5DC3D4`).

`sub_70CD64` (= ScalarAppfwIF draw) body:
```
updateFrame   : while(sub_505920(gfx)) sub_50641E(gfx)
notifyDraw    : sub_5063D0(gfx)
drawFramebuffer: sub_704C0C(GraphicsEngine)      // ux gfxeng GL draw
                 sub_4EFADE(a1[4])               // ← Rigel WindowClient post (frame enqueue)
```
`sub_4EFADE` body (0x4EFADE): `if (sub_66D442(dirtyMgr)!=0) { compute dirty-rect → sub_4EEF3C → sub_53229C→sub_5323B4→sub_53217C (post/swap) }
**else { sub_53233C(); }**` — **if not dirty, stock itself skips the enqueue** (the normal path for an idle frame). `sub_66D442` = `*(u8*)sub_66D39E(a1)` = dirty count (num_of_dirty).

**Gate points (recommended order):**
1. **`sub_70CD64` @ 0x70CD64 → no-op** (`BX LR` = `70 47`). The pump loop · event dispatch · state machine **all keep running**; only GL draw + post are skipped.
   **Maximum CPU reclaim** (both the appFw draw and the Rigel WS compose serialized with it go idle — §3 the WS composes only when a client is dirty, no periodic refresh).
2. **`sub_66D442` @ 0x66D442 → `return 0`** (`00 20 70 47` = `movs r0,#0; bx lr`). **Highest fidelity**: makes `sub_4EFADE` always take stock's
   `sub_53233C()` (= idle "nothing to draw") else-branch — exactly the path stock itself takes every idle frame. The GL draw (sub_704C0C) remains so CPU reclaim is less than (1).
3. `sub_4EFADE` @ 0x4EFADE → no-op (remove only the post, intermediate).

**Why this avoids the §12 deadlock:** §12 made `vdf_if_port_send_update` (sub_5DC3D4) a no-op — **downstream of begin_swap** (UpdateManager mutex + InternalCmd semaphore already acquired,
waiting on MSGID_PIN_SEND_COMP), so the completion message never arrives → lock held forever → the 2nd eglSwapBuffers blocks forever (GATE C, "No timeout exists"). Unpatching also **cannot replay the missed flip retroactively** → recoverable only by reboot.
This upstream gate **never calls eglSwapBuffers/begin_swap** in suppressed frames → UpdateManager mutex=free, pending slot=empty, vdf_if semaphores (EEF15C etc.)=at rest. The pipeline **stops at the last completed frame boundary** →
on unpatch the next iteration resumes normally with a dirty redraw (no retroactive replay needed) = **detach-reversible**. (The substance of the "upstream gate" recommendation in §12.5.)

### 14.3 Per-hook recipes (for the follow-up code agent)
Common: libObj load base = the start address of the `libObj.so` **r-xp** mapping in `/proc/self/maps` (differs on each boot, observed 0x05b15000 in §12) + vaddr. **Calls** are Thumb so `|1` on the function pointer.
Text patching is `mprotect(page,RW)` → write bytes → `__clear_cache` → `mprotect(page,RX)` (same verified procedure as §12.2). All in im.elf's own memory = **flash untouched · RAM-only · full revert on reboot**.

| # | Purpose | Point | vaddr | Thumb | Method | Notes |
|---|---|---|---|---|---|---|
| 1 | appFw-thread SET callback | `sub_702C60` (event dispatcher) | 0x702C60 | Y | **trampoline** (calls the original preserved) | or `sub_70A2DA`@0x70A2DA (per-iter). Needs pending-flag + pump wake |
| 2a | redraw gate (CPU reclaim) | `sub_70CD64` (draw) | 0x70CD64 | Y | **patch** 2B `70 47` (BX LR) | Reversible: restore the original 2B |
| 2b | redraw gate (highest fidelity) | `sub_66D442` (dirty test) | 0x66D442 | Y | **patch** 4B `00 20 70 47` | Forces the stock idle path |
| — | SET call | `requestModelExecute` | 0x3948E0 | Y | call (§13.1/13.2 ABI) | Global singleton, no this needed |

### 14.4 Fidelity/safety notes · confidence
- **Unrelated to engine · live view · input**: both hooks are **limited to the UI render/event path** (libObj draw · pump). The engine YUV pin is on a separate path (VphUpdateYuvCall, §12.1). SDCom/ScalarDaemon unchanged.
- **Reversibility**: the #2 upstream gate is detach-reversible by design (§14.2 argument) — **but emulator measurement is incomplete** (§12 measured only the downstream no-op). Until demonstrated, `[S, unmeasured]`.
- **Confidence**:
  - appFw = statically included in libObj, pump = `sub_702E3C`, draw = `sub_70CD64`, dirty gate = `sub_4EFADE`/`sub_66D442`: **High [S]** (decompiled bodies checked directly + cross-checked with RE_UI_BRINGUP).
  - The §12 deadlock-avoidance argument: **High [S]** (GATE C holding a no-timeout downstream lock vs. never entering upstream — clear from the code).
  - `sub_702C60`/`sub_70A2DA` hold sufficient framework locks/context for SET: **Medium [S?]** (it is a single-threaded pump so there is certainly no race, but whether specific model commands require additional view locks is unmeasured).
  - Pump wake mechanism (key injection vs EventManager::push) · #2 runtime reversibility: **unmeasured [?]** — to be confirmed in the next emulator PoC.

### 14.5 Next steps
1. Emulator PoC: A/B of #2a (`sub_70CD64` no-op) — the same CPU reclaim as §12 + confirm **UI resumes after restoring the original 2B (runtime reversible)** → demonstrates resolution of the §12.4 limitation.
2. Emulator PoC: #1 (`sub_702C60` trampoline) + a pending `requestModelExecute` SET (reversible parameter) → SDCom 0x1002 before/after cross-validation (§13.4 safe path).

---

## 15. Reversible suppression + safe SET — **emulator PoC demonstrated** [V] (2026-11-16)

> Verifies §14's two hooks on the (emulated) device. **A = detach-reversible CPU-reclaim suppression** (resolves the §12.4 freeze limitation), **B = safe in-process requestModelExecute call** (resolves §13.4 blocker 2).
> All RAM-only · flash untouched · cold-reboot revert. Frozen qemu, new NAND clone, `A5K_SHELL`+HMP, `-display none`. Addresses = libObj base (differs on each boot, resolved live) + vaddr, all Thumb.

### 15.A Reversible stock suppression — **detach-reversibility demonstrated (key)** [V]
Each of the two upstream gates was injected and measured (a5kinject + the `.so` patches libObj text in-process, mprotect RW→bytes→`__clear_cache`→RX):

| Hook | Point | Patch | Resulting CPU (im.elf) | detach-reversible | Notes |
|---|---|---|---|---|---|
| baseline | — | — | **~42.4%** (INFRA0 21.9 + Appframework 19.2) | — | Stock idle |
| §12 (downstream) | `sub_5DC3D4` | no-op | 0.5% | ❌ **deadlock** (reboot only) | Flip handshake starved |
| **2a** | `sub_70CD64` (draw) | `BX LR` | **96%** (Appframework spinning) | ✅ | The draw contains the frame throttle → making it a no-op makes the pump **busy-spin** → CPU reclaim fails |
| **2b** ⭐ | `sub_66D442` (dirty test) | `00 20 70 47` (`movs r0,#0;bx lr`) | **~13.5%** (INFRA0 **<0.3%**, Appframework 11.7) | ✅ | Throttle kept, forces the stock idle else-branch |

- **2b is the answer**: makes `sub_4EFADE` always take the "nothing to draw" branch (`sub_53233C`) → **INFRA0 (compositing) fully idle + Appframework 19.2→11.7%** (remainder = GL draw `sub_704C0C`), **total 42.4→13.5% (~29% reclaimed)**, no spin.
- **detach-reversibility demonstrated (resolves the §12.4 limitation)**: both 2a and 2b had the **stock UI resume normally immediately after restoring the original bytes (unpatch)** (CPU back to 42.3%, scanout 0x8f758000↔0x8f7ee000 flipping again, the magenta/cyan/yellow rectangles disappeared and the stock OSD restored). A decisive difference from the **permanent deadlock** of the §12 downstream no-op — the upstream gate **never even enters** eglSwapBuffers/begin_swap so no lock is held → stops at the last completed frame boundary → on restore the next iteration resumes with a dirty redraw (confirms the §14.2 argument by measurement).
- **Sustained display**: during the gate, our rectangle (cyan, refilled) **coexists 100% over the stalled stock shooting-screen OSD** (NO CARD/RAW+J/exposure scale/ISO AUTO all preserved, confirmed by screen dump).
- **Safety**: VM running, no oops, SYSV frame clock advancing, engine/live view/input undamaged. All code patches are in im.elf's own memory → **full revert on reboot**.

### 15.B In-process `requestModelExecute` safe call — **demonstrated + blocker 2 resolved** [V]
`emulator/tools/mset_so.c`: the worker resolves the libObj base → calls `viewManagerIf::requestModelExecute` (0x3948E0, Thumb, **global singleton `dword_EEDDDC`, no this needed**).
- **§13.4 blocker 2 (thread safety) resolved**: this function is a **cross-thread-safe ENQUEUE** ending in `createRequestModelExecuteEvent` → **`EventManager::push(mgr,ev,true)`** (`sub_70A770`) — the appFw pump processes the model execution **on its own thread**. ⇒ **A worker-thread call = a safe enqueue** (no trampoline needed; §14.1 hook 1 is optional).
- **Demonstration (log)**: ① funcEventMode read (0x394924)=23 → ② `requestModelExecute("model/ZZPROBE",0,NULL)` **return 0** (non-matching model = 0 engine effect, only the path executes) → ③ mode=23 (unchanged) → ④ `requestModelExecute("@M0E9",0xD05,NULL)` (a real stock command) **return 0** → ⑤ mode=23 → worker done. **No crash throughout**, VM running, no oops, SYSV frame clock advancing (0x796→0x7b4), UI (scene-selection screen) kept rendering normally.
- ⇒ Demonstrated that **our injected code safely drives the stock requestModelExecute in-process path (event creation→push→pump dispatch)** (successful return · no crash · engine healthy).
- **Not demonstrated [?]**: an **observable reversible parameter change**. The commands chosen (non-matching/`@M0E9`) have no visible change in funcEventMode · OSD. A real parameter SET (e.g. model/CAMERA cmd 0xE param 0x2F1, or exposure compensation) needs a **ParamList construction (§13.2 ABI: `ParamList::ParamList` 0x70912E + IntParam + `add` 0x7095D6)** — the call mechanism is **the same** (already proven safe); what remains is **confirming the per-model param id/value schema** (a malformed param = engine assert risk, so not forced). The getModelInfo read-back still has the `PrmNumberList` argument blocker (§13.4-1) → OSD screen-dump verification recommended.

### 15.C Deliverables
- `emulator/tools/gate2_so.c` ⭐ — reversible CPU-reclaim suppression (hook 2b `sub_66D442`→return 0). `gate_so.c` — hook 2a (reversible but spins, evidence of upstream-gate reversibility). (emulator)
- `emulator/tools/mset_so.c` — in-process requestModelExecute safe call. (emulator)
- CPU A/B · screenshot (cyan rectangle coexisting over the stalled stock OSD, stock returns after restore) — session scratch.

### 15.D Next steps
1. **Complete an observable reversible SET**: gate2 (or the appFw thread) + a `requestModelExecute` model/CAMERA 1-param SET (ParamList §13.2) → OSD screen-dump before/after. Confirm the IntParam ctor address (viewUnified2 `sub_EA468` 0xEA468 etc.).
2. **§3 autostart** (§6-A/B): boot re-injection (installed APK autorun or `/setting/mode/dmode`) — production persistence.
3. Consider an additional gate for gate2's remaining Appframework 11.7% (GL draw `sub_704C0C`) (optional).

---

## 16. Observable parameter SET + in-process READ (ParamList round trip) — **emulator PoC** [V] (2026-11-16)

> Following §15.B (safe enqueue), demonstrates a **real parameter SET carrying a ParamList** and an **in-process getModelInfo READ**. RAM-only · flash untouched.
> Frozen qemu, started/stopped only with a **unique** NAND (`set_test.nand`) · monitor (46671) · PID (3 other concurrently running QEMUs untouched, broad `pkill` forbidden).

### 16.1 ParamList SET — exact ABI construction · safe · reversible [V]
`emulator/tools/set2_so.c`: replicates the stock single-param reference (viewUnified2 `sub_172F20`, Bkup not written) —
```
list = malloc(8);  ParamList::ParamList(list)            // libObj 0x70912E
p    = malloc(0x10); sub_EA468(p, value)                 // viewUnified2 0xEA468 (IntParam ctor; vtable off_40B6D0)
ParamList::add(list, 0x29D, p)                           // libObj 0x7095D6
viewManagerIf::requestModelExecute("model/CAMERA", 0x55, list)  // libObj 0x3948E0 (global singleton)
```
- Execution: `SET 0x29D = 0 → 1 → 0` (ABI smoke → toggle → revert) **all ret=0, no crash**, im.elf alive, VM running, no oops. ⇒ **The ParamList ABI is exact, and in-process parameter SET is safe · reversible** (no malformed = no assert). Since the IntParam vtable is in viewUnified2 (loaded), the virtual call is valid when the pump processes it.
- **Observation limit**: 0x29D/cmd 0x55 is **OSD-invisible** (set=1 vs. reverted frame **0 px difference**; the 2984px difference vs. before is a time-varying OSD element unrelated to the SET). Also 0x29D has **no read-group** (presumed write-only, `sub_EA4B0(.,0x29D)` has 0 references) → read-back impossible.

### 16.2 In-process READ — **§13.4 blocker 1 resolved** [V]
`emulator/tools/rd_so.c`: `viewManagerIf::getModelInfo("model/CAMERA", selector, &outList, 0, 0)` (libObj 0x39485C, global singleton) →
`ParamList::get(outList, id)` (viewUnified2 `sub_EA4B0` 0xEA4B0) → `*(ParamBase+0xC)`.
- **Blocker 1 resolved**: `getModelInfo` arg2 (`&byte_9[6]` = "PrmNumberList"), which blocked §13.4, **is actually a small integer immediate** — in the `sub_17F798` disassembly it is `movs r1,#15` (Hex-Rays mislabels 15 as `&byte_9[6]`, byte_9@9+6=15). ⇒ the selector = **a small int (group number)**, not a pointer.
- Demonstration: `getModelInfo("model/CAMERA", 15, out)` **ret=1, no crash** → `ParamList::get(out, 0x12C)` = **11** (consistent over 15 reads). The screen dump = **SCN** mode ⇒ **param 0x12C (shooting mode)=11=SCN, matches the OSD**. **The in-process engine-parameter READ matches the actually displayed state** (OSD-correlated). (Reading earlier with selector 0x55 gave ret=1 but without 0x29D → confirms the group number differs per param.)

### 16.3 Overall — in-process read+set control loop
Our injected code drives both ① engine-parameter READ (`getModelInfo`+int selector, OSD match) and ② parameter SET (`requestModelExecute`+ParamList, safe · reversible) through **the same in-process path as stock** — an engine control loop holds without SDCom. (SDCom 0x1002 is blocked with -5 in the guest → the in-process getModelInfo is the alternative cross-validation path.)

### 16.4 One remaining item [?] & safe path
- **OSD-visible change from our SET**: not yet demonstrated. The visible param (shooting mode 0x12C) is a **multi-param SET** (`model/STILL_REC` 4 params: 0x12C/0x12D/0x12F/0x27E, `sub_189ED4`), so a **partial construction risks an assert** → not forced (coordinator rule). A clean 1-param SET (0x29D etc.) is OSD-invisible. **Safe path**: **exactly** construct `sub_189ED4`'s 4 params and change the shooting mode via model/STILL_REC → `getModelInfo(.,15,0x12C)` read-back + OSD screen-dump round trip (mechanical since both the ABI and READ are already verified).

### 16.5 Safety
- RAM-only (library's own code · heap), **flash/Backup not written** (the 0x55 path has no Bkup_Write), each SET ret=0 no crash, engine/live view/input healthy (VM running · no oops · SYSV advancing). Full revert on cold reboot (self-evident: tmpfs + no code patched).
- Operations: shut down **only my QEMU** with its unique NAND/monitor/PID, the 3 other concurrently running QEMUs untouched (complied with the ban on broad `pkill -f qemu`).

### 16.6 Deliverables
- `emulator/tools/set2_so.c` — in-process ParamList SET (1-param, reversible). `rd_so.c` — in-process getModelInfo READ (selector=15 → shooting mode 0x12C). (emulator)
- CPU/screenshots · logs (SET ret=0×3, READ 0x12C=11=SCN) — session scratch.

### 16.7 Next
1. **OSD-visible 1-step SET**: exactly construct `sub_189ED4`'s 4 params (model/STILL_REC) → change shooting mode → read-back (sel 15) + OSD round trip.
2. **§3 autostart** (§6-A/B): boot re-injection (installed APK autorun or `/setting/mode/dmode`) — production persistence.

---

## 17. Autostart persistence — **automatic re-injection on every cold boot demonstrated** [V] (2026-11-16)

> A **concrete demonstration** of the production persistence of §3/§6 ("our `.so` is automatically loaded into im.elf across reboots"). All the coordinator's requests are met:
> ① identify the lowest-risk · reversible hook + evidence, ② on a NAND COW clone after a cold reboot, **zero manual ptrace** auto-injection + drawing (maps + screen dump), ③ recovery invariant + reversibility, ④ boot-time A/B.
> RAM-only runtime · **writes are only 3 `/setting` (rw low tier) files** · frozen qemu · unique NAND/port/PID (other concurrent QEMUs untouched, broad `pkill` forbidden). Addresses = init RE (objdump, unstripped symbols).

### 17.1 Hook mechanism — the stock init's `/setting/env.txt` environment injection [S][V]
Boot-chain RE (stage-2 `/sbin/init` = nflasha3 initrd, unstripped): init reads the environment from the rw `/setting` and injects it **before** forking bootin.elf/im.elf.
- **`set_oreore_env` (init 0x9568)** → `open("/setting/env.txt")`→`mmap(PROT_READ)`→**`parse_and_set_env` (0x9484)**: for each whitespace-separated token, if it has `'='` then **`putenv`**, otherwise **`unsetenv`**. `#` comments · whitespace skipped (`skip_comment_and_space` 0x9424). ⇒ **A Sony-provided "arbitrary environment variable injection" facility** (oreore=俺俺).
- **Gate**: in `main` (0x96cc) `set_oreore_env` is called **only if `/setting/mode/dmode` exists** (when `check_mode_file` 0x9088 opens it successfully it sets global 0x144bc=1 → main 0x98c0 `cbz` gate). The content of dmode is irrelevant (behavior unchanged as long as the debug characters `0/k/g/d/e` are avoided — this PoC uses `rb`).
- **Propagation**: init starts bootin.elf · sen.elf · s_start_android.sh · net_cmdd.elf via **`execv` (not execve, `run_bg_process` 0x8e34)** → **inherits init's environ as is**. On the normal boot path, init subsequently **does not clear LD_PRELOAD** (clearing is only in the special '0'/shell branch 0x9ad0, or the efence/duma debug overrides).
- **Tier** [V] `/proc/mounts`: `/setting`=`nflasha2 vfat rw,sync,dirsync` with **no `noexec`/`nosuid` flags** ⇒ **ld.so can map and load a `.so` from `/setting`**. (`/` · `/usr`=ro ext2, `/system`=ro vfat.)

### 17.2 ⭐ Key finding — LD_PRELOAD propagates all the way to im.elf (corrects §6.3) [V]
After installing `env.txt: LD_PRELOAD=/setting/a5k/probe.so` and cold-booting, the processes into which probe.so (logging `comm` in each process) was loaded: **bootin.elf · sen family · s_start_android · mount/busybox/gzip/insmod/… and `im.elf` (pid 148) itself**. `/proc/148/maps` confirms **4 mappings of `/setting/a5k/probe.so`**.
- ⇒ **The §6.3 assumption that bootin.elf clears LD_PRELOAD before forking im.elf does not hold in a normal boot**: im.elf's own glibc loader maps our `.so` and **runs our constructor inside im.elf**. Injection into im.elf on every cold boot holds for free **without ptrace**.

### 17.3 The two autostarts demonstrated (both RAM-only runtime, `/setting` 3-file persistence)
| Option | Mechanism | im.elf entry | Extra work at boot | Assessment |
|---|---|---|---|---|
| **Y ⭐ (recommended)** | `env.txt: LD_PRELOAD=/setting/a5k/a5kpreload.so`. The `.so` is **self-gating** (draw worker only when `comm=="im.elf"`, otherwise returns immediately) | **Native load by the stock ld.so** (ptrace 0) | `.so` mapping + **one detached worker** in im.elf (draws after polling OSD-on). Does not block the engine's main thread | **Lowest risk**: no ptrace, a natural path of the same form as stock LeakTracer |
| X (alternative) | `env.txt` injects `a5kauto.so` into bootin.elf (comm gate) → a detached worker polls im.elf → waits for OSD-on → injects `pay.so` via **ptrace `__libc_dlopen_mode`** (§11 path) | ptrace→dlopen | The above + one ptrace attach/hijack/detach | Same form as §11 route-(b) ptrace. Single im.elf target. Slightly more complex |

### 17.4 Cold-boot auto-injection demonstrated (zero manual ptrace) [V]
Installed `/setting/mode/dmode` (="rb") · `/setting/env.txt` · `/setting/a5k/*.so` on a pristine NAND **COW clone** (`cp -c state/a5000.nand`) → **`system_reset` (cold)**. Observed via shell · HMP after reboot:
- **Option X**: `autohook.log` = `worker:armed → im_pid=0x94 → libc_base=0x425a000 → osd on → inject dlopen=0x431d7cc → dlopen_handle=0xecfb0 (non-NULL=success) → inject:done`. `/proc/148/maps` has **4 mappings of `/setting/a5k/pay.so`**. `auto_pay.log`=`AUTOSTART payload drawing in im.elf pid=148`. Screen dump: the payload region (x120–320, y180–300=24000px) is **100% yellow (255,255,0)** (baseline 0). **The stock OSD outside the rectangle = 0px difference from the baseline** (nonblack 13722=13722) ⇒ local and additive, 0 functional loss.
- **Option Y**: `/proc/146/maps` has **4 mappings of `/setting/a5k/a5kpreload.so`** (probe/pay/a5kauto **absent**). `preload.log`=`PRELOAD payload drawing in im.elf pid=146`. Screen dump: the cyan region (x360–540, y120–230=19800px) is **100% cyan (0,255,255)**. **ptrace not used**.
- **Engine health**: in both cases im.elf alive · uptime advancing · no oops (`liro-kliro_113`). Injection happens **after OSD-on (shooting screen up)** so it does not interfere with the boot critical path.

### 17.5 Recovery invariant — updater reachability preserved [V]
- **Write scope**: **only new files** `/setting/mode/dmode` · `/setting/env.txt` · `/setting/a5k/*.so`. `nflasha1` (updater core) · the existing structure of `nflasha2` · `/setting/updater/` · `/usr` · `/system` · rootfs · kernel **all untouched** (RECOVERY_MAP §5 preserved targets unchanged).
- **Structural reasoning**: the decision to enter the updater is made by the **stage-1 loader** based on the existence of `/setting/updater/mode` (`provision/loader.sh` L42: `if [ -f /mnt/setting/updater/mode ]`) — a stage **earlier than init/env.txt/im.elf**, so our hooks (init · im.elf layer) **structurally cannot interfere with this decision**.
- **Demonstration**: after operating with the hook, in the system `touch /setting/updater/mode; sync` → `system_reset` → the board log **stage-2 = `kernel 977820 B @0x81528000, initrd 3809280 B`** = **the nflasha1 updater core** (distinguished from the normal main 3478912 B, matching RECOVERY_MAP §1 e2). ⇒ The flag path is normal, **updater reachability preserved**.

### 17.6 Reversibility — deletion fully restores stock [V]
`rm -f /setting/env.txt /setting/mode/dmode; rm -rf /setting/a5k; sync` → cold boot. After reboot:
- `/proc/<im.elf>/maps` has **0 mappings of `/setting/a5k`**, env.txt · dmode **absent**, `/setting/updater/` intact.
- Screen dump: **0 px of color** in the rectangle region (stock screen restored). ⇒ **The hook is entirely isolated in the 3 `/setting` files**; deletion = stock. (NAND · flash · Backup untouched → restoration is self-evident.)

### 17.7 Boot-time A/B — ≤ stock [V]
Measured **T_osd** (first OSD) with the same method (on HMP, AIF `0xF3440144` bit1 = panel OSD on + `jiffies_64` @ `0x80360240`, HZ=100 polling; INITIAL_JIFFIES common → cancels out), same host:
| Boot | T_osd (guest seconds, jiffies-corrected) | raw jiffies |
|---|---|---|
| **Option Y hook** | **≈9.98s** | 4294938294 (+998) |
| **Stock** | **≈10.14s** | 4294938310 (+1014) |
- **hook − stock = −0.16s** (hook faster = within run-to-run noise) ⇒ **T_osd ≤ stock** holds. (Absolute values are inflated ~2x by host load — BOOT_TIME.md §1; the meaningful quantity is the hook-stock delta.)
- **Structural reasoning**: option Y only adds a small `.so` mapping + **one detached worker thread** (OSD-on polling) to im.elf — it **does not serialize the engine/UI critical path (D+F=av-cam, 82% in BOOT_TIME.md)**. Option X does ptrace **after** OSD-on, so it is also off the critical path. ⇒ By design delta≈0, consistent with the measurement.
- **Noise caution** `[?]`: single-pair measurement · host-load variation → the precise delta could be reinforced with an icount A/B (the conclusion "≤ stock" is unchanged).

### 17.8 Residual risks / limitations
- **Propagation scope**: the env.txt LD_PRELOAD maps the `.so` into **all init children** (mount/busybox/…) → inert thanks to self-gating (returns immediately if comm≠im.elf), but the mapping cost (several KB × processes) exists. The impact is negligible (absorbed by the T_osd A/B). To reduce it, a narrower gate/a separate loader is possible.
- **dmode gate coexistence**: if someone puts a debug character (`g`=gdb etc.) into `/setting/mode/dmode`, behavior changes → our dmode is fixed to the neutral characters (`rb`).
- **warm-resume**: after idle 5-minute warm power-off, a delay in the ttyAM1 shell/OSD reconstruction was observed (§11.5) — unrelated to injection (stock warm-resume path). Does not affect cold-boot auto-injection.
- **Real device**: all emulator-only. Real-device deployment installs the same 3 files via `/setting` writes (OM telnet) — but **do not install until verified on the real device** (CLAUDE.md). a6400 porting: the same mechanism (`/setting` config + boot preload); only the presence of an ld.so.preload slot differs per model (§5.3/§6.4).

### 17.9 Deliverables (emulator/tools, not pushed)
- **`a5kpreload_so.c`** ⭐ — option Y: `env.txt` LD_PRELOAD, self-gating (im.elf only) OSD draw. **Recommended production hook**.
- `a5kauto_so.c` — option X: fires in bootin.elf, a detached worker injects the payload into im.elf via ptrace `__libc_dlopen_mode`.
- `auto_pay_so.c` — option X payload (yellow, autostart marker log).
- `osdtime.py` — T_osd measurement (OSD register + jiffies polling, same for stock/hook).
- Build: `docker a5k-cross` `arm-linux-gnueabi-gcc -O2 -fPIC -shared` (recipe in the header). Install: `/setting/mode/dmode` (neutral) + `/setting/env.txt` (`LD_PRELOAD=/setting/a5k/a5kpreload.so`) + `/setting/a5k/a5kpreload.so`.
- Screen dumps (yellow/cyan rectangles coexisting over the stock OSD, stock restored after deletion) · logs — session scratch (not committed to the repository).

### 17.10 Next steps
1. Combine option Y with the §15.2b reversible draw-suppression + the §16 getModelInfo/requestModelExecute control loop → end-to-end where our UI comes up from cold boot (sustained display + engine read/set).
2. (Optional) Pin down the delta quantitatively with an icount-based precise T_osd/T_shoot A/B (BOOT_TIME.md harness).

---

## 17. OSD-visible SET round-trip attempt — **multi-param SET ABI demonstrated + visible-change blockers identified** [V] (2026-11-16)

> An attempt to finish §16.4's "OSD-visible SET". As the coordinator proposed, exactly RE'd · constructed · called `sub_189ED4`'s **4-param `model/STILL_REC`**.
> Result: the **multi-param ParamList SET executes safely** (ret=0, no assert), but we identified that **a visible mode change is impossible via this path** (not forced). All RAM-only, only a unique instance (ss_test.nand/46681/PID) used.

### 17.1 4-param SET — ABI exactly RE'd · executes safely [V]
Exact decode of the `sub_189ED4(a1,a2,a3,a4)` decompile: 4 IntParams (`sub_EA468`) are `ParamList::add`ed as **0x12C (shooting mode)/0x12D/0x12F/0x27E** respectively, then
`requestModelExecute("model/STILL_REC", 0x15, list)` (cmd = `&dword_14+1` = **0x15**). Backup mapping: 0x12C←0x1070103, 0x12D←0x1070100, 0x12F←0x1070102, 0x27E←0x10700FD.
- With `emulator/tools/ss_so.c` we called the **exact valid tuple** (SCN self-shoot `(11,1,1,1)`, the very values of sub_126EB8) + the toggle `(11,1,1,0)` → **both ret=0, no crash/no assert**, im.elf alive. ⇒ **4-param multi ParamList SET ABI fully demonstrated** (single §16 + multi §17, safe · reversible).

### 17.2 Two visible-change blockers (identified) [V]
1. **`sub_189ED4` = self-shooting application**: its only callers are `enter/exitSelfShootingMode` (sub_126EB8/126F14). `0x27E` = the self-shoot flag. The emulator has **no reverse-display (screen flip) GPIO**, so the self-shooting UI is not rendered → the `(11,1,1,1)`↔`(11,1,1,0)` screen dump has **0 px difference** (invisible). The mode also stays SCN (11).
2. **0x12C (shooting mode) cannot be changed directly via STILL_REC 0x15**: even after SETting `0x12C=12`, the read-back **stays 11** (`getModelInfo(.,15,0x12C)`) → the engine ignores it. **The shooting mode is a value the engine derives from the mode dial (0x2F1 RecViewFromDial) + a large apply (@187919, ~20 params from CmnViewMgrSetSave)**, and is not changed by writing 0x12C directly. ⇒ The proposed 4-param path **cannot make a visible mode change** (clear from the code).

### 17.3 The right path for a visible SET (documented, not forced)
A visible OSD change needs one of two (both carry extra risk/work, so per "do not force if unsure" they were not executed):
- **A. A clean settings wrapper** (single enum, clearly visible): `WrapperImageAspect::setImageAspect` (0x21F7DE, 16:9↔3:2), `WrapperImageSize::setImageSize`, `WrapperImageQuality::setImageQuality`, `WrapperDriveMode::setDriveMode` (0x21DA7E). **But it needs `ViewBaseProduct* this`** — the top-view pointer can be obtained by a **ViewManager walk** (`*(libObj+0xEEDDD8)` → `VM[9]+0x10*(VM[0]-1)` → `sub_70A55C/sub_70A56A`, the same walk getCurrentFuncEventMode uses) (offsets are fragile → care needed).
- **B. Mode-dial path**: exactly construct 0x2F1 (RecViewFromDial) + the large apply (~20 params) → mode switch.

### 17.4 Overall — current state of the route-b in-process control loop
Our injected code drives, through the stock path, all of **drawing (§10-12) · stock suppression (§15, detach-reversible · CPU reclaim) · engine-parameter READ (§13, §16, OSD match) · parameter SET (§15-17, single + multi ParamList, ret=0 · safe · reversible)** — an in-process read+set loop holds without SDCom. **The one remaining item = "OSD-visible reflection of our SET"**: not possible by this method because of the emulator's un-rendered self-shooting + 0x12C not being directly settable; **the right path is documented as §17.3 (view-this wrapper or dial apply)**.

### 17.5 Safety
RAM-only, each SET ret=0 no crash/no assert, engine/live view healthy (VM running · no oops). Cold-reboot revert (self-evident). **Broad `pkill` not used** — shut down only my QEMU with a unique nand (ss_test.nand)/monitor (46681)/PID, other concurrent QEMUs untouched.

### 17.6 Deliverables / next
- `emulator/tools/ss_so.c` — 4-param `model/STILL_REC` SET + read-back (multi ParamList ABI · self-shooting investigation). (emulator)
- **Next**: §17.3-A (get view-this by the ViewManager walk → change aspect/quality visibly via Wrapper setting setters) **or** §3 autostart (boot re-injection).

---

## 18. OSD-visible SET round trip — **completed** [V] (2026-11-16) ⭐ route-b visible control loop closed
> Via the clean path of §17.3-A we demonstrated **our injected code visibly changing a camera setting (aspect ratio) and reverting it**. Confirmed by both read-back and OSD. RAM-only.
> Only a unique instance (asp_test.nand/46691/PID) was used, no broad pkill.

### 18.1 Approach — **avoid** the fragile ViewManager walk, use the global singleton vtable [S][V]
Decompiles of `WrapperImageAspect::get/setImageAspect`: both obtain the **global singleton `CmnViewProcessDataMgr`** (viewUnified2 `unk_47FFF8` @ `+0x47FFF8`, `_cxa_guard` `+0x47FFF4`) via `sub_11BB1C(view)` and read/write the aspect ratio through **that object's vtable** — since stock **keeps this global permanently bound to the current top view**, **no view-pointer walk is needed**.
- READ = **vtable[3]** (off 12): `m(obj, 1, &out)`. WRITE = **vtable[14]** (off 56): `m(obj, 1, val)`. (Confirmed in the getImageAspect/setImageAspect bodies.)
- `emulator/tools/aspect_so.c`: **guards** before every dereference (confirm guard&1 constructed, vtable pointer · method address are within the viewUnified2 mapping range) — if abnormal, **abort · log** (not forced, avoiding assert/crash).

### 18.2 Round-trip result — both read-back and OSD [V]
Log: `READ aspect=1` → `WRITE 2` (ret=1) → `READ=2` → `WRITE 1` (revert, ret=1) → `READ=1`. **All ret=1, no crash**, im.elf alive, VM running, no oops.
- **OSD screen dump** (HMP): before **`16:9` / `17M`** → toggled **`4:3` / `18M`** (both the aspect badge and the megapixels changed, derived by the engine from the aspect) → revert **`16:9` / `17M`**.
- Pixel diff: before↔toggled **3438 px changed**, **before↔revert `0 px` (completely identical)** → confirms the change is **due to our SET** (not time-varying noise; contrast with before≠revert in §16/§17).
- ⇒ **Our injected code visibly changes a real camera setting (aspect ratio) through the stock in-process path, verified by both read-back and OSD, fully reversible**.

### 18.3 Overall — route-b **in-process visible control loop closed** ✅
Our `.so` inside im.elf, without SDCom, along the same path as stock:
- **Drawing** (§10-12, OSD double-buffer pixel path), **reversible stock-draw suppression + CPU reclaim** (§15, detach-reversible · ~29%),
- **Engine-parameter READ** (§13, §16, getModelInfo, OSD match), **parameter SET** (§15-17, requestModelExecute+ParamList single · multi, safe · reversible),
- **Visible setting-change round trip** (§18, aspect 16:9↔4:3, read-back+OSD verified, reversible) — **all demonstrated**. The route-b in-process control loop holds end-to-end.

### 18.4 Safety
- RAM-only, guarded dereferences (abort if out of range), each call ret=1 no crash, engine/live view healthy. Value reverted (1→2→1), before↔revert 0px = pure engine state fully returned. NAND is a throwaway clone.
- The aspect-ratio vtable setter is a **runtime model operation** (changes live engine state immediately = visible), and Backup persistence is a separate step of the menu commit (not triggered by this call). Even under a strict RAM-only requirement, **value revert + throwaway clone + cold-boot revert** leave nothing behind.
- **Broad `pkill` not used** — shut down only my QEMU with a unique nand (asp_test.nand)/monitor (46691)/PID, other concurrent QEMUs untouched.

### 18.5 Deliverables / next
- `emulator/tools/aspect_so.c` — visible aspect toggle via the global CmnViewProcessDataMgr vtable (read-back + guards). (emulator)
- **The route-b visible control loop is closed**. Next: production persistence via **§3 autostart** (boot re-injection: installed APK autorun or `/setting/mode/dmode`) — re-inject our UI on every boot.

---

## 19. ⭐ Convergence milestone — **the real uicore UI runs inside im.elf** [V] (2026-11-16)
> All of the route-(b) mechanisms of §10~§18 (pixel path · injection · autostart · suppression · READ · SET) are combined with **uicore (the platform-independent UI)**.
> It draws **the real shooting OSD** inside im.elf, not a test rectangle. Deliverable = `app/native/platform/a5000-inproc/` (ROOT repo).
> All RAM-only · reversible, only a unique instance (inproc_verify.nand/shell 46777/monitor 46778/PID) used, no broad pkill.

### 19.1 Deliverable — in-process platform backend (`app/native/platform/a5000-inproc/`)
uicore cross-compiled as a **guest glibc `.so` (`a5kinproc.so`, 170KB)** (a5k-cross, C++ runtime statically linked → libstdc++ NEEDED 0,
only libc/libpthread/libm). The uicore core stays at zero platform headers; only the new backend knows the inside of im.elf:
| uicore interface | Implementation | Mechanism |
|---|---|---|
| `Display` | `display_osd.cpp` | Canvas RGBA8888 → OSD double-buffer (0x8f758000↔0x8f7ee000) RGBA4444 blit, `/dev/mem` (§10) |
| `Input` | `input_event0.cpp` | `/dev/input/event0` EV_KEY → raw ISV; reuses the a5000 keymap (data) |
| `CameraControl` | `camera_inproc.cpp` | READ `getModelInfo("model/CAMERA",15,…)` (§13/§16); SET aspect vtable (§18, guarded) |
| `Clock`/`Log` | reuses `../a5000/sys_a5000.cpp` | generic libc |
| Engine glue | `engine.h` | live resolution of libObj/vu bases + fixed Thumb vaddrs + gate 2b + OSD probe |
Build: `app/native/build.sh a5000-inproc` → `platform/a5000-inproc/build/a5kinproc.so`.

### 19.2 Cold-boot end-to-end demonstrated [V]
Installed the §17 autostart 3 files (`/setting/mode/dmode` · `/setting/env.txt`=`LD_PRELOAD=/setting/a5k/a5kinproc.so` ·
`/setting/a5k/a5kinproc.so`) on a pristine NAND COW clone → **`system_reset` (cold, ptrace 0)**. After reboot `/setting/a5k/ui.log`:
```
inproc: engine resolved libObj=0x5d2a000 vu=0x131fc000
osd: mapped double buffer phys 0x8f758000 len 0x12c000
input: /dev/input/event0 opened
app: init done display=osd-inproc camera=connected bindings=20
inproc: stock draw suppressed (gate 2b @0x66D442)
inproc: uicore UI running (frameMs=66 secs=0 assets=builtin)
cam: live getModelInfo(model/CAMERA,15,0x12C)=11  aspect(vtable)=1
```
- **Injection**: `/proc/143/maps` has **4 mappings of `a5kinproc.so`** (loaded natively by the stock ld.so via LD_PRELOAD, no ptrace).
- **Render (screen dump `vph 0`, 640×480)**: **the real uicore shooting OSD** — boxes `P` · `AF-S` (top), `120` · battery · `85%` (top right),
  `1/160  F5.6  0.0  ISO AUTO` (bottom SS/F/EV/ISO row). **Not a rectangle, not the stock Sony UI.** Stock is suppressed by gate 2b so only our OSD is shown.
- **Stock suppression**: the log confirms `sub_66D442`→return 0 (§15 2b) was applied → our OSD owns the panel.
- **Live engine READ**: in-process `getModelInfo(model/CAMERA,15,0x12C)=11` = **SCN** (matches §16) + aspect(vtable)=1 — the backend reads real engine state.
  (※ The **value mapping (R1 conversion table)** between model-param ↔ uicore-catalog A-side is incomplete → the current OSD renders a representative CameraState. Live values are logged. To be dropped into readState when the mapping is complete.)
- **Engine health**: im.elf pid143 alive, uptime 211s advancing, **oops 0**, readState ran 3 cycles with no crash over 2+ minutes.

### 19.3 Reversibility — delete + cold boot = stock fully restored [V]
Deleted the 3 files → `system_reset`. After reboot `/proc/146/maps` shows **0 mappings** of `a5kinproc`, `/setting/a5k` absent, the screen dump =
**stock Sony OSD restored** (SCN · 16:9 · 17M · RAW+J · 98% · shutter/aperture scale). **The 0x12C=11=SCN that our live READ reported
matches the stock screen's SCN** → cross-confirms read correctness. `nflasha1/2` · `/usr` · `/system` · rootfs · kernel untouched → updater reachability invariant, brick 0.

### 19.4 Status summary
- ✅ **Rendering (real shooting OSD) · stock suppression · input wiring (event0 open) · autostart · live engine READ · reversibility** — all demonstrated.
- ⬜ Remaining: (a) the model-param ↔ catalog **R1 value conversion table** (reflecting live READ in the OSD; M2 RE), (b) because the emulator **lacks a key-input model**,
  live key injection is not demonstrated (the backend is wired — event0 open), (c) baked fonts/icons (currently the built-in fallback; applicable via `A5K_UI_ASSETS`).
- Deliverables: `app/native/platform/a5000-inproc/` (ROOT), screen dumps (our OSD / restored stock) — session scratch.

---

## 20. Polish for completeness — style · live values · key input [V] (2026-11-16)
> Turns §19's "mechanism proof" into a "visible and live UI". Emulator only, only unique instances (polish.nand/scan.nand, ports 46977/46978, PID), no broad pkill, cold-boot reversible.

### 20.1 Baked assets ON — finished style [V]
Installed `A5K_UI_ASSETS=/setting/a5k/assets` in `env.txt` + the OSD fonts (`font_osd_*`) + `icons.bin` onto `/setting` (13MB vfat, 6MB free confirmed).
Since `gfx.load` falls back per font, even with only the OSD fonts the shooting OSD gets a **finished style**: mode/drive/AF icons + EV/ISO glyphs + baked digits (`1/160 F5.6 ±0.0 ISO AUTO`) + battery icon. (Log `app: assets ... fonts=0 icons=1` — icons loaded; UI fonts were not deployed so fontsOk=0, but the OSD fonts were loaded so the OSD is styled. A big improvement over the 5x7 fallback.) Loaded via mmap with `-DUICORE_ASSETS_MMAP` (low RAM).
- Note: busybox `tar` rejects the macOS ustar/pax headers → assets are installed by **pushing files individually** (recorded).

### 20.2 Live OSD values — exposure **mode live** [V]
With `mdlscan_so.c` (a new RE tool) we scanned `getModelInfo("model/CAMERA", sel, id)` over sel×id → measured which param/selector are readable in-process (ret=1 only after the engine is fully up; ret=0 in the first 11s). **The param space is the viewUnified space, different from SDCom 256+** (0x12C = shooting mode).
- **Key mapping confirmed**: `model/CAMERA` 0x12C = the engine's `s_exposureMode` **D value**. A LUT (`modeDtoUicore`) from "SD s_exposureMode D=" in `settings_sdcom_map.tsv` ↔ uicore `kVals_EXPOSURE_MODE`: D1→P, 2→A, 3→S, 4→M, 6→auto, 9→portrait, **11→landscape(3)**, 12→night, 13→night-portrait, 14→sunset, 16→sports.
- **Demonstrated**: the stock boot mode = landscape. `cam: LIVE mode model0x12C(D)=11 -> uicore=3` (ui.log) → our OSD draws the **mountain (landscape) icon** = matches the stock OSD's SCN landscape icon. **The live engine value is reflected in the OSD** (not a representative value).
- Limitation: SS/F/EV/ISO **need an AE-active engine (lens + card)** → the emulator is not driving it so representative values remain. Other readable params are logged (scan output). The full model↔catalog value mapping is M2 R1 RE.

### 20.3 Live key input — wired but not supplied in-process [V, recorded]
Injecting `sendkey m/up/down/ret` (→ sub-micro/ADC → libInputServant → event0, docs/RE_WHEEL_ZOOM_DATE · sony_a5000.c) produced no response from our UI.
- **Diagnosis**: a raw capture of event0 in the shell was **blank even during 18 seconds of host mashing** (including event1/2) → event0 ("D keyboard" uinput) is **not supplied by the stock input path in-process (without an Android app / ABT front-view registration)**. The stock native UI receives keys via the **engine/view input path** (event0 is for app-mode Track A).
- **Conclusion**: `input_event0.cpp` opens/reads event0 correctly (not a backend bug). Live key delivery needs **ABT front-view registration** (Track A launcher's `AppInfoReceive`/`ABT_set_state`, CLAUDE.md §5) or an **engine-input hook** — follow-up work. (Coordinator rule: if uncertain/risky, record rather than force.)

### 20.4 Deliverables
- `app/native/platform/a5000-inproc/camera_inproc.cpp` — live mode (`modeDtoUicore` LUT). (ROOT)
- `emulator/tools/mdlscan_so.c` — getModelInfo param/selector scan RE tool. (emulator)
- Screen dump (styled OSD: live landscape icon + baked fonts/icons) — session scratch.

---

## 21. Live key input — **in-process reception · operation demonstrated via an engine-input hook** [V] (2026-11-16) ⭐ resolves §20.3
> Resolves §20.3's open item ("event0 blank in-process → needs ABT registration or an engine-input hook") with an **engine-input hook**. Our injected UI **receives live keys and is operated**. Emulator only, only a unique instance (key_test.nand/46701/PID), no broad pkill, cold-boot reversible.

### 21.1 Why event0 is empty — the native Diadem key path confirmed [S]
The stock native UI receives keys not through event0 but through the **engine input path** (re-confirms TRACKB_RUNTIME §2):
- `snd_InfraInputEvent_to_InputServant` (libObj 0x37F2D4) forwards input to InputServant (→event0) **only when `IsViewModeDiadem` is false (= app mode)** → **in Diadem nothing goes to event0** (checked directly in the decompile).
- Native path: physical key (sub-micro/ADC) → `InfraInput` → `InputService` callbacks (`callback_panel` 0x381D94/`callback_convert` 0x382220/`callback_direct` 0x382050 etc., each `_InfraInputEvent*`) → creates a view Event via **`InputService::createEvent(id,type)` (libObj 0x37F854)** → view dispatch via the appFw pump (§14). ⇒ **createEvent is the single confluence point of all input events.**

### 21.2 Hook — createEvent reimplementation (non-destructive) [V]
`createEvent` is small (`e=operator new(0x10); Event::Event(e,id,type,1)(0x7042D4); return e`). Our stub `my_createEvent` **reimplements it as is + records the id** → patch an **absolute Thumb jump** at the createEvent entry (`LDR.W PC,[PC,#0]`=`DF F8 00 F0` + target|1, entry 4-aligned). No trampoline relocation needed. **Non-destructive** (stock input keeps working) — we observe every input id.
- **Key map received in-process** (measured): `id = 0x15010000 | (code<<4) | edge` (edge 1=press, 2=release). code: **CENTER 0x06 · UP 0x07 · DOWN 0x08 · RIGHT 0x09 · LEFT 0x0a · DELETE 0x10 · MENU 0x11**. (Idle noise 0x17005006 excluded.) Confirmed to correspond exactly to each `sendkey`.

### 21.3 Live operation demo — menu navigation by keys [V]
`emulator/tools/ui_so.c`: combines the createEvent key hook + **gate 2b** (sub_66D442→return 0, stock draw suppression · §15) + menu rendering in one `.so`. `my_createEvent` updates the state (menu_open/highlight) on a key press, and the worker renders the menu overlay into the OSD double buffer.
- **Screen-dump round trip**: closed → **MENU** → open (magenta title + 5 bars, highlight item0) → **DOWN×2** → highlight moves to **item2** → **CENTER** confirm. Analysis: title=MAGENTA (open), the highlight position of items confirmed moving `[0]→[2]`.
- ⇒ **Our injected in-process UI receives live keys (MENU/DOWN/CENTER), opens the menu, and navigates it**. "Visible → operated" achieved. **Coexists** with the existing suppression (gate 2b). No crash · VM running · oops 0. When the worker exits, the hook is automatically restored → stock resumes (reversible).

### 21.4 Relation to §20.3 / safety
- Of the two options §20.3 left, the **engine-input hook** was demonstrated (ABT front-view registration/app-mode **not needed**). The event0 backend was fine (§20.3); in Diadem it is simply never filled — the createEvent hook is the right answer.
- RAM-only (patching libObj's own code + heap), reversible (original bytes restored), flash untouched, oops 0, cold-reboot revert. Shut down **only my QEMU** with a unique nand (key_test.nand)/monitor (46701)/PID, other concurrent QEMUs untouched.

### 21.5 Deliverables / next
- `emulator/tools/key_so.c` — createEvent-hook key-RE tool (produces the in-process key map). `ui_so.c` — key hook + gate + menu rendering live-operation demo. (emulator)
- **Next**: instead of the demo menu, **feed abstract actions to the real uicore `App`** (MENU→cascade menu, direction keys→category/item, CENTER→select) — key map (21.2) → uicore action binding. Then the §19 uicore UI becomes the finished, live-operated form.

---

## 22. ⭐ Final wiring — **the real uicore UI operated live + finished Korean style** [V] (2026-11-16) · finished form
> **Final integration** of §21 (the createEvent key hook) into `platform/a5000-inproc`: not a demo — §19's real uicore `App` is operated with live keys.
> Emulator only, only unique instances (live.nand/font.nand, 46977/46978, PID), no broad pkill, cold-boot reversible.

### 22.1 Input backend swap — event0 → createEvent hook (`input_createevent.cpp`)
- Replaced §20.3's event0 backend with an **engine-input hook**: patch a non-destructive absolute-Thumb jump (`DF F8 00 F0`+target|1) onto `InputService::createEvent` (libObj **0x37F854**); `my_createEvent` reimplements the original (`malloc(0x10)`+Event ctor `0x7042D4`) + **writes the id to a lock-free SPSC ring**. `Input::poll` drains it on the uicore worker thread.
- **Key map**: decode `id = 0x15010000 | (code<<4) | edge` (edge1=press) → **code→a5000 ISV raw** (CENTER0x06→232, UP0x07→103, DOWN0x08→108, RIGHT0x09→106, LEFT0x0a→105, DELETE0x10→595, MENU0x11→514) → the existing a5000 keymap maps raw→abstract action. The idle noise 0x17005006 (namespace 0x17) is filtered.
- `Input::shutdown` restores the hook (detach-reversible). Stock input keeps working (non-destructive).

### 22.2 Live operation demonstrated (screen dump) [V]
With cold-boot auto-injection (§17 env.txt+dmode) + gate 2b suppression + baked Korean assets (`A5K_UI_ASSETS`), via **host `sendkey` (held ~400ms)**:
- **MENU** (`sendkey m 400`) → ui.log `action: MENU raw=514 value=1` → **the uicore cascade menu opens** (not the stock tile menu).
- **NAV_DOWN/RIGHT** → category movement (1→3, #D34100/green focus) + group drill-in (breadcrumb "Camera settings › Image quality/image" [Korean UI labels], solid #D34100). **CONFIRM** dispatch.
- The menu group labels are **finished Korean** (Image quality/image · Movie · Drive · Flash · Focus · Exposure/metering [Korean UI labels]) + values on the right (image size L · aspect 16:9 · quality RAW+JPEG · JPEG quality 50) + bottom "▶ Enter ◀ Back ● Select MENU Close" [Korean UI labels] — **matches the host-simulator golden**.

### 22.3 Key lessons & assets
- **Key hold required**: `sendkey <k>` (default ~100ms) is not caught by the sub-micro/ADC polling → it registers only with **`sendkey <k> 400`** (hold). (This was the secondary cause why in §20.3 not only event0 but also short sendkeys got no response.)
- **Korean fonts**: `font_ui_19/20/24/26/27.bin` (including 2350 Korean characters, ~4.8MB) must be deployed to `A5K_UI_ASSETS` for the menu to render Korean (with only the ASCII-only `font_osd_*` it falls back to "/"+pixels). The emulator loads via mmap so RAM is no issue (`-DUICORE_ASSETS_MMAP`). Lazy loading for the real device is a separate follow-up.
- **Two mandatory autostart files**: `/setting/env.txt` (LD_PRELOAD+A5K_UI_ASSETS) **and** `/setting/mode/dmode` (without it init does not read env.txt and the .so is not loaded).
- busybox `tar` rejects macOS ustar/pax headers → **push asset files individually**.

### 22.4 Overall — the finished custom UI (emulated camera)
Our `.so` inside im.elf, without SDCom: **auto-injection (§17) · stock draw suppression (§15) · finished Korean style (baked assets) · live engine mode value (§20, getModelInfo 0x12C) · live key operation (§21/§22, createEvent→uicore cascade menu open · navigate · drill-in)** — all working. **"Visible → finished style → live values → live operation"** end-to-end. RAM-only, cold-boot reversible, oops 0, recovery invariant preserved.

### 22.5 Deliverables / remaining
- `app/native/platform/a5000-inproc/input_createevent.cpp` (new) · `inproc.cpp` (Input swap + `A5K_UI_NOSUPPRESS` diagnostic gate) · `Makefile` · README. (ROOT)
- Screen dumps (Korean cascade menu open/navigate/drill-in) — session scratch.
- Remaining: screenshots through value change (value picker CONFIRM) · the full font set (including ui_12/15 for fontsOk), lazy font loading on the real device, live SS/ISO (needs the AE-active engine).

---

## 23. ⭐ Settings APPLY expansion — actually applying SDCom settings via the model-param (group) in-process path [V] (2026-11-16)
> Task: of the 48 `sdcom` settings, **actually apply** as many as possible on the emulator via the **in-process model-param path** (in-guest SDCom is blocked with connect -5).
> Extends the `CmnViewProcessDataMgr` vtable path that §18 used for only the aspect ratio into a **general per-GROUP path**. All RAM-only · reversible, only unique instances (grpscan.nand/46810/46811/PID), no broad pkill, cold boot.

### 23.1 Key finding — CmnViewProcessDataMgr is a general read/write slot that takes a per-setting GROUP number [S][V]
**Every `WrapperXxx::setXxx(ViewBaseProduct*, enum)`** in viewUnified2 obtains the same global singleton as §18 (`sub_11BB1C`→`&unk_47FFF8`) and
writes via **`vtable[14](obj, GROUP, internalValue)`** and reads via **`vtable[3](obj, GROUP, &out)`**. GROUP differs per setting and was
extracted statically from the `setXxx` bodies:

| GROUP | Setting (Wrapper) | GROUP | Setting |
|---|---|---|---|
| 1 | ImageAspect (aspect ratio) | 26 | ArtFilter (picture effect) |
| 2 | ImageQuality (quality RAW/JPEG) | 29 | ObjectTracking |
| 7 | DriveMode | 31 | FaceDetectionSmileShutter (smile/face) |
| 8 | FlashMode | 33 | AutoPortraitFraming |
| 9 | FlashCompensation | 35 | AutoMode |
| 13 | FocusMode | 36 | SceneMode |
| 20 | ExposureCompensation | 44 | AudioRecordingLevel |
| 22 | MeteringMode | 147 | RecordingMedia |
| 24 | DroHdr (DRO/auto HDR) | 187/188 | FocusArea (3-argument variant) |
| — | — | 208 | StillSteadyShot · 225 NdFilter |

The per-option **internal values** were confirmed via getter decoding (`sub_21FA82`/`sub_2219DE` etc.: internal→Sony WRAPPER enum) and **boot OSD default-value anchors**.
(⚠️ The `s_XXX D=` values in the SDCom TSV are in a **different space** from the vtable internal — metering multi is D=1 but internal=2. No guessing, D is not substituted for internal.)

### 23.2 Emulator round-trip verification — `grpscan.so`/`grpscan2.so` [V]
For each GROUP: `vtable[3]` READ (pure · safe) + a valid substitute-value `vtable[14]` WRITE → READ-back → revert (all §18 guards retained).
- **The cold-boot default mode = SCN (scene, D=11)**. In this mode many settings are **engine-inhibited** (ret=0 rejection) — **identical to the stock menu graying them out** (`WrapperXxx::isInhOn`). Feature parity.
- **After switching to P (program-auto)** (§19 `requestModelExecute("model/CAMERA",0x10,{0x12A=1})`, D=11→1), retrying releases the lock.
- **Round trip VERIFIED (write→read-back match)**: in SCN **g1 aspect · g2 image-quality · g8 flash-mode**; in P additionally **g7 drive · g9 flash-comp · g22 metering · g24 dro-hdr · g31 smile**.
- **read-verified (slot bound, live value read) but write-inhibited on the emulator** (needs lens/AF/specific mode): g13 focus · g20 exp-comp · g26 picture-effect · g29 object-track · g208 steadyshot · g35 · g36 · g44 · g147 · g187 · g225. → The mapping is correct (group confirmed); the engine rejects application because the emulator has no lens. Expected to apply on a real device/with a lens attached.

### 23.3 Wiring — 4 settings actually applied (read-back verified) [V]
Added general `cvpdmGroupRead/Write(group,…)` to `platform/a5000-inproc/engine.h` (the existing aspect is a group-1 wrapper). Added **IK_GROUP** + an `inprocGroup` field to `apply.h`.
The `gen_apply.py` INPROC dictionary = `{key:(kind,group,{raw option:internal})}` → regenerates `apply_gen.cpp`. `camera_inproc.cpp::applySetting` dispatches IK_GROUP to `groupSetChecked` (write+read-back). **Wired · confirmed mappings**:

| catalog row | key | group | option→internal | Verification |
|---|---|---|---|---|
| 1 | image-aspect | 1 | 16:9→1 (3:2 internal not observed→unmapped) | [V] §18 |
| 2 | storage-fmt | 2 | raw→0, rawjpeg→1, jpeg→2 | **[V] applytest 3/3 OK** |
| 29 | metering-mode | 22 | multi→2, center-weighted→1, center-spot→4 | **[V] applytest OK** |
| 56 | face-detection-mode | 31 | off→0, auto→1 | **[V] applytest OK** |

**Cold-boot end-to-end (`A5K_UI_APPLYTEST=1`, ui.log)**: through the entire uicore `applySetting()` path all of the above **APPLY_OK + read-back match**
(storage-fmt 3 options round-tripping internal 0/1/2 each; metering/face OK after switching to P; SDCom-only (exp-comp/iso) honestly `NO_ROUTE`; beep=RECORDED; format/self-timer=LOCAL). No crash · oops 0 · cold-boot reversible.

### 23.4 Honest classification — why not all
- **Emulator-applied (verified, wired) 4**: image-aspect, storage-fmt, metering-mode, face-detection-mode.
- **Route verified but unwired (per-option internal meaning needs confirmation) [?]**: drive (g7) · flash-mode (g8) · flash-comp (g9) · dro/hdr (g24). The round trip succeeded — what remains is the menu-option↔internal correspondence (decoding is complex: drive = self-timer/bracketing sub-variants, dro/hdr = 14 combined values, flash = auto/on internal unconfirmed; with the boot anchor only off=internal2 is certain). **No speculative wiring** (feature parity · honesty). Drop in after confirming via decode-token (@Mxxx) interpretation or OSD measurement.
- **Mapping confirmed · emulator write-inhibited (needs lens/AF)**: focus-mode (g13) · exp-comp (g20) · picture-effect (g26) · steadyshot (g208), etc. Only an emulator limitation — the mapping is correct.
- **Genuinely SDCom/native-only (no model-param equivalent)**: peaking · zebra (VDF 0x59000E) · AF assist light · bracketing details · ISO/WB/shutter/aperture (AE-active engine path) · color space · HDMI/USB/REC folder, etc. A separate track of real-device SDCom or VDF in-proc.

### 23.5 Deliverables
- `emulator/tools/grpscan_so.c` · `grpscan2_so.c` — per-GROUP round-trip verification RE tools (including the P switch). (emulator)
- `app/native/platform/a5000-inproc/engine.h` (cvpdmGroupRead/Write) · `camera_inproc.cpp` (IK_GROUP dispatch + applytest extension). (ROOT)
- `app/native/uicore/include/uicore/apply.h` (IK_GROUP · inprocGroup) · `src/model/apply.cpp` · `tools/gen_apply.py` · `src/model/apply_gen.cpp` (regenerated). (ROOT)
- ui.log (applytest: storage-fmt/metering/face OK + read-back) — session scratch.

### 23.6 OSD verification + coverage-expansion attempt — method proven · limits identified [V] (2026-11-16)
With `grpcmd_so.c` (a new interactive prober: an im.elf-resident worker polls `/setting/a5k/cmd.txt` → runs `G V`/`R G`/`MODE E`, stock draw not suppressed → measure the stock OSD) we
measured the GROUP↔internal mapping with **stock OSD screen dumps**. Only unique instances (grpcmd.nand/46820/46821/PID), no broad pkill.
- **storage-fmt (g2) fully OSD-verified [V]**: internal **0→"RAW"**, **1→"RAW+J"** (boot default), **2→"X.FINE" (JPEG)** — confirmed with 3 screen dumps. Matches the §23.3 wiring ⇒ **the decode (internal→Sony enum) + boot-anchor method was verified by OSD**.
- **Limitation 1 — mode OSD not updated**: `requestModelExecute 0x10 {0x12A=1}` (→P) **changes the engine state (releases the write lock of settings locked in SCN, grpscan2) while the OSD mode display stays SCN** (0x12C is not directly reflected in the OSD, §17.2). ⇒ P-only icons (flash etc.) cannot be OSD-confirmed.
- **Limitation 2 — hard to read icon settings**: for flash, in SCN-landscape **the icon itself is not shown** (the scene disables flash). The drive/metering icons are displayed but identifying their meaning is uncertain without a reference. ⇒ Only text OSD (storage-fmt=RAW/JPEG) can be read reliably.
- **Limitation 3 — idle warm-off**: after 5 minutes with no key input the guest warm power-offs (§11.5) and the session is interrupted → limits long interactive mapping.
- **2-point anchor measurement** (SCN/P defaults, `R g` pure read): g8 flash=int2 (same in SCN·P), g24 dro=int1 (SCN)/int2 (P), g31 smile=int0 (SCN)/int1 (P), g13 focus=int6, g20 exp-comp=int15 (=0EV). Since flash is int2 in both modes, the off/auto meaning **cannot be asserted** (the OSD icon is also not shown) → **kept at [?], no speculative wiring**.

### 23.7 Final state — wiring/verification coverage
- **Wired + verified (emulator-applied) = 4**: image-aspect (g1) · **storage-fmt (g2, OSD 3-value verified)** · metering-mode (g22) · face-detection-mode (g31). (Total `inproc 4`.)
- **Route round trip verified · unwired ([?], option meaning ambiguous)**: drive (g7, self-timer/bracketing sub-variants) · flash (g8, SCN icon not shown + mode OSD not updated) · flash-comp (g9, int offset) · dro/hdr (g24, 14-value combined enum · dro↔hdr mutually exclusive). The engine route works — **only the option↔internal meaning is unconfirmed** (drop in after confirming with a real-device OSD or icon reference).
- **Mapping confirmed · emulator write-inhibited (needs lens/AF)**: focus (g13) · exp-comp (g20) · picture-effect (g26) · steadyshot (g208) · object-track (g29). Stock parity (mode/lens-dependent lock), expected to apply on a real device/with a lens.
- **Added deliverables**: `emulator/tools/grpcmd_so.c` (interactive OSD prober). storage-fmt OSD screen dumps (RAW/RAW+J/X.FINE) — session scratch.
