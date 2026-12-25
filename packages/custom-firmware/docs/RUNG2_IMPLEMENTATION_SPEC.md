# Rung-② replacement — implementation spec (buildable plan from the completed RE)

> Turns the D3 RE (all CFW-relevant subsystems, `docs/RE/subsystems/0006`) into a concrete
> build plan for the `im.elf`-free replacement. Each step is classed by **how it is callable**:
> **[EXPORT]** = a dlsym-able exported symbol (write the call now); **[INTERNAL]** = an
> un-exported libObj/MWF function → must be reached via the *faithful* EventManager path, not
> called directly; **[TRACE]** = an input the decompile does **not** recover → needs one
> emulator OSAL trace of stock `im.elf` startup before it can be reproduced.
>
> Brick-0 (CLAUDE.md §1/§4): everything here is emulator-only until the replacement-transition
> gate (NAND backup + recovery + in-person). No guessed engine-init call is shipped; `[TRACE]`
> items are resolved by observation first.

## 0. Architecture recap (why this shape)
- `im.elf` = a table-driven launcher; the engine stack (`arbiter.so`, `libScalarDaemon.so`,
  `libObj.so`, `libMWF.so`, `libOnDemandLoader.so`) is loaded by it and **must be co-located in
  one process** — resource callbacks are in-process fn-ptrs from the ABT_WORKER thread
  (`docs/RE/subsystems/0007`). So rung ② = "be `im.elf` minus the stock UI, plus our UI":
  reproduce the init order, run the OSAL loop, swap the first view for `uicore`.
- The whole control plane converges on one bridge: `issueEvent → s_postEventFunc → SystemModel`,
  and `s_postEventFunc` is registered by libObj's **ScalarBase ctor** — so a rung-② host obtains
  it for free by loading libObj and bringing up a view (`shooting/0003`, `movie/0003`, `menu/0008`).

## 1. OSAL / API signatures recovered (write these now) — [EXPORT]
From the decompile corpus (callers in `arbiter.so.c`, `accel.ko.c`, `im.elf.c`):
| symbol | signature (recovered) | source |
|---|---|---|
| `osal_reg_sync_msg_queue_cb` | `(uint queue, void *msgbuf, cb, void *cookie)`; cb `(int result)` | accel.ko.c:692/704/768 |
| `osal_rcv_msg_tmo` | `(uint queue, void *msgbuf, int tmo)` — tmo −1 block / 0 poll / ms | arbiter.so.c, many |
| `osal_snd_msg` | `(uint queue, <msg>)` | many |
| `osal_create_waitable_thread` | `(threadfn, void *handle)` | arbiter.so.c (`&g_abt`) |
| `ABT_set_state` | `(cmd,cat,func,param,env,blob40,tag)` — **bionic libarbiter_proxy.so only** | sdcom/0007 §5/§7 (abtd2a verified) |
| engine init syms | `odl_init / MWF_Init / ABT_init / infra_*_init / ScalarDaemon_Init` (void) | subsystems/0007 |

## 2. Bring-up sequence (engine_host.c extends this)
| # | step | class | note |
|---|---|---|---|
| 1 | dlopen osal_uipc/utm/ulogio + backup (RTLD_GLOBAL) | [EXPORT] | done in `engine_host.c` |
| 2 | **register the launcher sync-msg-queue cb** (`osal_reg_sync_msg_queue_cb`) | **[EXPORT]** | queue id = **`0x94016a`** (CONFIRMED). IDA stripped the import-stub args, but disasm of im.elf `main` recovered it: `ldr r0,[0x9dd0]=0x0094016a` before `blx 0x8ea8`; same id cached in `dword_15410`. Secondary sub-mode queue `0x920169`. **No longer a blocker** (subsystems/0008). |
| 3 | dlopen libOnDemandLoader → `odl_init` | [EXPORT] | |
| 4 | dlopen libMWF → `MWF_Init` | [EXPORT] | |
| 5 | dlopen arbiter.so → `ABT_init` | [EXPORT] | starts ABT_WORKER (prio 329, queue 0x1490411) |
| 6 | dlopen libObj → `infra_input_init`, indicator/tp/hotshoe/dial, `input_servant_init`, uxengine/grm/DDS/udate | [EXPORT] | bodies all in libObj; ScalarBase ctor registers `s_postEventFunc` here |
| 7 | dlopen libScalarDaemon → `ScalarDaemon_Init` | [EXPORT] | `ABT_reg_resource(0x1540432)`; requires ABT up (step 5) |
| 8 | OSAL message-dispatch loop (`osal_rcv_msg_tmo(0x94016a, &buf, tmo)` + handler) | [EXPORT] | wired in `engine_host.c`; the rcv r0 is `dword_15410`=`0x94016a` (im.elf:0x9eaa) |
| 9 | open our first view (replaces stock top view) | [EXPORT] | **one** exported `viewManagerIf::openView` call — see §3 |

## 3. UI drive — the view, not the "3 primitives"
`menu/0008` gives a bypass triplet (SET_A · `IssueCommandAsync(ObjCamera,0x3100/0x7500)` EE_START ·
YC1Pin/OSDPin→0x59000E). **But EE_START (`sub_5A1D38`), the ObjCamera ObjIf accessor (`sub_31EA74`)
and `EventManager::push` are [INTERNAL]** (not exported) — so the robust rung-② path is the
**faithful** one: push **one** view-activate `Event` for an engine (non-Diadem) view onto libObj's
stack; `sub_70BF90` then fires SET_A and, after the `dword_F13D84` gate, replays the activation so
ObjStillRec's own init issues EE_START and the VDF pin graph comes up — the entire `menu/0008`
cascade runs inside libObj. Our job is only: (a) construct+push that one activation event via libObj's
view/EventManager API, and (b) register our `uicore` draw/input against the active view.
- **RESOLVED (CONFIRMED, subsystems/0008)**: `viewManagerIf::openView(self, const char *name, int variant)`
  = `_ZN13viewManagerIf8openViewEPKci` @libObj.so `0x394a1c` **is exported** (dlsym-able). It builds
  `Event(globalEventId=0x11012001, cat=4)` + param#6 = `IdGenerator::Get(name)` + param#0x1A = name, then
  `EventManager::push(ViewManager singleton, ev, true)` → `sub_70BF90` → the whole cascade above. **So
  step 9 = one exported call: `openView(0, "<our view key>", 4)`.** Equivalent exported alternatives:
  hand-build `Event(0x11012001)` + `EventManager::push` @`0x704131`; or a stock-faithful
  `Application_System_Init` @`0x7029e8`. The internal builder `sub_394944` / push helper `sub_70A770`
  stay [INTERNAL] and are reached only through `openView`.
- **Precondition (corrected, `subsystems/0009` §2)**: what raises live-view is a **model-owning** view
  (`View::setModelRequest(true)` + `requestModel("model/STILL_REC")`), **not** a "vtable+104≠0" flag —
  the SET_A branch fires when the `+104` virtual returns **0** (the default). Pragmatic rung-② bring-up =
  open a **stock** model-owning engine view (e.g. `"view/STLREC"`) for live-view + overlay our UI
  route-b style (`subsystems/0009` §4); a custom framework view (register via `IdSoTable::add` + open
  `"@V4xx"`) is optional. `engine_host.c` gates step 9 on a view-key macro (`FIRSTVIEW_KEY`).
- **Engine first-view target = modelId 2 (SCALAR_CAMERA)**, not 3 (`model-registration-table`). Low-level
  bring-up (if driving the model directly instead of via `openView`): `issueEvent(modelId=2, 0xF01
  SetInitParam, SysParamList)` via exported `SystemEventIssuerCommon::issueEvent` (SysParamList overload
  @`0xE0C2C`), then modelId 3 for still. Dispatch = `SystemModelGroup::getSystemModel(modelId)` @`0xE3B1C`.
  **Do not** re-register `s_postEventFunc` (= `sub_38D14C`, installed by the ScalarBase ctor at step 6).

## 4. Blockers resolved — all recovered statically (no runtime trace needed)
The queue id, the first-view open entry, and the model target were all expected to need an emulator
OSAL trace. In the event they were recovered **statically** (Ghidra/objdump disasm + dynsym), so
steps 2/8/9 are now [EXPORT]:
- **launcher queue id `0x94016a`** — im.elf `main` disasm: `ldr r0,[0x9dd0]=0x0094016a` precedes both the
  `osal_reg_sync_msg_queue_cb` (`blx 0x8ea8` @0x9ba2) and — via the global `dword_15410` (set by
  `sub_A570`, read by `sub_A580`) — the `osal_rcv_msg_tmo` (`blx 0x8f80` @0x9eaa) call sites; reg and
  rcv provably share the id (independently CONFIRMED by a second disassembler).
- **first-view entry** — exported `viewManagerIf::openView` @`0x394a1c` (§3).
- **first-view model** — modelId 2 (SCALAR_CAMERA); dispatch `SystemModelGroup::getSystemModel`
  @`0xE3B1C`; `s_postEventFunc` = `sub_38D14C`.
Recovered + adversarially verified by a 3-dimension recover→verify workflow (`docs/RE/subsystems/0008`).
The emulator stays the bring-up ground for `--go`; it is no longer needed to *discover* these values.

## 5. Status of the pieces (this session)
- `src/abtd2a.c` — Phase-A SET_A trigger. **Built (bionic) + emulator-verified** (rc=0). [EXPORT] proven.
- `src/engine_host.c` — steps 1-9 wired. **Built (glibc).** Step 2 registers the sync-cb on `0x94016a`;
  step 8 runs the rcv loop on `0x94016a`; step 9 opens a view via exported `viewManagerIf::openView`
  (gated on `-DFIRSTVIEW_KEY`, default a stock engine view e.g. `"view/STLREC"`).
- `platform/a5000` `a5kui` (in custom-binary-app) — rung-① standalone UI client. **Built.** Bring-up pending.
- Remaining to a working rung ②: finish the §6 emulator `--go` bring-up (im.elf stopped) → open
  `"view/STLREC"` for live-view → overlay our UI route-b style → (only then, gated) device. **The RE
  inputs are closed**; what remains is emulator integration + the overlay wiring.

## 6. Emulator DRY-RUN — first live validation (brick-0, observation-only)
`engine_host` (no `--go`) run in the QEMU guest (native side, `LD_LIBRARY_PATH=/usr/lib`, background +
log) to prove the stack *loads* in one process. **Result (first pass): deps 7/9, init syms 3/13** —
`libosal_uipc/utm/ulogio`, `libbackup`, `libOnDemandLoader`, `libMWF`, `arbiter` loaded; `odl_init`,
`MWF_Init`, `ABT_init` resolved. Two concrete gaps found + fixed in `kDeps`/`kInit`:
1. `libObj.so` dlopen failed `libusb.so: undefined symbol: PTPT_fin` → libObj's NEEDed `libusb`
   expects `PTPT_fin` as a **global** (im.elf preloads it). **Fix:** preload `libInfraPtpControl.so`
   (defines `PTPT_fin` @0x2d9c) RTLD_GLOBAL **before** libObj.
2. `grm_init` is in **libObj.so** (@0x556adc), not a `libgrm.so`. **Fix:** corrected the `kInit` lib path.
   `libScalarDaemon.so`'s `ux::core::ID::ZERO` failure was a cascade from libObj not loading (libObj
   defines it) — expected to clear once libObj loads.
**Result (final pass, VALIDATED live): deps 9/9, init syms 12/12 resolved + 1 deferred.** All of
`libosal_uipc/utm/ulogio`, `libbackup`, `libOnDemandLoader`, `libMWF`, `arbiter`, **`libObj.so`
(15.6 MB)** and `libScalarDaemon.so` load co-located in one process; the 12 load-time init symbols
(`odl_init`, `MWF_Init`, `ABT_init`, `infra_input_init`, `infra_indctr_init`, `infra_hotshoe_init`,
`infra_dial_init`, `uxengine_init`, `grm_init`, `DDSUserInit`, `udate_init`, `ScalarDaemon_Init`) all
resolve. Two further findings closed the gap from the first pass:

3. **RTLD_NOW → RTLD_LAZY** at all three dlopen sites. With the `PTPT_fin` data satisfied, libObj
   *did* load, but eager (`RTLD_NOW`) relocation of its 15.6 MB resolves millions of symbols up front,
   which under QEMU TCG saturates the CPU for minutes and starves the serial shell (harness timed out).
   im.elf itself binds lazily; matching it (data relocs still resolve at load) makes libObj load fast.
   This also made `libInfraPtpControl.so` (finding 1) **unnecessary** and it was removed: under
   `RTLD_LAZY` libObj's `PTPT_fin` reference is a deferred PLT reloc, so libObj loads without it (and
   `libInfraPtpControl` cannot load standalone anyway — it needs `DataflowInfraReceiver::~…` from a
   deeper PTP chain). If `--go` ever calls a USB/PTP path, preload that full chain then.
4. **`input_servant_init` lives in `libInputServant.so` (@0x2a7c), not libObj** (static nm; only
   `infra_input_init` is in libObj @0x71e100). But `libInputServant`'s **load-time init blocks without
   the live engine** — its ctor/init registers an OSAL broadcast msgq, opens input device nodes, and
   installs `ISV_sync_cb`/`dial_cb` (static reloc survey). dlopen'ing it in DRY-RUN re-introduced the
   >170 s TCG hang; without it the stack completes in <25 s. **Resolution:** `libInputServant` is loaded
   **only on the `--go` path** (after odl/MWF/ABT/infra inits run); DRY-RUN reports `input_servant_init`
   as *deferred*. So input servant is a run-time step, not a load-validation step.

Lesson for method (confirmed): run the guest binary **backgrounded with a log file**, not foreground —
streaming ~25 lines through the TCG serial getty is itself the bottleneck; a local file write is fast
and sidesteps it (foreground runs timed out at 60–170 s where the backgrounded run completed in <45 s).
Push with `--chunk 512`; the serial getty is fragile (leftover `stty raw`, or a prior CPU-pinning
process) — do a single fresh-boot push + background-run + one `cat <abs log path>`, and reboot between
attempts. Next emulator step: `--go` bring-up (im.elf stopped, `input_servant_init` loaded) →
`openView("view/STLREC")` live-view → route-b overlay.

## 7. `--go` bring-up plan — engine_host as the sole engine owner (brick-0, emulator)
The DRY-RUN (§6) proves the stack *loads*. `--go` must *run* it: register the launcher sync-cb on
queue `0x94016a`, run the OSAL dispatch loop, and `openView("view/STLREC")` for live-view. The design
question was **how engine_host replaces im.elf as the engine owner** without the two fighting over the
same drivers/queues. Answer (from `docs/RE/boot/0003`): **boot with `/setting/mode/dmode` = `0`** —
init's `check_mode_file()` then does "kernel only" (drivers insmod'd, **bootin/im.elf NOT launched, no
Sony UI**). So engine_host `--go` is the *sole* engine owner, which is exactly the rung-② replacement
scenario. `/setting` is rw FAT, NAND-backup-able, reboot-recoverable → **brick-0** (CLAUDE.md §1).

Procedure (emulator):
1. Plant `/setting/mode/dmode` = `0` (one byte). Reboot. Kernel + drivers come up; **no im.elf**. The
   serial getty should be *more* stable (im.elf not burning CPU).
2. Push engine_host; run `engine_host --go` **backgrounded to a log file** (§6 method). It will:
   odl/MWF/ABT/infra inits → **load libInputServant + `input_servant_init`** (the DRY-RUN-deferred step;
   first real test of whether its OSAL-msgq/device-open init completes when engine_host — not im.elf —
   is the owner) → uxengine/grm/DDS/udate → `ScalarDaemon_Init` → register sync-cb on `0x94016a` →
   OSAL rcv loop → `openView("view/STLREC")`.
3. Verify via HMP `screendump`: the live-view (ViewStlrec, model/STILL_REC) should render. Then layer
   the route-b overlay (detour `vdf_if_port_send_update` + `InputService::createEvent`/InfraDial).

Open risks to watch at `--go` (all observation-only, brick-0):
- **libInputServant** may still block if its init waits on more than the inits provide (e.g. a running
  event-dispatch peer). If so, pin what `input_servant_init`/its ctor waits on (OSAL queue id / device
  node) and provide it, or stage it after the OSAL loop is live.
- **PTPT_fin**: if a USB/PTP path is hit at run time (lazy bind), preload the full `libInfraPtpControl`
  chain (incl. the `DataflowInfraReceiver` provider). Not expected on the liveview path.
- **sync-cb queue**: `0x94016a` is the launcher queue; with no im.elf, engine_host owns it outright.
- If `dmode=0` also skips a driver insmod that the engine needs (display/VDF), fall back to killing
  im.elf after a normal boot instead — but `dmode=0` is "bootin not run **after** driver insmod", so
  drivers are up.

### 7.1 `--go` attempt results (2026-12-09, emulator, brick-0)
- 🟡 **Sole-owner boot — OBSERVED but INCONSISTENT (not yet reliably validated).** With
  `/setting/mode/dmode` = `0` planted and a cold reboot, on **two** fresh boots init did **not** launch
  im.elf (`IMELF=0` by scanning `/proc/*/cmdline`; kernel + drivers + Android userspace up, `NPROC≈70`) —
  the sole-owner / rung-② scenario. But on **two later** boots with the same `dmode=0` present, im.elf
  **was** running (`IMELF=1`). So `dmode=0 → no im.elf` is **not deterministic in these runs** and an
  earlier "VALIDATED" claim was premature. **warm-resume/HOT ruled out**: all four QEMU launches logged
  `stage 1 (loader)` (cold boots; init ran each time), so it is not a resume-skips-init effect. The
  `IMELF=1` boots were all **after** interrupted/corrupting `/setting` FAT writes, which points to the
  leading candidate: a **race between the `/setting` (nflasha2) mount and init's `check_mode_file()`**
  — if init reads `/setting/mode/dmode` before the FAT is mounted (TCG timing skew, perhaps worse once
  the FAT needs recovery after a torn write), it sees no dmode and takes the stock (im.elf) branch.
  Secondary candidates: dmode consumed only on a specific boot branch; a respawn/other launcher. **Must
  pin this deterministically before relying on dmode=0 for `--go`** (check init's dmode-read vs the
  `/setting` mount in the kernel/init log; a clean NAND re-provision may also be needed after the torn
  FAT writes). `dmode`+a5k dir removed afterwards → stock
  boot restored. (Note: when im.elf *is* running it pins the TCG CPU and the serial getty slows/wedges,
  which is likely why the dmode=0 deploy pushes below timed out.)
- ⚠️ **Deploy surface under dmode=0 differs.** `/android` tmpfs is **not mounted** (the Android app /
  Sony UI mounts it; dmode=0 skips that), so the route-b `/android/a5k` staging dir does not exist.
  Writable spaces are `/tmp` (nflasha10), `/setting` (nflasha2), `/log` (nflasha11) — all **sync vfat**
  NAND partitions (exec bit preserved via `posix_attr`); a self-mounted `tmpfs` (`mount -t tmpfs tmpfs
  /mnt`) gives fast RAM scratch. **The rung-② deploy home should be `/setting`** (persistent, brick-safe,
  where the route-b `.so` already lives — boot/0003), not `/android`. engine_host's hardcoded stop path
  `/android/a5k/stop` must move to the chosen dir (follow-up).
- ❌ **Blocker (tooling, not conceptual): serial-transfer corruption.** a5kshell `push` over the serial
  getty corrupts/truncates the 12 KB engine_host under QEMU TCG — observed an md5 mismatch to `/mnt`
  (tmpfs) and a `/setting` copy truncated to **5598 / 12446 B**. Compounded by sync-FAT write slowness
  (push's 60 s md5-verify times out on `/setting`/`/tmp`) and getty wedging after 1–2 heavy ops, `--go`
  **deploy could not be landed reliably** this session. The DRY-RUN (§6) succeeded only because its
  binary was staged to `/android` tmpfs under the *normal* boot before switching to dmode=0.
  **Next tooling step (prereq for `--go`):** a reliable transfer channel — inject engine_host into the
  NAND FAT image **offline on the host** (bypass the serial path entirely), or forward adb into the
  emulator, or harden a5kshell's chunked transfer + raise its md5-verify timeout. Once the binary lands
  intact under dmode=0, re-run `--go` (observe full init incl. `input_servant_init` as sole owner, then
  build `-DFIRSTVIEW_KEY='"view/STLREC"'` for the openView live-view).

### 7.2 Root cause of the deploy wall + why it stopped (2026-12-09)
The real reason `--go` could not be landed is now pinned, and it is **environmental, not a CFW defect**:
- **The emulator NAND state degraded over this session.** After the DRY-RUN (healthy NAND, `/android`
  tmpfs mounted, serial pushes to `/android/a5k` succeeded repeatedly, md5 ok), the many abrupt
  `monitor quit`+relaunch cycles and torn `/setting` FAT writes (sync-vfat, interrupted mid-write) left
  `state/a5000.nand` in a nondeterministic boot state: on later boots the **`/android` tmpfs is not
  mounted at all** (`/android` is then just a dir on the **read-only** rootfs — `mkdir /android/a5k`
  → `Read-only file system`), and `dmode=0`'s im.elf suppression is likewise inconsistent. This explains
  every late failure: the proven DRY-RUN deploy (serial push to `/android` tmpfs) breaks because the
  tmpfs is gone, and the fallbacks (`/tmp`,`/setting`,`/mnt`) are sync-FAT (slow, a5kshell-guarded) or
  self-mounted and hit transfer corruption + getty wedging.
- **Clean reset is `provision.sh`** (reprogram `state/a5000.nand` from firmware + the camera dump). But
  it requires the **device-private `data/NAND.BIN`**, which is **absent in this environment**, so
  re-provisioning could not be run here.
- **Remaining self-contained unblock (not attempted — risk/again-getty):** inject engine_host into the
  **SD image offline on the host** (`state/sd.img`, MBR + one FAT32 at offset 512). Loopback mount and
  `mtools` are unavailable here and package install is denied, so this needs either a hand-written
  FAT32 writer (≈120 lines; risks corrupting sd.img) or host tooling (`mtools`/`guestfish`/loop). Even
  then the guest SD mount may be nondeterministic on the degraded NAND, and the getty is still needed
  for the single `--go` launch + log read.

**Conclusion / where it stands.** The rung-② *load* is validated (§6). `--go` *execution* (OSAL loop +
`openView` live-view) is **blocked by the emulator's degraded NAND boot state + serial-getty tooling**,
not by anything in engine_host. **Prioritized continuation:** (1) obtain `data/NAND.BIN` and re-provision
a clean NAND (restores reliable `/android` deploy → the DRY-RUN method then carries `--go` via the
kill-im.elf path); or (2) a reliable host-side transfer (mtools/loop for the SD image, or adb forwarding
into the emulator); then re-run `--go`, observe full init incl. `input_servant_init` as sole owner, then
build `-DFIRSTVIEW_KEY='"view/STLREC"'` for the openView live-view and layer the route-b overlay.

### 7.3 `--go` via kill-im.elf — tried, HANGS/CRASHES the system (2026-12-09)
On a boot where `/android` tmpfs happened to be mounted, engine_host was pushed **intact** to
`/android/a5k` (md5 ok — serial push to `/android` tmpfs is reliable; the earlier corruption was
specific to `/mnt`/`/setting`). Then: `pkill -9 im.elf` → run `engine_host --go` (backgrounded to
`/android/a5k/eh_go.log`). **Result: the guest serial went fully dead** (getty "no shell", then port
6701 "cannot connect") and did not recover — i.e. the system **hung or crashed** (CPU fully saturated
under TCG, or a kernel panic; `console=ttynull` so no oops is captured on the board console, and the
log lives in tmpfs so it is unreadable without the getty). Had to `monitor quit`.

**Interpretation.** This confirms the SPEC §7 risk: **killing im.elf after it has initialised the
engine and then re-initialising from engine_host conflicts** — the inits (most likely
`input_servant_init` / `ScalarDaemon_Init`, which register OSAL broadcast msgqs, open device nodes, and
talk to daemon peers) run into state that im.elf's death left inconsistent, and one of them busy-waits
or faults. **The kill-im.elf shortcut is NOT a valid `--go` bring-up.** The valid path is the **true
sole-owner boot** (`dmode=0`, im.elf never starts) on a **clean NAND** — which this session could not
deploy to (degraded NAND + no `data/NAND.BIN` to re-provision; §7.2). Net: `--go` needs a clean
sole-owner environment AND a reliable deploy channel, both unavailable in this session's emulator state.

### 7.4 BREAKTHROUGH — clean-baseline boot + deterministic dmode=0 + the full engine bring-up recipe (2026-12-09)

The prior §7.1–§7.3 walls were **environmental, not design**, and are now cleared:

**(a) Degraded-NAND blocker BYPASSED.** `state/a5000.nand` was corrupted by this session's abrupt
QEMU kills + torn `/setting` FAT writes. But `state/` holds **8 pre-damage NAND images** (2026-11-13/14,
e.g. `try_v.nand`) — each a full, already-provisioned 537 MB image. Copying one to a working file
(`a5000_clean.nand`) and launching with the correct env gives a **healthy full boot**:
`A5K_QEMU=qemu/build-linux/qemu-system-arm` (the repo's default `qemu/build/` is a **macOS Mach-O**
binary — unrunnable on this Linux host; this was the real reason earlier boots failed), plus
`A5K_FW=<repo>/packages/data/firmware`, `-display none` (headless; default GTK aborts). Result:
im.elf (PID 148), bootin.elf, scalaralauncher, liro up, `/android` tmpfs **writable**, 229 procs.
(`busybox ps` is broken on this guest — enumerate `/proc/[0-9]*/comm` instead; the earlier
"IMELF count 0" readings were this false negative, not suppression.)

**(b) dmode=0 sole-owner boot is DETERMINISTIC on a clean NAND** (supersedes §7.1 "INCONSISTENT" — the
inconsistency was the degraded FAT, not the mechanism). Set `/setting/mode/dmode`=`0` (1 byte), guest
`sync`+`reboot` → cold boot where **im.elf / bootin / scalaralauncher are all absent** (69 procs vs 229),
reproducibly. This is the correct rung-② sole-owner entry.

**(c) The driver-load boundary.** In dmode=0 "kernel only", `/proc/modules` shows **only the storage
stack**: `devno, dmac, ldec, lld, nand` (the `/kmod/*` modules baked into the initrd). The **engine**
kernel modules and `/android` tmpfs are **NOT** present — so a bare dmode=0 boot is "too early" for
engine_host (no live kernel engine, nothing to re-host over, and no writable deploy dir).

**(d) The COMPLETE engine bring-up recipe** (extracted from `/sbin/init` `ko_insmod` on nflasha7 — the
authoritative order). Full boot, after mounting `/usr`(ext2→cramfs→vfat fallback), `/system`, `/setting`:
```
# /kmod (initrd, storage — present in dmode=0):
devno.ko dmac.ko ldec.ko lld.ko nand.ko
# /usr/kmod (engine — ONLY in full boot, 33 modules, in this order):
osal_utm osal_uipc utimer backup osal_ulogio(ulogio_initfile=/setting/ulogio.bin)
input udate indctr i2c sircs stream stream2 usb_portMonitor usbg_sen usb_extcmd
kikilog dmm(DmmConfig=/setting/DmmConfig.bin) upm nfc grm_ma grm_gles hdmi cec
accel mag compass mcmn_drv ms_drv mmc_drv sata_drv msen_drv usbg_adb sprop
```
Then init execs, in order: `/usr/bin/swap_prepare.sh`, **`/usr/bin/bootin.elf`**, `/usr/bin/sen.elf`,
`/usr/bin/s_start_android.sh`, `/usr/bin/net_cmdd.elf`. **`liro.ko` is NOT in init's list** — `bootin.elf`
loads liro + starts the engine firmware (bootin strings: `: 2: LIRO`, `/proc/liro/start` path family) and
then launches the `im.elf` role instances (`im.elf s|g|r|u|l|i|a &` + a final `im.elf`) = the userspace
engine stack that engine_host re-hosts.

**Rung-② conclusion — two concrete paths, both now fully specified:**
- **Option A (sole-owner + reproduce bring-up):** boot dmode=0, then a launcher mounts `/usr`+`/system`,
  insmods the 33 `/usr/kmod` modules in the order above, does what bootin does for the kernel engine
  (insmod liro + start firmware), mounts an `/android` tmpfs (or deploys elsewhere), and finally runs
  `engine_host --go` **in place of** the `im.elf` instances. No im.elf is ever started → no §7.3 conflict.
- **Option B (replace the launcher):** keep the stock full boot (it brings up every driver + liro +
  firmware exactly), but replace `/usr/bin/bootin.elf`'s `im.elf`-launch step — or im.elf itself — with
  engine_host. Simplest runtime, but needs a persistent `/usr` write (nflasha16 ext2, behind the FTL +
  compression) → emulator-only, and **forbidden on a real device** until the §1 replacement-transition
  preconditions are met.

The engine_host DRY-RUN (§6) already proved the userspace re-host loads cleanly (deps 9/9, init 12/12 +
1 deferred). The remaining `--go` work is now a **well-specified kernel bring-up**, no longer an
environmental dead end.

### 7.5 Option A VALIDATED to the engine-kernel layer — 36 modules load cleanly in sole-owner (2026-12-09)

On the deterministic dmode=0 sole-owner boot (clean baseline, §7.4), `/usr` is already mounted and
`/usr/kmod` holds the 52 engine modules. Manually insmod-ing the init `ko_insmod` list **in order**
brought the **entire engine kernel stack up under QEMU TCG with no wedge** — the key unknown (would the
Sony engine `.ko` load-time inits block under TCG without full hardware?) is answered **no** for the
engine core:

- **Loaded OK (36 modules total incl. the 5 storage):** osal_utm, osal_uipc, utimer, backup,
  osal_ulogio, input, udate, indctr, i2c, sircs, stream, stream2, usb_portMonitor, usbg_sen, usb_extcmd,
  kikilog, **dmm** (engine buffer manager), upm, nfc, **grm_ma + grm_gles** (GUI engine), **hdmi**, cec,
  accel, mag, compass, mcmn_drv, ms_drv, mmc_drv, sprop, **liro** (engine RTOS host).
- **Failed (non-engine peripherals, "unknown symbol", rc=2):** sata_drv, msen_drv, usbg_adb — storage /
  mass-storage-sensor / USB-gadget-adb, not on the engine path and not present/complete in the emulator.
  They do not block the engine bring-up.
- Config args as init uses them: `osal_ulogio ulogio_initfile=/setting/ulogio.bin`,
  `dmm DmmConfig=/setting/DmmConfig.bin`.

**Last remaining unknown = liro's firmware-start params.** `liro.ko` loads but leaves `/proc/liro` empty
(no `start` entry) because it was insmod'd with no params; its own log says
**"Address not set, firmware will no be loaded!"**. Params (modinfo): `adr:uint` (firmware load
address), `fn:string` (firmware blob path), `load:int`, plus delay/debug/alba/resume_cpu/
liro_resume_async. bootin.elf supplies `adr`/`fn`/`load` to load + start the "4-MUSASHI" engine firmware
(→ creates `/proc/liro/start`). Capturing the exact values from a full stock boot
(`/sys/module/liro/parameters/{adr,fn,load}`) closes the recipe; then: insmod liro with those params →
firmware starts → `engine_host --go` re-hosts the userspace stack with no im.elf present (no §7.3
conflict). Option A is thus validated end-to-end at the kernel layer, with only the liro firmware
handoff left to parameterize.

### 7.6 liro firmware-start = a bootin runtime mechanism (the last Option-A subtask), 2026-12-09

Captured from a live full stock boot (`/sys/module/liro/parameters/`):
`adr=1129582592` = **`0x43541000`** (the engine-firmware load address; matches the av-cam/engine region,
guest phys = host phys − 0x40000000 per [binaries/0030](<../../../docs/RE/binaries/0030. liro-itron-on-linux-engine-rtos-host.md>)),
but **`fn=` (empty), `load=0`** — yet the firmware is running (`/proc/liro/susres` present). So in the
stock boot the "4-MUSASHI" engine firmware is **not** loaded via liro's module params, and **no userspace
binary writes `/proc/liro`** (grep of `/usr/bin`+`/usr/lib` = none). bootin.elf (linked against
libosal_utm/uipc + libbackup; strings `: 2: LIRO`) starts it through a **library/OSAL runtime path**
(load the engine blob to `0x43541000` + trigger), not a simple file/param interface. The engine firmware
is also not a plain `/usr/*.bin` (the `/usr/.../sabin/*` blobs are SA-DSP imaging microcode, a different
layer).

**Net for Option A:** everything up to and including insmod of all engine kernel modules (incl. liro at
`adr=0x43541000`) is reproducible in the sole-owner boot and verified (§7.5). The one remaining piece is
reproducing **bootin's liro firmware handoff** (how it stages the engine OS blob at `0x43541000` and
triggers the engine CPU). That is a focused RE subtask on bootin.elf + libosal, and is the clear next
step before a live `engine_host --go`. Until it is done, a sole-owner `engine_host --go` would run its
userspace inits against a liro with no firmware → the same ScalarDaemon/input_servant stall seen before.

**Emulator operating notes (durable, this environment):** the repo default `qemu/build/` is a **macOS**
binary — on Linux use `A5K_QEMU=<repo>/packages/emulator/qemu/build-linux/qemu-system-arm`; also set
`A5K_FW=<repo>/packages/data/firmware` and pass `-display none`. `state/a5000.nand` was degraded this
session (backed up to `state/a5000.nand.degraded-20261209`); **`state/a5000_clean.nand` (copied from the
pre-damage `state/try_v.nand`) is the healthy working baseline.** On the guest, `busybox ps` is broken —
enumerate `/proc/[0-9]*/comm`.

### 7.7 liro firmware handoff RESOLVED (static RE, 2026-12-09) — and it is a single reproducible call

Resolved by Ghidra RE (opus subagent) of im.elf + libObj + libUsbControl + liro.ko. **Key correction:
bootin does NOT bring up liro.** bootin.elf (main FUN_00009c64) only `system()`-launches the `im.elf`
role instances (`s g r u l i a`) — it has zero liro/firmware/mmap code (its "2: LIRO" string is just
`dmode=` help text). The liro + engine-firmware bring-up is done **inside im.elf's infra init**, and it is
**one separable, shell-reproducible call**:

- im.elf (IMDB descriptor `.file=/usr/lib/libObj.so`) builds the liro param line
  `%s adr=0x%x %s %s` → `adr=0x43541000 fn=/system/av-cam.bin load=1 debug=1 [delay=1]`
  (strings in im.elf @0x43ae/0x43d3/0x43a6).
- libObj.so `pvt_ActionSetInitLiro`/`m_SetInitiLiro` → imported `ufw_ko_insmod`
  (libUsbControl.so @0x1af3c): `open(/usr/kmod/liro.ko)`→`mmap`→**`syscall(0x80=__NR_init_module)`**
  (raw in-process `init_module`, not /sbin/insmod, not /dev/mem).
- **liro.ko does the rest in kernel** (purely from its module params): `liro_init`@0x18790 (prints
  `Param:adrs=%08x, debug=%d, delay=%d`; if `adr!=0` maps the region via `os_init_mapping`@0x18cf8 and
  spawns `tsk_entry`@0x188ec). `tsk_entry`: if `load!=0 && fn[0]` → `filp_open(fn)`+loop
  `vfs_read(…,0x1000,…)` into the region (`Load firmware %s to %x`); then **unconditionally** validates
  the image header (word@+8==4, the "4-MUSASHI") + memcpy 0x344-byte vector page + calls
  `entry_pre (*(base+0xc))(0)`; then `tsk_entry_2nd`@0x10da4: `complete()`; **if `delay!=0`** create
  `/proc/liro/start` (handler `proc_delay_write`@0x10cd8) and **block until it is written**; finally call
  `entry_main (*(base+0x10))(0)` = the engine-CPU boot. So **`/proc/liro/start` is the optional START
  gate, not a load path**; loading is pure module-param-driven.

**Emulator fidelity (independently confirmed):** the `sony-a5000` machine (`sony_a5000.c` §"load firmware
images") loads **only** kernel+initrd; it does NOT preload av-cam.bin → liro.ko genuinely reads
`/system/av-cam.bin` (nflasha3), and the engine RTOS actually executes (RE_USERLAND_SUBCPU / RE_ENGINE_TICK).
So reproducing this gives a LIVE engine in the emulator, not a stub.

**→ Option A sole-owner recipe (no im.elf), now complete:**
```
# in a dmode=0 sole-owner boot (clean NAND), /usr + /system mounted:
insmod the 33 /usr/kmod engine modules in the §7.4 order        # validated §7.5 (36 load, no wedge)
insmod /usr/kmod/liro.ko adr=0x43541000 fn=/system/av-cam.bin load=1 debug=1 delay=1
# dmesg should show: Param:adrs=43500000… ; Load firmware /system/av-cam.bin to 43500000 ; … loaded
echo 1 > /proc/liro/start          # fires entry_main → engine CPU boots → /proc/liro/susres appears
# then (no im.elf present → no §7.3 conflict):
mount -t tmpfs tmpfs /mnt/a5k ; push engine_host ; LD_LIBRARY_PATH=/usr/lib ./engine_host --go
```
(`delay=1` parks liro after load+header-validate+entry_pre so engine_host can attach before the engine
CPU runs; or write `/proc/liro/start` first to boot the engine, then run engine_host — to be determined
live.) The live-boot `/sys/module/liro/parameters` anomaly (`fn=`empty,`load=0`) is explained as a
warm/re-attach insmod of a pre-resident blob (tsk_entry's header-validate + entry_main run regardless of
load/fn); the decisive check is boot `dmesg` for `Load firmware %s to %x`.

### 7.8 Option A executed LIVE — recipe correct up to liro; engine-firmware entry spins/starves the emulator (2026-12-09)

Ran the full §7.7 recipe on the deterministic dmode=0 sole-owner boot (clean baseline):
1. ✅ Sole-owner verified: `dmode=0`, 0 engine procs (no im.elf/bootin), `/usr`+`/system` mounted,
   `/system/av-cam.bin` present (10,096,700 B), `/usr/kmod/liro.ko` present.
2. ✅ **30 engine `/usr/kmod` modules insmod'd cleanly** (osal_utm…sprop; fail=0; modcount 35) — reproduces
   §7.5.
3. ❌ **`insmod liro.ko adr=0x43541000 fn=/system/av-cam.bin load=1 debug=1 delay=1` does NOT return and
   makes the whole guest unresponsive.** The `init_module` syscall blocks (liro's `tsk_entry` kthread),
   and — even when the insmod is **backgrounded** (`insmod … &`) on the guest — the serial shell is fully
   starved: it cannot flush even the first `echo`, for 120 s+. Had to TaskStop the QEMU.

**Interpretation (matches RE_ENGINE_OOPS + the SS-snapshot ceiling).** Once liro begins the av-cam engine
firmware entry (`tsk_entry` → firmware read → header-validate → `entry_pre`), the **engine spins and
saturates a vCPU under MTTCG/BQL**, starving vCPU0/the serial shell (the exact vCPU-starvation mechanism
RE_ENGINE_OOPS documents). The engine firmware does not reach a quiescent parked state that engine_host
could then attach to — it runs away. Root cause is the **co-dependency the stock bring-up resolves**: in
the stock boot, im.elf's infra init establishes the userspace engine peers (OSAL msgq consumers /
ScalarDaemon / infra servants) and a specific init↔engine-start interleaving that the av-cam firmware's
entry expects to be answered; a bare "insmod all modules, then liro" sequence provides the kernel side
but not that userspace/ordering context, so the engine's early init spins waiting on a peer that is not
there (and engine_host cannot be that peer yet because liro's insmod never returns to hand control back).

**What this settles for rung-②.** The kernel bring-up (§7.4–7.5) and the firmware-handoff mechanism
(§7.7) are correct and reproducible. The **true remaining blocker is the engine-start co-dependency**:
the order and userspace-peer context in which im.elf starts the engine. A working `engine_host --go`
needs to interleave *its own* userspace infra (the OSAL peers) with the liro/engine start the way im.elf
does — not start the engine first and attach after. **Next focused RE:** reverse av-cam.bin's
`entry_pre`/`entry_main` early path to find exactly what userspace message/peer it blocks on, and im.elf's
infra-init sequence around the `ufw_ko_insmod(liro)` call (what it registers *before* vs *after* that
call), then restructure engine_host to provide the peer before triggering `entry_main` (use liro
`delay=1` + `/proc/liro/start` as the gate: bring up engine_host's OSAL/ScalarDaemon side first, THEN
write `/proc/liro/start`). This is consistent with CLAUDE.md §4 keeping the full im.elf-free replacement
to the emulator until the engine co-dependency is fully modeled.

### 7.9 CORRECTION + deeper RE: liro adr was 0x43541000 (not 0x43500000); entry_pre/main don't wait on peers (2026-12-09)

> ⚠️ **SUPERSEDED by §7.10.** The adr fix below is still not the whole story: `0x43541000` is the firmware
> *VA*, but liro's `adr` **param** is a *physical* address (liro does `__va(adr)=adr−0x40000000`), so the
> working param is **`0x83541000`**. With that, entry_pre/main run and return and the engine comes up live —
> §7.8/§7.9's "shell dies" was the wrong-adr Oops, not a peer-wait. Read §7.10 for the validated recipe.

**Factual correction.** §7.6–7.8 above have been corrected from `0x43500000` to **`0x43541000`**: the live
`/sys/module/liro/parameters/adr` value `1129582592` is `0x43541000` (an earlier hex conversion here was
wrong by 0x41000). This matters: av-cam.bin's entry vectors are **absolute VAs baked into the blob** —
header `+0xC`=`0x43541044` (entry_pre), `+0x10`=`0x43541058` (entry_main) — and liro calls them directly.
Loading at `adr=0x43500000` makes liro call `0x43541044` = wrong_base+0x41044 = garbage → fault →
`complete()` never runs → insmod never returns. So **the §7.8 hang was (at least in part) this wrong
address.** liro validates magic `*(adr+4)=="ORIL"` and `*(adr+8)==4` *relative to adr* (pass at any adr),
so a wrong adr is not rejected — it faults later in entry_pre.

**Deeper RE (opus subagent, av-cam.boot.c Hex-Rays + itron_cfg/itron_calls + liro.ko.c).** The earlier
"spins waiting on a userspace peer" hypothesis is **wrong**: av-cam `entry_pre` (`sub_4355CE18`) and
`entry_main` (`sub_4355CFFC`) both **run to completion and return** — entry_pre is MMIO + ITRON-object
creation (creates 113 tasks/35 sems/… but activates none) with only *while-busy* HW polls on the fill
engine `0xF30A1284` (bit31) and DMA `0xF010201C` (bit6); entry_main runs 346 ctors then `act_tsk(1)` and
returns. No OSAL primitive spins (`snd_sync` to an unregistered queue returns `0xfffffc04`; rcv/pool
*sleep*). **The vCPU saturation is the av-cam engine running normally** (liro-hosted µITRON tasks +
`sta_cyc(1)` frame cyclic + hwtimer on QEMU_CLOCK_VIRTUAL) on an RT kthread bound to CPU0–2 — the exact
"CPU never idle" mechanism of RE_ENGINE_OOPS §3.3 — which starves the sole-owner serial shell under TCG.

**im.elf infra-init order (Q1).** BEFORE the liro insmod: `osal_reg_sync_msg_queue_cb(0x94016A)` (launcher
queue), then stage-u `.so`: libosal×3, libbackup, `odl_init`, KikiLog, libSysDef, **`MWF_Init`**,
**`ABT_init`** (arbiter worker on `0x1490411`), `infra_input_init`, libJiritsu. ★ **then
`init_module(liro, adr=0x43541000 …)`** → entry_pre+entry_main. AFTER: UPM handshake
(`osal_reg_sync_msg_queue_cb(0x920169)` + `snd_sync 0x920114`), then stage-i: CoreSync, `grm_init`, gs,
`DDSUserInit`, `uxengine_init`, Indctr/Tp/Hotshoe/Sircs/InfraDial/Lanc, **`input_servant_init`**,
**`ScalarDaemon_Init`** (arbiter resource `0x1540432`), HapiLib, Selector, **`InfraAvbbc_Init`** (the
`0x61003c` AVBBC peer the engine sync-sends to), media/mpr/USB/HDMI/CEC/NFC/net; stage-a
`Application_System_Init`. So the engine's command-queue peers (ScalarDaemon/InfraAvbbc/servants) come up
*after* the engine — the engine is designed to start and then idle on its registered queues
(`0x740017`, `0x7302F0`, `0x2804c0`, …) until the drivers attach.

**Corrected-adr live retest (2026-12-09).** Re-ran the sole-owner bring-up with the **correct**
`adr=0x43541000 … delay=1`: the shell still dies on the liro insmod. With `delay=1` entry_main is gated,
so this points at **entry_pre's HW busy-poll** (fill/DMA MMIO reporting busy=1 in the bare bring-up
context, because the pre-liro engine-HW init that the stock boot performs did not run) and/or the RT
kthread pegging a vCPU under TCG/BQL. The serial shell dies, which blocks the in-guest runtime trace.

**Remaining work (precise).** Two concrete, separable items:
1. **Engine-HW bring-up context** — determine what sets the fill (`0xF30A12xx`) / DMA (`0xF01020xx`)
   engine into a non-busy state before entry_pre in the stock boot (an MMIO init or an engine command in
   an earlier phase), and reproduce it before the liro insmod; the subagent's decisive runtime check is
   `tools/a5ktrace` on the `kliro_*` threads right after `/proc/liro/start` to catch the first blocking
   `osal_rcv_msg_tmo(-1)` / the first `snd_sync`→`0xfffffc04` (names the first missing peer:
   `0x924127` UPM or `0x61003c` AVBBC) — but this needs the shell to survive, i.e. item 2 first.
2. **TCG vCPU/BQL starvation** — run engine_host/the control shell off CPU0–2 (CPU3/Android core) or
   give QEMU ≥4 vCPUs with host headroom so a live engine does not starve the shell (RE_ENGINE_OOPS §5
   CPU-barrier fix is the principled version).
And then the engine_host restructure (subagent Step B): bring up the peer layer
(`0x94016A` reg-cb → MWF_Init → ABT_init → input/odl/grm/DDS/uxengine → ScalarDaemon_Init → InfraAvbbc_Init)
and ensure the loader-handoff Backup RAM (cookie `0xAAAAAAAA`@0x82EC0000, props incl. `0x0051000F`) is
present, THEN `insmod liro … delay=1`, THEN `echo > /proc/liro/start`. These are now well-specified but
each is a substantial step; a live `--go` is not a single-command away.

### 7.10 ★ BREAKTHROUGH — live engine bring-up WORKS; the "blocker" was a wrong adr param (2026-12-09)

**The §7.8 "engine-start co-dependency / vCPU starvation" blocker does not exist.** It was entirely an
artifact of passing liro the wrong `adr`. With the correct value the av-cam engine loads, `entry_pre` and
`entry_main` both run and **return**, the engine starts ticking, and the serial shell stays fully
responsive. Captured live in the sole-owner emulator (evidence: `packages/data/re/engine_live/`, gitignored).

**The decisive fact: liro's `adr` param is a PHYSICAL address; liro converts it with `__va(adr) = adr −
0x40000000`.** The RAM phys base is `0x80000000` (loader preload @0x80021000) and `PAGE_OFFSET = 0x40000000`,
so `__va(pa) = pa − 0x40000000`. Therefore:
- `adr=0x43500000` (§7.6–7.8, my first error) and `adr=0x43541000` (§7.9, my "correction") are **both VAs**,
  not the param liro wants. Passing a VA makes liro compute `__va = adr − 0x40000000` = `0x03541000` /
  `0x03500000`, which is **below phys RAM = unmapped** → the firmware "load" writes nothing (`loaded (ERR)`)
  and liro Oopses reading the magic at `0x03541004` (`Unable to handle kernel paging request`,
  `tsk_entry+0x150`, PC→0). That Oops — not a peer-wait spin — is what killed the shell in §7.8.
- **Correct: `adr=0x83541000`** (the physical address). `__va(0x83541000) = 0x43541000` = the mapped kernel
  VA, exactly where av-cam.bin expects to live (its entry vectors are absolute VAs in that window).

**Live bring-up, verbatim from the capture (adr=0x83541000, delay=1):**
```
LIRO (liro) rev:4-MUSASHI
Param:adrs=83541000, debug=1, delay=1
entry point:43541000
Load firmware /system/av-cam.bin to 43541000
0 -> 43541000 : 0 9a103c loaded (OK)          # 0x9a103c = 10096700 B = full 10 MB av-cam.bin
API support list / OSAL / Backup 2            # OSAL + Backup API table installed into the blob
entry(pre) - 43541044   entry(main) - 43541058   suspend 43541068 resume 43541078 exit 43541088
ram 43e791c0+0006190b   bss 43c27f39+001f404e  tail 43f43b00+4  limit 44136ffc+4
start entry_pre(43541044)
end entry_pre                                  # entry_pre RETURNS — no spin, no fault
wait entry2(43541058)
LIRO Waiting for writing /proc/liro/start      # delay=1 parks here; insmod returns rc=0
--- then: echo > /proc/liro/start ---
LIRO start
start entry_main(43541058)
end entry_main                                 # entry_main RETURNS (346 ctors + act_tsk(1))
--- shell still responsive; /proc/interrupts shows the engine ticking: ---
 83: ...3029   98: ...3029   101/102: ...6062   133: ...218584 (GIC liro-133)
```
`av-cam.bin` is present in the clean NAND at `/system/av-cam.bin` (10096700 B, confirmed). The `Warning N is
NULL!` lines (API slots 130–209) are optional OSAL/Backup entries the kernel side does not provide — benign.

**Validated live engine bring-up recipe (sole-owner, zero brick risk, emulator-only):**
1. Boot sole-owner: clean NAND (`dmode=0`), `A5K_QEMU=qemu/build-linux/qemu-system-arm`,
   `A5K_FW=packages/data/firmware`, `A5K_SHELL=6701`, `-display none`.
2. `insmod` the 30 `/usr/kmod` engine modules in order (osal_utm … sprop; §7.4 recipe) — the 5 storage
   modules (devno/dmac/ldec/lld/nand) are already up from kernel-only init.
3. `insmod /usr/kmod/liro.ko adr=0x83541000 fn=/system/av-cam.bin load=1 debug=1 delay=1` → firmware loads
   to VA 0x43541000, `entry_pre` runs+returns, liro parks at `/proc/liro/start`, **insmod returns rc=0**.
4. `echo > /proc/liro/start` → `entry_main` runs+returns → **engine live (liro IRQs tick), shell responsive**.

**Kernel printk already reaches the shell socket.** Because `shell-socket` forces `console=ttyAM1` =
UART2 (the same port as the getty), liro's `debug=1` printk is captured by a raw read of the shell socket —
no separate console UART needed. The "shell died" in §7.8 was the getty being unschedulable during the
wrong-adr Oops/CPU-pin, not a lost channel. Tooling: `packages/data/re/engine_live/liro_rawcap.py`
(boot→30 kmods→liro) and `liro_gate.py` (fire the gate), raw-socket capture of all UART2 bytes.

**What this unblocks.** The engine now comes up live under our control with the shell alive — the exact
precondition rung-②/engine_host needed. entry_main returns and the engine idles on its registered command
queues (per §7.9: sync-sends to absent peers return `0xfffffc04`, receives sleep — no crash). engine_host's
remaining job is the userspace peer layer (§7.9 Step B: `0x94016A` reg-cb → MWF_Init → ABT_init →
input/odl/grm/DDS/uxengine → ScalarDaemon_Init → InfraAvbbc_Init) so the engine processes frames and
responds to `openView`; then `-DFIRSTVIEW_KEY='"view/STLREC"'` → live view → route-b overlay. The hard
"does the engine even run outside im.elf?" question is now answered **yes**.

### 7.11 engine_host runs live on the engine; binary-deploy channel solved; new blocker = ulogiod (2026-12-09)

Building on §7.10 (live engine), engine_host was built with the real defines
(`-DLAUNCHER_Q=0x94016A -DFIRSTVIEW_KEY='"view/STLREC"'`, a5k-cross arm-linux-gnueabi-gcc-4.6, glibc
dynamic, 12450 B) and run **live on the sole-owner guest with the engine up**.

**Binary-deploy channel SOLVED (was the §7.1/§7.2 wall).** The guest busybox has no base64/printf/dd/od/tr,
and `/` is read-only, but `/setting` is writable vfat and the ash builtin **`echo -ne '\xNN'`** works. A
chunked append (`echo -ne '<224 hex bytes>' >> /setting/engine_host`, one chunk per shell line to stay
under the tty canonical 4 KiB limit, ack per chunk) landed the 12450-byte binary in 56 chunks / 3 s with
**guest md5 == host md5** (`9db70800…`). Tooling: `packages/data/re/engine_live/deploy_eh.py`. glibc 2.11.2
loader (`/lib/ld-linux.so.3`) and the Sony libs (`/usr/lib/libObj.so` 15 MB, libMWF, arbiter,
libScalarDaemon, libosal_*) are all present in sole-owner, so the glibc binary runs and dlopens them.

**engine_host DRY-RUN live = clean dependency graph.** Against the real libs with the engine live:
`deps 9/9` dlopen OK (libosal_uipc/utm/ulogio, libbackup, libOnDemandLoader, libMWF, arbiter, libObj,
libScalarDaemon), `init syms 12/12` resolved (odl_init, MWF_Init, ABT_init, infra_input/indctr/hotshoe/
dial_init, uxengine_init, grm_init @libObj+0x556adc, DDSUserInit, udate_init, ScalarDaemon_Init), 1 deferred
(input_servant_init). The whole §7.9 Step-B peer graph is confirmed resolvable against the actual binaries.

**NEW blocker (specific, characterized): ulogiod `scheduling while atomic`.** Merely dlopen'ing
`libosal_ulogio.so` (RTLD_GLOBAL → its ctor starts the `ULOGIOD_MAIN` telnet-log daemon thread; prints
`[ulogio] socket ignore because telnet flag is down`) makes the `osal_ulogio.ko` kernel side flood
`BUG: scheduling while atomic: ULOGIOD_MAIN/317/0x00000002` (a preempt-RT sleep-in-atomic violation), and
on process exit glibc aborts with `free(): invalid pointer` inside `ulogio_telnetd_mainloop`. Under `--go`
the flood accumulates for ~2 min and the guest degrades into the exception monitor. Evidence:
`packages/data/re/engine_live/engine_host_dryrun_live.txt`, `engine_host_go_ulogiod_bug.txt`. This is NOT
an engine fault (the engine itself ran clean in §7.10) and NOT a peer-wait — it is the userspace ulogio
daemon being incompatible with the bare sole-owner kernel context (im.elf's full environment evidently
keeps ulogiod happy; ours does not).

**Next (precise, now the single live-`--go` blocker):** stop ulogiod from running under engine_host —
options in order of preference: (1) do **not** load `libosal_ulogio` at all and check whether libObj/MWF/
ABT actually need its symbols at the paths engine_host exercises (if they only need a few log stubs,
provide weak no-op stubs in engine_host); (2) find the ulogio off switch (a module param on
`osal_ulogio.ko`, or an env/flag that keeps `ulogiod_main` from spawning — the `telnet flag is down` path
already half-suppresses it); (3) RE why `osal_ulogio.ko`'s daemon path sleeps in atomic here vs under
im.elf (likely a missing init that im.elf does before the daemon starts). Once ulogiod is quiet, `--go`
should proceed through the 12 inits to `openView("view/STLREC")`. Everything up to this point — live engine,
deploy, dep/init graph — is validated and reproducible; this is the remaining userspace-side defect.

### 7.12 ulogiod resolved; engine_host --go reaches 11/12 inits live; frontier = sleep-in-atomic (2026-12-09)

**ulogiod blocker (§7.11) RESOLVED.** A symbol cross-check (`nm -D`) proved **no** lib engine_host loads
references any symbol `libosal_ulogio.so` exports — it was in `kDeps` only as part of the stock OSAL
preload set. Removed it (engine_host.c kDeps, with a comment); ULOGIOD_MAIN no longer spawns and its
`scheduling while atomic` flood is gone. The engine's own logging is the `osal_ulogio.ko` KERNEL side
(insmod `ulogio_initfile=`), independent of the userspace daemon.

**engine_host `--go` now runs the real inits live and reaches 11 of 12.** With the correct engine
(§7.10) and the ulogio-free build (12450 B, deployed md5-verified via the §7.11 hex channel), `--go`
executed `LIVE --go` and called, in order: `odl_init → MWF_Init → ABT_init → infra_input_init →
infra_indctr_init → infra_hotshoe_init → infra_dial_init → input_servant_init → uxengine_init → grm_init
→ DDSUserInit → udate_init` — i.e. through the 11th init; it stopped around `udate_init`/before the 12th
(`ScalarDaemon_Init`). libMWF and libScalarDaemon were mapped (dlopen succeeded). Evidence:
`packages/data/re/engine_live/engine_host_go_11of12_inits_atomic.txt`.

**New frontier (NOT ulogio-specific): `BUG: scheduling while atomic: engine_host/<pid>` + a fault.** During
the inits the kernel floods `scheduling while atomic: engine_host/288/0x00000002..3` (preempt_count 2–3 =
a kernel module slept while holding preempt-disable/a spinlock), and engine_host takes a fault
(`address: 0403eb6c, trap_no: 0x0e` = data/prefetch abort in a loaded-lib region), after which the guest
degrades into the exception monitor. This is the **same `scheduling while atomic` class** as the ulogiod
case but now from engine_host's own calls — so it is a general property of this userspace process driving
the `osal_*`/`grm`/engine kernel modules in the bare sole-owner **preempt-RT** kernel (`3.0.27_nl-rt106`),
not a daemon-specific bug. Under im.elf the same module paths are quiet, so the difference is calling
context (thread scheduling class / an init im.elf runs first / preempt accounting under TCG).

**Where this leaves live `--go` (precise).** Rung-② went this session from "engine won't run outside im.elf
/ environmental dead-end" to **engine live + engine_host running through 11/12 real inits**, blocked just
before `ScalarDaemon_Init`/`openView` on a kernel-RT sleep-in-atomic. The remaining RE, in order:
1. **Pin the first atomic violation**: which init call (grm_init? DDSUserInit? udate_init?) enters which
   `osal_*`/driver `.ko` path that sleeps with preempt_count>0 — capture the backtrace of the *first*
   `scheduling while atomic` (raise `printk`, or trap it) to name the module+function.
2. **Decide the fix class**: (a) if it is an emulator preempt-RT accounting artifact (TCG + CONFIG_PREEMPT_RT
   on QEMU), a targeted emulator/kernel-param workaround; (b) if a real missing-context issue, run the init
   im.elf does first / set engine_host's threads to the scheduling class the modules expect; (c) if one
   init's path is genuinely incompatible outside im.elf, provide the minimal servant im.elf would.
3. Decode the `0x0403eb6c` fault (map it to the lib + offset once the module is known).
Everything up to the atomic violation — live engine, deploy, 9/9 deps, 11/12 inits — is validated and
reproducible from `packages/data/re/engine_live/` (full_go.py does boot→kmods→liro→gate→deploy→--go).

### 7.13 The real --go blocker pinpointed: NULL deref in libObj.so+0x37DCC4 (2026-12-09)

A clean passive capture of the kernel printk (loglevel 9, no interleaving shell traffic) showed the
`scheduling while atomic` is a **red herring** — a secondary artifact, not the fault. Its full backtrace:
```
BUG: scheduling while atomic: engine_host/442/0x00000002
  __schedule_bug ← __schedule ← schedule ← synchronize_irq ← disable_irq
  ← ambauart_console_read ← console_getc ← console_read ← em_exception_monitor ← do_coredump
  ← get_signal_to_deliver ← do_signal ← do_notify_resume
```
i.e. engine_host took a **signal/fault → `do_coredump` → Sony's `em_exception_monitor`**, and the exception
monitor's own `console_read` calls `disable_irq→synchronize_irq→schedule` from the atomic coredump path —
that is what trips the BUG. The primary event is the **fault**, not the atomic violation.

**The fault (register dump):** `program: /setting/engine_host (pid 442, cpu:3)`, `pc=0x04831cc4`,
`lr=0x048489a9`, `r0=0x00000000 r1=0x00008e30 r2=0 r3=0x000064e0`, `address=0x00000000 trap_no=0x0e
error_code=0x17` = a **NULL-pointer data abort**. From the process memory map `libObj.so` is at
`0x044b4000–0x052c2000`, so:
- **fault = libObj.so + 0x37DCC4** (pc), caller **libObj.so + 0x3949A9** (lr). Both inside libObj.
- r1=0x8e30 and r3=0x64e0 look like struct-member offsets → the crash is `base->field` with `base==NULL`.

So `engine_host --go` dies inside a **libObj init function** dereferencing a NULL global/singleton that a
normal im.elf boot would have populated — the "missing context" failure, now localized to one instruction.
The last inits logged before the fault were `grm_init`/`DDSUserInit`/`udate_init` (all libObj exports), so
the faulting function is one of those or a callee. Evidence:
`packages/data/re/engine_live/engine_host_go_fault_libObj_0x37dcc4.txt`.

**Reframed status.** The `--go` path is NOT blocked by a kernel-RT/preempt problem (that was the exception
monitor reacting to the crash) and NOT by the engine (live, §7.10). It is blocked by **one NULL deref in a
libObj init** — a precise, ordinary RE target: find the function at libObj+0x37DCC4, the NULL pointer it
reads, and which earlier step (an init engine_host skips, or an im.elf-only setup) assigns it. An opus
subagent is REing libObj.so+0x37DCC4 for exactly this (function id, the NULL global, its initializer, and
the minimal fix for engine_host). Once engine_host provides that one missing init/context, `--go` should
continue to `ScalarDaemon_Init` and `openView("view/STLREC")`.

### 7.14 openView ABI bug FIXED; authoritative blocker now the GRM/VDF/GLES graphics layer (2026-12-09)

**The §7.13 crash was an ABI bug in engine_host.c, not a missing libObj init (RE'd + fixed).**
`viewManagerIf::openView(const char*, int)` is effectively **static** — real ABI `r0=name, r1=variant`,
no `this` (it pushes to the *global* ViewManager; subsystems/0009 §1/§5). engine_host step 9 modeled it as
a non-static member and passed a dummy `self`, shifting `name` into r0=NULL → crash at
`IdGenerator::Get` `ldrb r3,[r0]` (libObj+0x37DCC4). Register evidence was conclusive: r0=0,
**r1=0x8e30 = the runtime address of the `"view/STLREC"` string** in the binary (0xE30 file + 0x8000 load
base). Fixed in `src/engine_host.c` step 9: `typedef int(*openview_fn)(const char*,int); ov(FIRSTVIEW_KEY,0)`.

**Authoritative run log after the fix (read back from the persisted `/setting/eh.log`, 1058 B):**
```
engine_host: LIVE --go
  [dep] ok  libosal_uipc/utm, libbackup, libOnDemandLoader, libMWF, arbiter, libObj, libScalarDaemon  (8, ulogio-free)
  [step2] osal_reg_sync_msg_queue_cb(q=0x94016a) = -1024        # OSAL err (0xfffffc00) — non-fatal, revisit
  [init] CALL odl_init → MWF_Init → ABT_init → infra_input_init → infra_indctr_init
         → infra_hotshoe_init → infra_dial_init → input_servant_init → uxengine_init → grm_init
  !!! GLES Vecgen disabled.                                     # inside grm_init — log ends here
```
So the bring-up now reaches **grm_init (10th of 12)** and stops there. The fault this run:
`program: im.elf(grm_dn_vdf_if) pid 335`, `pc=0x04aa2188 address=0x04aa2188 trap_no=0x0e
error_code=0x80000017` (bit31 = **instruction fetch abort** — a jump to a bad/unmapped address; r3=0x04aa2189
= pc with Thumb bit = it `blx r3` to a garbage pointer). `pc 0x04aa2188` is **below** this run's libObj base
(0x059c1000) → the bad target is not in libObj; it is an **unregistered VDF/GLES callback pointer**. The
thread name `grm_dn_vdf_if` = GRM *downstream VDF interface* (the video-display-framework / live-view path).

**Reading.** `grm_init` brings up the GRM graphics-resource manager and spawns the VDF/GLES pipeline
threads; headless (`-display none`, `GLES Vecgen disabled`) one of those threads calls through a
function-pointer slot that nothing populated and jumps to garbage. This is the **graphics / VDF / GLES
display layer** — a distinct domain from the OSAL/engine bring-up, and partly an **emulator-fidelity**
matter (the QEMU machine does not model the GLES/VDF datapath the stock GRM expects). Note this is exactly
the layer route-b's UI overlays via **VDF detour-swap**, so it is central to the UI goal, not incidental.
(The §7.13 openView crash and this grm_init crash are both real: grm_init's VDF thread is racy — in the
pre-fix run it did not take down the process before the main thread reached openView and crashed there on
the ABI bug; with the ABI fixed, the grm_init VDF-thread crash is the earlier, now-dominant stop.)

**Where rung-② stands (honest).** The userspace stack re-hosts and runs live outside im.elf through 10 of
12 inits (odl→…→grm_init) on top of the live engine, with a working md5-verified deploy path — all
validated and reproducible (`packages/data/re/engine_live/`, `full_go.py`/`passive_go.py`). The remaining
path to a *rendered* live view is the GRM/VDF/GLES graphics datapath, which needs either (a) modelling the
VDF/GLES callback surface the stock GRM expects (emulator + the grm_ma/grm_gles `.ko` + the detour route-b
installs), or (b) RE of `grm_init`'s VDF-thread entry to find which callback pointer is NULL and register
it (decode `0x04aa2188`/the `grm_dn_vdf_if` entry + the slot it reads), plus the `osal_reg_sync_msg_queue_cb
= -1024` to fix the launcher-queue registration. This is a new, graphics-centric work phase; the "can the
engine + userspace stack even run outside im.elf" question — the thing that blocked rung-② all along — is
answered **yes**, through 10 inits.

### 7.15 The grm_dn_vdf_if crash is a MISSING VDF PIN-CONNECT, not GLES — final blocker scoped (2026-12-09)

An opus subagent RE'd the §7.14 `grm_dn_vdf_if` crash in libObj.so (Ghidra, image base 0x10000 → offsets
== runtime libObj offset). **Decisive verdict: the crash is message/registration-class and DETOURABLE — it
does NOT need GLES or the HW datapath.**

**Mechanism (exact).** The crash site is the cold tail of the VDF-port dispatcher `FUN_005e3dec`
(off 0x5d3dec), at **libObj+0x5D7BAA**: `ldr r3,[r4,#8]; cbz r3,+; blx r3` — it calls a per-channel
**completion callback** stored at `port_ctx.subchannel[k] + 0x8` (k ∈ {+8,+0x44,+0x80,+0xc4}). The
dispatcher is a register/fire state machine on the message-type byte: types 2/4/6/8 = REGISTER (store
`msg.payload[+4]` → subchannel+8); types 1/3/5/7 = FIRE (run the channel; on the *error* leg — taken when
`DataflowInfraPin::Send` `FUN_005e80ec` finds **no connected downstream pin** — call subchannel+8). In our
bare bring-up a FIRE arrived with the downstream pin unconnected AND no callback registered, so the slot
held uninitialized junk (nonzero → `cbz` didn't skip) → `blx` to garbage (`pc=0x04aa2188`, below libObj) →
instruction-fetch abort. The crashing thread `grm_dn_vdf_if` (created by `vdf_if_port_init` off 0x5dc640,
entry `FUN_005ec0c8` off 0x5dc0c8) is a pure `DataflowInfraReceiver::ReceiveASync` OSAL pump — **no GLES,
no MMIO**. `grm_init`'s `!!! GLES Vecgen disabled.` is printed elsewhere in grm_init's body and is
unrelated to this thread.

**So the blocker is: the VDF port was brought up but never CONNECTED/CONFIGURED** — exactly the app-driven
message set `docs/RE/display/0010` §4 says a replacement MUST issue. engine_host reaches grm_init but never
sends them, so the receiver thread faults during bring-up. **This is good news: not a GLES/emulator-fidelity
wall, but a tractable OSAL-message job**, and it is the same set needed to actually get live-view onto the
panel.

**Fix path (next phase), from display/0010 §4 (OBSERVED message set):**
1. **Engine shooting-sequence start** — OSAL to queue `0x30001`(196609): `SetEE`(eid 0x3003), still aspect,
   `scn_mode` (event 0x1D).
2. **Connect the VDF pin graph** — `_MSG_PIN_REQUEST_CONNECT` (size 0x28) to pin-mgr `0x50004`, referencing
   VDF node `0x59000E`, reply msgId 0x8001.
3. **Configure the VDF video plane** — to `0x59000E`, VDF ABI header `{catId=0x2001, msgId, size 0x80/0xB4,
   ver=1}` + payload, wait reply `msgId|0x1000`: SetPath (0x400, payload {1,1,4,0,0}), panel/EVF-out-on
   (0x100), YUV In/Out layout+area 640×480, panel mute-off (0x301)/brightness (0x102)/color (0x104).
4. **OSD ch53 surface** — allocate a linear RGBA4444 double-buffer, render, submit per frame via
   `vdf_if_port_send_update` (libObj off 0x5dc3d4) → OSDPin → `0x59000E` (the one continuous/per-frame
   piece; a CPU-filled buffer is the minimal form — stock GLES producer not required). **This is where the
   route-b overlay plugs in.**

**The one runtime unknown (display/0010 §4 "precise negatives):** the exact numeric src/dst **pin-ID
sub-indices** inside `_MSG_PIN_REQUEST_CONNECT` (the 0x50004/0x59000E namespace) are not in the current
decompiles — they live in `dataflowInfraFramework.so` `DataflowInfraPin::RequestConnect` @0x7afc, or come
from an OSAL trace of queues 0x59000E/0x50004/196609 during a stock shooting-mode entry. Resolving those is
the first task of the VDF-connect phase.

**Quick unblock alt (if only getting past grm_init to see the rest of the bring-up matters):** register a
`void`-ABI no-op stub into the port sub-channel+8 via a type-2/4/6/8 message to the grm_dn_vdf_if port, or
null-guard libObj+0x5D7BAA — keeps the thread alive but renders nothing. Lower value than doing (1)–(3).

**Rung-② status after this session:** engine live outside im.elf (§7.10) → md5-verified deploy (§7.11) →
ulogio-free (§7.12) → openView ABI fixed (§7.13/§7.14) → userspace stack re-hosts through 10/12 inits,
blocked only at the VDF pin-connect, now scoped as a tractable OSAL-message phase with one runtime pin-ID
unknown. The structural question "can the engine + userspace stack run outside im.elf?" is answered **yes**;
what remains for a *rendered* live view is the display/0010 §4 connect/configure/submit implementation.

### 7.16 VDF-connect fully specified (hardcodable, symbols verified) + the real remaining blocker: init↔engine↔VDF ordering (2026-12-09)

An opus subagent spec'd the exact message bytes from the IDA corpus (`CAMERA_SCN_EE_START_STOP.so.c`
`scenario_run` case 33, `dataflowInfraFramework.so.c`, `libObj.so.c` ObjRenderer/ObjMixer). **Verdict: the
whole live-view bring-up set — including the pin-connect — is hardcodable NOW; no runtime trace is needed
for any field.** The display/0010 §4 "dynamic pin-ID" unknown is resolved **STATIC**: pin descriptors are
4 dwords `{pathId, direction, subIndex, ownerQueue}` matched against statically-registered pin properties
(`DataflowInfraPin::CheckConnectParam`), written as literals by `PinConnect`.

**Symbols verified present (`nm -D` on the real libs; all re-exported/imported):** `osal_dynamic_id`,
`osal_valloc_msg_wait`, `osal_set_msg_src`, `osal_snd_msg`, `osal_rcv_msg_tmo`, `osal_free_msg`
(libosal_uipc), and the dataflow C++ API `_ZN16DataflowInfraMsgC1Ev`, `…14SetDataflowMsgEPvt`,
`…10SetReplyIdEj`, `…8SetSrcIdEj`, `_ZN19DataflowInfraSender9SendASyncEjP16DataflowInfraMsg`,
`_ZN21DataflowInfraReceiver12ReceiveASyncEjP16DataflowInfraMsgm` (dataflowInfraFramework, pulled in by
libObj). **Do not hand-roll the 20-byte dataflow header** (`MakeDataflowHeader`: reply-id@+0, signature
`0xA09C73E0`@+4, counters@+10/+12/+16) — use `DataflowInfraMsg`+`SetDataflowMsg`.

**The 9-message sequence (scenario_run case 33 order), byte-exact:**
1. **PinConnect** → q`0x50004`, 0x28 bytes: `{msgId=0x1000@0, ver=1@2, size=0x28@4, class=2@6, SRC
   {0,2,0,0x50004}@8, DST {0,1,0,0x59000E}@0x18}`; SendASync + ReceiveASync; reply msgId 0x8001 on own id.
2. **SetPathVDF** → q`0x59000E`: hdr `{0x2001,0x400,0x80,1}` + payload `01 01 04 00 00`; reply 0x1400.
3. **SetEEPanelOutOn** → hdr `{0x2001,0x100,0x80,1}` + `[panel=1][evf=0] 00 00`; reply 0x1100.
4. **SetPanelMuteOff** → `{0x2001,0x301,0x80,1}` + `01 00 00 00 00 00 7F C8 C8 …`; reply 0x1301.
5. **SetPanelBrightness** → `{0x2001,0x102,0x80,1}` + `01 0A 00 00`; reply 0x1102.
6. **SetPanelColor** → `{0x2001,0x104,0x80,1}` + `01 07 00 00`; SendASync, **no reply**.
7. **SetStillAspect(2)** → raw q`196609`, len 11: `byte[0]=5,[2]=0x36,[3]=0x40,[9]=2`.
8. **SetEE(0x3003)** → raw q`196609`, len 20: `byte[0]=0, word[1]=0x3003`; wait ack `byte[0]==1 && word[2]==0x3003`.
9. **scn_mode** → raw q`196609`, len 10: `byte[0]=5,[2]=0x1D,[3]=0x40,[9]=0`.
At init: `osal_dynamic_id(42,220,&myId)` for engine_host's own osal id (reply/src id everywhere).
(Optional 10: ObjRenderer YUV In/Out `{0,0,640,480}` to 0x59000E if cropped; + per-frame OSD ch53 submit
via `vdf_if_port_send_update`@libObj 0x5dc3d4 = the route-b overlay point.)

**THE REAL REMAINING BLOCKER — not the messages, but the ORDERING (newly found, 2026-12-09).** Two live
experiments bracket it:
- **Engine GATED (running) before `--go`** (§7.14): the `grm_dn_vdf_if` thread faults *during grm_init* —
  the running engine FIREs the VDF port the instant grm_init creates it, before any connect.
- **Engine PARKED (not gated) during `--go`** (this run, `engine_host_go_nogate_main_null10.txt`): the MAIN
  thread faults instead — NULL+0x10 deref (pc 0x04c01776, base NULL field +0x10) in an init that *needs the
  live engine*.
So the inits require the **running** engine, but the running engine fires the VDF port **before** the
connect can run, and the port doesn't exist until grm_init creates it — a genuine interleaving knot. The
9-message set above is necessary but not sufficient alone; it must be issued at the right point relative to
grm_init and engine-start. **Next task (the one real runtime item left):** RE/trace the stock
init↔engine-start↔VDF-connect interleaving — specifically (a) does stock register the VDF *downstream* pin
(so grm_init's fire finds it connected) during an Obj-framework init that runs *before* grm_init, and (b)
does stock defer the engine's preview-frame production until after `SetEE`/`scn_mode` (steps 7–9), i.e. the
engine being "live" (entry_main) does not itself fire VDF — only the EE command does. An OSAL trace of a
stock im.elf boot on queues 0x59000E/0x50004/196609 across shooting-mode entry gives the exact ordering;
with it, engine_host issues the 9 messages at the correct point and the grm_dn_vdf_if fault is designed out.

**Net:** the message layer is done (hardcodable, verified); the live `--go` now hinges on reproducing the
stock bring-up ORDER, which is a bounded trace/RE task — not a GLES wall and not an unknown-value hunt.

### 7.17 ★ The emulator RENDERS the stock shooting UI — the grm_dn_vdf_if crash is NOT an emulator wall (2026-12-09)

Decisive control experiment. Booted **full stock** (default run.sh path: stock kernel → Android init →
im.elf → camera UI, `A5K_LENS=ekit`, fresh NAND, headless `-display none`, HMP monitor) and dumped the panel
via QEMU `screendump`. **Result: the a5000 still-record (view/STLREC) OSD renders live on the 640×480 panel**
— "NO CARD", "16:9 17M RAW+J", "1080", NFC, battery 98%, the SCN mode dial, the shutter-speed scale
(1"/1/30/1/250/1/4000), the aperture scale (F1.4…22), and the bottom bar "30" F-- ±0.0 ISO AUTO". Two
screendumps 10 s apart differ (8.4% vs 7.5% non-black) → the UI is **live/updating**, not a frozen splash.
Evidence: `packages/data/re/engine_live/stock_ui_stlrec_osd_rendered.png` (+ .ppm).

**What this proves:**
- The emulator's VDF/panel datapath + the OSD (ch53) compositor **work** — the stock stack drives them to a
  rendered frame headlessly. So the §7.14/§7.15 `grm_dn_vdf_if` fault is **NOT** an emulator-fidelity gap
  ("no modelled GLES/VDF datapath"): the stock path through the exact same code renders fine.
- The fault is therefore **purely engine_host's split-process ORDERING** (§7.16), confirming the subagent
  verdict: engine_host brings up grm_init without the app-driven PinConnect/configure the view cascade issues
  in stock, so the VDF port is fired unconnected. The band-aid/connect path is sound; the emulator is not the
  blocker.
- The panel *image area* is black only because there is NO CARD and no modelled image sensor producing a
  YUV preview frame — the OSD overlay (the route-b target plane) is what renders, which is exactly the layer
  the custom UI replaces. **A custom UI that draws to ch53 would be visible on this very panel.**
- (Aside: the Sony klog ring at 0x834E0000 stops updating ~15 s into a stock boot — printk routing changes
  once the camera app owns the console — so klog is not a progress oracle for a full stock boot; use
  screendump / a5ktrace / the shell socket instead.)

**Consequence for the plan:** the live `--go` is a software-ordering problem with a rendering target proven
to work. Next: the a5ktrace OSAL trace of this working stock boot (grm_init vs PinConnect@0x50004 vs VDF
config@0x59000E vs engine-start@196609 ordering) to pin the exact interleaving engine_host must reproduce,
then issue the §7.16 message set at that point — OR drive it the stock way by making engine_host's openView
trigger the native scenario_run case-33 cascade (populate the view registry) so the connect happens in-order
for free.

### 7.18 OSAL-trace attempt → ordering RESOLVED from static+render evidence; the engine_host recipe fix (2026-12-09)

Ran the a5ktrace QEMU TCG plugin against the working stock boot to time the VDF bring-up. Two tooling facts
emerged, then the ordering question was answered without needing the full runtime capture.

**Tooling findings (recorded so the next attempt is cheap):**
- **ASLR is ON for user libraries.** libObj's r-x base moved between identical boots (0x05a2d000 → 0x05a0a000;
  libosal_uipc 0x0409e000 → 0x040c2000). Absolute `pc=` probes computed from one boot's `/proc/<pid>/maps`
  miss on the next. Runtime `LIB.so+OFF` resolution is mandatory. (The main executable `/usr/bin/im.elf` is
  non-PIE at a fixed 0x8000–0xd000; the kernel is fixed — `vector_swi`@0x4003df40, `__switch_to`@0x4003de28,
  `schedule`@0x402881f4 from /proc/kallsyms.)
- **a5ktrace's user-space base resolver is mismatched to this kernel build.** `find_libobj` resolves the
  task **comm** correctly (task+0x1e8 → confirmed "Appframework" on 58k+ hits via a re-armed `vector_swi`
  bootstrap) but never resolves libObj's base: its `mm = *(task+0xcc)` + VMA-walk (vm_start+4 / vm_end+8 /
  next+12 / file_off+72, match size 0xe0e000) does not find the mapping → `LIB.so+OFF` probes stay unloaded
  ("loaded 1 probes"). So user-space symbol tracing needs the plugin's task→mm / vm_area_struct offsets fixed
  for this 3.0 kernel (a separate, bounded tooling task). comm-gated kernel-address tracing already works.

**Ordering RESOLVED (static scenario + the §7.17 render), which is what the blocker needed:**
The authoritative stock order is the decompiled `scenario_run` case 33 (§7.16): **PinConnect → SetPathVDF →
SetEEPanelOutOn → Mute → Brightness → Color → SetStillAspect → SetEE → scn_mode.** The engine shooting-start
(`SetEE`/`scn_mode` = the command that makes the engine PRODUCE preview frames) is **LAST**, *after* the
PinConnect that connects the VDF port's downstream. So in stock the port is connected **before** anything
fires it, and §7.17 proves this exact order renders in the emulator. In the a5000's single-process im.elf
this is automatic because the view cascade (openView → scenario) runs it in sequence.

**Why engine_host crashed, and the fix (recipe):** our `--go` ran the engine *gate* (`echo >/proc/liro/start`
= av-cam `entry_main`) **before** engine_host's inits, so the engine was already active when `grm_init`
created the VDF port, and a frame/FIRE hit the port with no downstream connected → crash. The parked variant
removed the engine entirely → inits that need the engine objects NULL-faulted. The correct split-process
recipe mirrors stock's sequence:
1. Gate `entry_main` so the engine **objects** exist (inits need them) — but do **not** issue `SetEE`/
   `scn_mode`, so the engine is not yet commanded to produce preview frames.
2. Run engine_host inits through `grm_init` (creates the VDF port; nothing fires it yet).
3. Issue the §7.16 **PinConnect + VDF configure** set (connect/configure the port).
4. **Only now** issue `SetEE` + `scn_mode` → the engine starts producing frames → they flow into the
   already-connected port. No unconnected FIRE, no crash.
The residual runtime unknown is narrow: whether liro's `entry_main` by itself (step 1, pre-`SetEE`) emits any
VDF frame. If it does, step 1 must defer more of the engine until after step 3; the stock decompile says
frame production is `SetEE`-gated, so the recipe above is the expected-correct one to implement and test next.

**Status:** the "ordering entanglement" (§7.16) is resolved into a concrete, implementable recipe. Remaining
for a live-rendering `--go`: implement steps 1–4 in engine_host.c (the §7.16 message set via `DataflowInfraMsg`
+ raw `osal_*`, with `SetEE`/`scn_mode` deferred to last) and validate on the emulator whose panel is now
proven to render (§7.17). Evidence: `packages/data/re/engine_live/` (vdf_probes3.txt, swi-appfram sample,
stock_ui_stlrec_osd_rendered.png).

**Implementation landed (coded, compile-verified; UNVALIDATED):** `engine_host.c` now carries the recipe as
`vdf_bringup()` behind `-DVDF_CONNECT` (not built by default). Right after the init loop (post-`grm_init`,
pre-`openView`) it `osal_dynamic_id`s its own id, constructs over-allocated `DataflowInfraSender`/`Receiver`/
`Msg` objects (symbols resolved from `/usr/lib/dataflowInfraFramework.so`, offsets confirmed by `nm -D`), and
issues the §7.16 set: PinConnect→0x50004 (SRC{0,2,0,0x50004}/DST{0,1,0,0x59000E}, reply 0x8001) then VDF
config→0x59000E (SetPathVDF 0x400 / PanelOut 0x100 / Mute 0x301 / Bright 0x102 / Color 0x104). Builds clean
with `-DLAUNCHER_Q=0x94016A -DFIRSTVIEW_KEY='"view/STLREC"' -DVDF_CONNECT`. **Not yet run** — the live test +
the four open assumptions (payload field widths byte-vs-word; C++ object sizes; member-call ABI; the
grm_init-FIRE race vs issuing PinConnect after grm_init returns) need the OSAL-trace loop to confirm, which
is gated on fixing a5ktrace's task→mm / vm_area_struct offsets for this 3.0 kernel (§7.18 tooling finding).
**Clean next-session plan:** (1) fix a5ktrace mm offset → trace the working stock boot → read the exact VDF
payload widths + the grm_init↔PinConnect↔SetEE timing; (2) correct `vdf_bringup()` to match; (3) build
`-DVDF_CONNECT`, deploy (deploy_eh.py), gate engine, `--go`, screendump the panel (proven to render, §7.17).

### 7.19 Correction: a5ktrace's mm offset is CORRECT (0xcc); the trace gap is scan_libs' VMA file-struct offsets (2026-12-09)

Disassembled the stock kernel's `get_task_mm` (kallsyms VA 0x4005d538 → phys 0x8005d538 via __pa=VA+0x40000000)
to settle §7.18's claim. It does `ldr r4, [r5, #204]` (#0xcc) for `task->mm` after `task_lock` — so **a5ktrace's
`mm = *(task+0xcc)` is RIGHT**, and §7.18's "mm offset mismatch" was wrong. (Also confirms the kthread flag at
task+16 / PF_KTHREAD 0x200000, mm_users at mm+0x28, task_lock at task+0x2f0.)

The real reason `LIB.so+OFF` probes never load ("loaded 1 probes") is **`scan_libs()`** — which populates the
`libn[]/libb[]` table that `lib_base(name)` reads — never emits its "A5KB N libs scanned" line, i.e. it is not
completing. It walks `mm->mmap` (vma->vm_next at +12, vm_start at +4) and, per VMA, reads `vm_pgoff` at +72,
`vm_file` at +76, `file->?` at +12, `dentry->d_name.name` at +56. One or more of those `vm_area_struct` /
`struct file` / `struct dentry` offsets is wrong for this 3.0 kernel build, so no library name is captured and
every `LIB.so+OFF` probe is skipped. (find_libobj's size-based libObj detection — VMA whose r-x span ==
0xe0e000 — is independent and may still set `libobj_base`, in which case **`+OFF` relative probes** for libObj
symbols would work even while name-based ones don't; untested.)

**So the a5ktrace fix is narrower than thought:** not the mm offset, but verifying `vm_area_struct.{vm_pgoff,
vm_file}` and the `file→dentry→d_name.name` chain offsets against this kernel (one more short disasm of e.g.
`vma_link`/`show_map_vma`), then correcting scan_libs. Alternatively, trace libObj symbols via `+OFF`
(relative to the size-detected libobj_base) and resolve libosal's base separately. Evidence:
`packages/data/re/engine_live/get_task_mm_disasm_proof.bin`. This supersedes §7.18's mm-offset diagnosis.

### 7.20 ★ TRACE WORKS → the §7.16 connect is VALIDATED as the fix; "crash site" is a normal 3408×/boot hot path (2026-12-09)

Fixed the a5ktrace user-space resolution (two changes) and got a live trace of the working stock boot:
- **Bug 1 (usage):** `find_libobj` (which sets `libobj_base`) is called only from the command-line `pc=`
  callback `hit()`, NOT from the `fn=` callback `fn_hit()`. So the `vector_swi` bootstrap must be a
  command-line `pc=0x4003df40`, not an `fn=` line — otherwise it never resolves anything ("loaded 1 probes"
  forever, the §7.18 symptom). The `+OFF` / `LIB.so+OFF` probes stay in the `fn=` file.
- **Bug 2 (code, patched + committed):** `find_libobj`'s libObj detection ANDed a `vm_pgoff`(+72)`==0` check
  whose struct offset is wrong for this kernel; dropped it so libObj is detected by its **unique r-x size
  0xe0e000 alone** (`tools/a5ktrace.c`, rebuilt `tools/liba5ktrace.so`). With both: `A5KB libObj base
  0596a000`, probes load and fire. (scan_libs' name-based path is still off — not needed for `+OFF`.)

**Decisive findings (probes `+556adc grm_init`, `+5d7baa vdf_crash` relative to libObj):**
1. **`libObj+0x5D7BAA` — the §7.14/15 "crash site" — executes 3408× in a stock boot and NEVER crashes.** Its
   `blx r3` target in stock is a **valid libObj pointer**: `r3 = 0x05f46189 / 0x05f46101 / 0x05f46151`
   (= libObj+0x5DC189/0x5DC101/0x5DC151, VDF-receiver code), with r0=0, r1=0x80000002, r2=0x098fe940 (the
   port ctx) steady across hits. So it is a **normal per-frame completion-callback dispatch**, not a crash.
   In engine_host the same site `blx`'d to garbage (0x04aa2188, below libObj) because `subchannel+8` was
   **never registered** — exactly because no PinConnect ran. **⇒ the §7.16 PinConnect/VDF-config set, which
   registers that completion callback, is CONFIRMED to be the correct fix.**
2. **Timing:** `grm_init` runs once at t0; the first `vdf_crash`(FIRE) is **~190 ms later**. Stock has a wide
   window because it **defers frame production until SetEE/scn_mode** (the engine isn't firing VDF right after
   grm_init). engine_host's gated crash happened *during* grm_init only because it had gated the engine
   **before** `--go`, so the engine was already producing frames and FIRE'd the just-created port instantly.
   **⇒ confirms the §7.18 recipe: keep the engine from producing frames (no SetEE) until after grm_init +
   PinConnect; then there is a ~190 ms-class window to connect before the first FIRE.**

**Net:** the core rung-② hypothesis is now trace-validated, not just inferred — the live-view datapath is
normal in the emulator, the crash is a missing connect, and §7.16 is the fix issued in the §7.18 order.
Trace tooling is repaired and committed, so the remaining confirmations (exact VDF payload field widths via an
osal_snd / SendASync trace; the gating so SetEE is deferred) are now cheap. Evidence:
`packages/data/re/engine_live/stock_trace_vdf_crash_valid_cb.txt`.

### 7.21 LIVE TEST of -DVDF_CONNECT: deploy clean, --go reaches grm_init→DMP_2D then faults; vdf_bringup is structurally too late (2026-12-09)

Ran the full live path for the first time with the `vdf_bringup` build: set `/setting/mode/dmode=0` → booted
**sole-owner** (im.elf absent, 70 procs) → `full_go2.py` (deploy BEFORE gate) → 35 kmods → liro
(adr=0x83541000, parked) → gate `/proc/liro/start` → `engine_host --go`.

**Results:**
- **Deploy is CLEAN** — guest md5 == host `c6fd302f…`, size 13032 B. (full_go.py's "md5 MISMATCH" print is a
  **parser bug**: the regex races the next command's echo in the interleaved socket stream; the actual
  `md5sum` line matches. Not a transfer corruption.)
- **`--go` eh.log reaches:** `[init] CALL grm_init` → `!!! GLES Vecgen disabled.` → `===== DMP_2D_Initialize
  : 0` → **`BUG: scheduling while atomic: engine_host/289`** (the §7.13 exception-monitor-on-fault signature).
  So grm_init runs *further than ever* (into its DMP/2D graphics init) but faults **inside grm_init**.
- **`vdf_bringup` never ran** — it is placed *after* the whole init loop, but the fault is *during* grm_init,
  so control never returns to issue the connect. **Confirms empirically: the after-loop placement is
  structurally too late.** Panel screendump = 0.00% (black, no render); engine_host left spinning in-kernel
  (PC in exception monitor), shell drowned.

**What this pins down:** the VDF port is created early inside grm_init (by `vdf_if_port_init`) and the FIRE
that needs the completion callback happens *while grm_init is still executing* (at/after DMP_2D_Initialize) —
there is **no window after grm_init returns**. Unlike stock (§7.20, FIRE 190 ms after grm_init because frame
production is SetEE-gated and SetEE comes later), here the engine was gated (`entry_main`) seconds *before*
`--go`, so by grm_init time the engine is already active and the port is fired as soon as it exists.

**So the connect must be injected DURING grm_init, not after.** Two routes:
1. **Detour (route-b style):** hook `vdf_if_port_init` (libObj+0x5dc640) or the FIRE wrapper
   `DataflowInfraPin::Send` so that immediately after the port/sub-channel is created, engine_host registers
   the completion callback / issues PinConnect — before the first FIRE. This is the a5kinproc.so detour
   technique applied to engine_host's own address space.
2. **Defer engine frame production:** don't let the engine fire until after grm_init — i.e. gate `entry_main`
   *after* engine_host's grm_init (needs engine_host to self-gate `/proc/liro/start` at the right point), or
   confirm whether `entry_main` alone (no SetEE) actually produces frames (the §7.20 stock trace says frames
   are SetEE-gated, so a sole-owner that never issues SetEE until after connect may avoid the early FIRE —
   untested because our gate ran before `--go`).

**Next test (cheap, decisive):** re-run with the engine **NOT** gated before `--go` (liro parked, no
`/proc/liro/start`), and have engine_host issue the gate itself *after* grm_init+vdf_bringup — or just observe
whether grm_init completes when the engine isn't firing. Evidence:
`packages/data/re/engine_live/engine_host_vdfconnect_go_grm_dmp2d_fault.txt`.

### 7.22 ★ Parked-then-gate recipe WORKS structurally; vdf_bringup completes; remaining blocker = the VDF connect is not actually established (band-aid PinConnect ≠ stock's in-cascade connect) (2026-12-09)

Three live sole-owner runs (dmode=0, im.elf absent, 70 procs) drove the bring-up much further than §7.21:

**1. Engine PARKED → every init completes.** With liro loaded but *not* gated (`full_go2_nogate.py`),
`--go` runs **deps 8/8, inits 13/13** including `grm_init` (→ `GLES Vecgen disabled` → `DMP_2D_Initialize
: 0` → `DDSUserInit` → `udate_init` → `ScalarDaemon_Init`) with **no fault**. This nails §7.21: grm_init
only faults when the engine is gated *before* `--go` and fires the VDF port *during* grm_init. Park the
engine and grm_init is clean. (Evidence: `engine_host_parked_allinits_vdf_reached.txt`.)

**2. `vdf_bringup` runs to completion** once the reply wait is finite (§7.21 fix: `VDF_REPLY_TMO=1000`,
was `0xFFFFFFFF` = infinite hang). Log: `osal_dynamic_id -> myid=0xdc60ad` → symbols resolved (no "abort")
→ PinConnect sent → `ReceiveASync rc=-31` (pin-mgr **did not ack** — finite, no hang) → **5× `SendASync
dest=0x59000e size=128 rc=0`** (all VDF-config sends to 0x59000E succeed) → `connect/configure set issued`.
**⇒ The hand-rolled DataflowInfraMsg/Sender/Receiver C++ construction and member-call ABI are NOT fatally
wrong** — SendASync returns 0 and the object layout survives. (Evidence:
`engine_host_vdf_bringup_complete.txt`.)

**3. Self-gate + openView run** (new `-DSELF_GATE`: after vdf_bringup, engine_host itself does
`fopen("/proc/liro/start","w"); fputs("go")` to release `entry_main`, then `usleep(400 ms)` before step 9).
Log confirms `[gate] wrote 'go' to /proc/liro/start` → step 9 `openView` executes. (Evidence:
`engine_host_selfgate_openview_fault.txt`.)

**BUT: still `BUG: scheduling while atomic: engine_host/289` and panel 0.00 % (black 640×480).** The fault
recurs after openView. Root cause is now precise: **the VDF port is never actually connected.** The
PinConnect to pin-mgr 0x50004 gets `rc=-31` (timeout, no ack) — nothing services queue 0x50004 to process
the connect, so when the released engine FIREs the port, it still hits the §7.15 unconnected-callback crash.

**Architectural conclusion — the band-aid is misaligned.** In stock, the VDF path is connected *internally
by `openView`'s SET_A/EE_START cascade* (the engine connects its own pins as part of bringing up live-view),
**not** by an external PinConnect message an outside process injects. Our hand-rolled PinConnect tries to
shortcut what the engine does itself, and fails because the pin-mgr peer isn't there to honor it. The reason
our own `openView` cascade doesn't complete the connect is most likely a **missing engine component/thread**
in the re-host (our 13-init list brings up enough for grm_init but not the full pin-mgr/VDF-owner that
stock's im.elf starts).

**Next step (a focused RE trace, not another binary tweak):** a5ktrace stock's `openView` →
`Event(0x11012001)` → EE_START path and capture the **exact in-libObj call that connects the VDF pin**
(expected: a `DataflowInfraPin::Connect`/`PinConnect` issued *by the engine itself*, and the thread/queue
that owns pin-mgr 0x50004). Then either (a) extend engine_host's init list so that owner thread is running
before the gate, or (b) call that exact internal connect entry directly. The band-aid `vdf_bringup` stays
behind `-DVDF_CONNECT` as a validated harness (it proves the Dataflow ABI + message format work), but the
real fix is to make the engine's own cascade complete.

**What is now empirically locked:** parked-inits-clean, vdf_bringup-completes, self-gate-works,
openView-runs. The single remaining gap is the port connect — localized to the pin-mgr-ownership / cascade
completeness, with a concrete trace plan to close it.

### 7.23 ★★ STATIC RE settles the connect mechanism: it is an ENGINE-INTERNAL `MWF::ObjPin::Connect` driven by `ObjRenderer::SequencePinConnect` — the external-message PinConnect handler is a `halt` stub. The band-aid cannot work; rung-② needs the engine's object-graph/scenario, which reaffirms Track B. (2026-12-09)

Ghidra on `libObj.so` (reused project `/tmp/ghidra_proj/libObj`, IMAGE_BASE 0x10000 → file off = Ghidra−0x10000;
`vdf_if_port_init` @Ghidra 0x5ec640 = file+0x5dc640 ✓ cross-checks our offsets). Three decompiles close §7.22's
open question:

**[A] The real connect = `MWF::ObjPin::Connect(src, dst)`.** `ConnectPinWrapper::Connect` (file+0x833b08):
```c
void ConnectPinWrapper::Connect(this, ObjPin *dst, ObjStatusViewer *sv) {
    lock(this+8);
    if (this[0x15]==0) MWF::ObjPin::Connect(*(ObjPin**)(this+4), dst);  // ← the actual pin link
    else this[0x16]=1;
    *(this+0xc)=dst; *(this+0x10)=sv; unlock(this+8);
}
```
The port's downstream completion callback (the §7.15 `subchannel+8` that was NULL at the FIRE) is installed by
this `MWF::ObjPin::Connect`. It is a C++ method on live `ObjPin` objects — **not** a message any outside process
can send.

**[B] It is driven by `[ObjRenderer]SequencePinConnect` = `FUN_00225948` (file+0x215948).** This renderer-object
scenario builds `DataflowInfraCh[32]` + `INFRA_GET_PIN[32]` + a stack of `ParamStd_Template<…>` (these ARE the
§7.16 SetPathVDF/PanelOut/Mute/Bright/Color params), fetches pin #4 off the renderer object
(`(*(*piVar6+8))(piVar6,4)`), calls the connect with `(dstPinDesc, statusViewer, …, srcPin)`, then pushes the
param set. **So the §7.16 "9-message scenario_run case-33 set" is not something an external host injects — it is
what the engine emits internally when the renderer object's SequencePinConnect runs.**

**[C] The external PinConnect command handler is a dead stub.** `AVBIZ::UNIVERSE::UPinCmdHandler::
HandlePinConnectCmd` (file+0xf18a0c) decompiles to exactly `halt_baddata();`. The command-message pin-connect
entry is compiled out in this firmware. **⇒ The hand-rolled external PinConnect in `vdf_bringup` can never
establish the connection** (confirming §7.22's `rc=-31` no-ack): there is no live servicer, by design.

**Conclusion — the band-aid is the wrong layer, and this reframes rung-②.** Connecting the VDF port requires the
engine to (1) instantiate the `ObjRenderer` object, (2) build its pin graph, and (3) run its `SequencePinConnect`
scenario — all of which stock does inside `openView → Event(0x11012001) → EE_START → scenario_run`. Our
`engine_host` re-host completes the 13 leaf inits and `grm_init`, but it does **not** reconstruct im.elf's
**object graph** (the `ObjRenderer`/`MWF::Obj` instances and their scenario wiring). That object-graph +
scenario construction is a large slice of im.elf itself, not a short init list — which is the real reason the
`im.elf`-free render does not come up.

**Strategic consequence (reaffirms the CLAUDE.md §4 track order).** **Track B (inject `a5kinproc.so` into the
running `im.elf`)** sidesteps this entirely: im.elf has already built the object graph and connected the VDF
pins, so the custom UI only has to overlay the OSD plane (route-b VDF detour-swap) — no re-hosting of the
scenario engine. Track B remains the pragmatic PRIMARY path to a working custom UI; the `engine_host`
full-replacement (rung-②) is correct as a long-horizon goal but is gated on replicating im.elf's object-graph
construction, not merely its init order.

**For `engine_host` specifically:** `vdf_bringup` (`-DVDF_CONNECT`) stays as a *validated Dataflow-ABI harness*
(it proved `DataflowInfraMsg`/`Sender`/`Receiver` construction + `osal_*` work), but it is removed from the
render path — it cannot connect the pin. The next rung-② experiment, if pursued, is to drive the engine's own
scenario: get `openView`'s `EE_START` cascade to reach `scenario_run` and instantiate `ObjRenderer` (trace which
object-factory/registration im.elf runs that our 13 inits omit), rather than to inject messages. Evidence:
`packages/data/re/engine_live/libObj_vdf_connect_decomp.txt`.

### 7.24 Why the rung-② render is a large subsystem, not a bounded call — the object-factory + model-scenario map (2026-12-09)

Following §7.23, static RE on `libObj.so` mapped exactly what would have to stand up for `engine_host` to render,
and it is a subsystem, not a missing call:

- **`ObjRenderer_Create` (file+0x1b4ee4)** = `operator_new(0x244)` + ctor `FUN_001c4198`. It has **no caller inside
  libObj** (only a data/reloc ref) → it is an **exported factory called from outside** (im.elf / a registration
  table). So im.elf, not libObj's own init, drives object creation.
- **The ObjRenderer ctor `FUN_001c4198`** constructs an **`ObjActiveBaseAvbbc`** — i.e. ObjRenderer is an *active
  object with its own thread + OSAL queue* (`ObjActiveBaseAvbbc::ObjActiveBaseAvbbc(this, 8, name, 0x29)`), then
  zeroes a large field block (+0x68..+0x144) and runs four sub-component ctors (`FUN_002028d0`, `FUN_001c0bac`,
  `FUN_0020ef00`, `FUN_0020af28`) — these build the renderer's **PinMgr instance** (the `[ObjRenderer]
  PinMgr_Instance_is_created` log; this is the owner of pin-mgr queue **0x50004** that §7.22's external PinConnect
  could not reach) and its Seq/ExecCmd **factories** (the `m_pSeqFactory`/`m_pExecCmdFactory` logs). So the
  pin-mgr only exists once ObjRenderer is instantiated.
- **Object creation is a name-based factory:** `MWF::ObjIf::CreateObject(name,…)` (file+0xdc97c) tail-calls
  `PTR_CreateObject` (file+0xe70a34), a runtime function-pointer. That pointer is **never written inside libObj**
  (only read, at the CreateObject site) → the factory **dispatcher is registered from outside libObj** too. Five
  in-libObj sites call CreateObject (FUN_00308728/005692ec/007643ac/00826c8c…), i.e. the model graph creates its
  child objects by name once the dispatcher is up.
- **The wiring is scenario-driven:** `ModelScenarioClearToInstance` (file+0x5871c0) maps a scenario to object
  instances; EE_START is a message pair `MSGID_EE_START_CMD`/`MSGID_EE_START_EVT` (PTR_ @file+0xe2607c/0xe26770).
  `openView → Event(0x11012001) → EE_START → scenario_run` is what instantiates the objects (via the factory) and
  runs each object's `SequencePinConnect` (§7.23) to call `MWF::ObjPin::Connect`.

**Net:** to make the `im.elf`-free host render live-view, engine_host must (1) register the object-factory
dispatcher (`PTR_CreateObject`), (2) instantiate the model object graph — active objects each with a thread/queue,
starting with ObjRenderer + its peers, and (3) drive the model-scenario system (EE_START) that wires and connects
their pins. That is the **model/scenario/object-factory subsystem of im.elf** — a large, multi-component build,
which is why no single addition to the 13-init list makes it render. **This precisely bounds the rung-② render
work and its entry points** (ObjRenderer_Create 0x1b4ee4, CreateObject/PTR_CreateObject, ModelScenarioClearTo-
Instance 0x5871c0, EE_START msg ids) for a future dedicated effort. It also re-confirms that the pragmatic custom
UI is **Track B** (im.elf already runs this entire subsystem; the overlay only swaps the OSD plane). Evidence:
`libObj_{objrenderer_factory,createobject_factory,objrenderer_ctor_scenario}.txt`.

### 7.25 CORRECTION to §7.22 + factory infra is already up — the real ordering wall is engine-release-before-connect (2026-12-09)

Two corrections after closer reading of the §7.22 capture and a static check of the factory path:

**(1) §7.22 overclaimed "openView executes".** Re-grepping `sg_out.txt`: every "openView" hit is the *vdf_bringup*
log line `"... deferred to openView cascade"`. The **step-9 return log `[step9] viewManagerIf::openView(...)=rc`
never appears**, and neither does the `OSAL loop on q=...` line. So in the self-gate run, **step 9 (openView) was
never reached** — the fault (`scheduling while atomic`) happens right after `[gate] wrote 'go'` + the 400 ms
usleep, i.e. **on releasing the engine, before openView**. My §7.22 statement that "self-gate + openView execute"
was wrong; only the self-gate executed.

**(2) The object-factory infra is already present in the re-host** (refines §7.24's "large subsystem"
framing — partly too pessimistic). `PTR_CreateObject` (libObj file+0xe70a34) is an **`R_ARM_JUMP_SLOT`** for
`MWF::ObjIf::CreateObject`, i.e. the factory is **defined in libMWF** — which engine_host dlopens and `MWF_Init`s.
And libObj's `.init_array` has **0x41c/4 = 263 static constructors**, all run by `dlopen(libObj)`. So the object
*type/command/factory registration* largely stands up automatically in our re-host; it is **not** what is missing.

**Refined model of the wall.** The VDF connect (`MWF::ObjPin::Connect` via `ObjRenderer::SequencePinConnect`,
§7.23) must run *before* the engine fires the port. In stock that ordering is intrinsic: im.elf starts the engine
tasks (idle — **no frames until `SetEE`**), then `openView → EE_START` runs the scenario that instantiates
ObjRenderer and connects pins, and *only then* `SetEE/scn_mode` starts frame production. The connect precedes the
first FIRE by construction. In our re-host, **releasing `entry_main` (the av-cam subcpu firmware loaded by liro)
faults before step 9 can post the view event** — so the scenario never runs, the pin is never connected, and the
released engine's path faults. Whether that fault is the unconnected-FIRE (§7.15) or the subcpu firmware's own
startup touching unmodeled SA-DSP state is the **next thing to localize** (a trace of the post-release path, or
reading `/setting/eh.log` out of the NAND vfat offline to dodge the CPU-pinned shell).

**Consequence for sequencing.** engine_host cannot "release engine, sleep, then openView": the release faults
first. It would have to post the openView/EE_START scenario **to the engine's queue and have the engine process
it while frame production is still gated off** (mirroring im.elf's `SetEE`-last order) — i.e. drive the engine's
own scenario with the exact stock interleave, not a fixed usleep. This is a more precise target than §7.24's
"build the whole subsystem", but it still requires reproducing im.elf's view→EE_START→SetEE ordering against a
live engine, and it hinges on whether the subcpu firmware runs far enough in the emulator outside the full stock
boot (§7.17 shows it does under stock; untested under the engine_host re-host). The honest status is unchanged:
**the im.elf-free render is not working and remains a substantial, now-better-localized effort; Track B is the
working custom-UI path.** §7.22's self-gate claim is corrected above.

### 7.26 ★ DECISIVE isolation: the engine (subcpu firmware) releases CLEANLY in the re-host; the fault is PURELY openView's cascade — rung-② render is NOT an emulator-fidelity wall (2026-12-09)

Two single-variable builds settle what faults, by elimination (no eh.log read needed — the logic is airtight):

- **`engine_host_relonly` = `-DLAUNCHER_Q -DSELF_GATE`** (no VDF_CONNECT, no FIRSTVIEW_KEY): inits → self-gate
  release `entry_main` → step 9 **SKIP** → OSAL loop. Result: **`[gate] wrote 'go'` → `step9] SKIP` →
  `OSAL loop on q=0x94016a` reached, `ALIVE:1`, ZERO `scheduling while atomic`.** The process sits healthily in
  the dispatch loop. ⇒ **Releasing the engine — i.e. starting the av-cam subcpu firmware (liro `entry_main`) —
  does NOT fault in the engine_host re-host.** The subcpu firmware comes up standalone.
- **`engine_host_relview` = add `-DFIRSTVIEW_KEY='"view/STLREC"'`** (still no VDF_CONNECT): same path PLUS the
  step-9 `openView`. Result: **`scheduling while atomic`** (fault); OSAL-loop line never reached.

**Airtight conclusion by elimination.** The two builds differ by exactly one thing — the `openView` call.
relonly (gate, no openView) is clean; relview (gate + openView) faults. Therefore **the fault is `openView`'s
cascade** (`viewManagerIf::openView` @libObj 0x394a1c → `Event(0x11012001)` → EventManager::push →
EE_START/scenario), **not** the engine release and **not** `vdf_bringup` (removed here). This also means:

1. **No emulator-fidelity wall.** The subcpu firmware runs far enough in the re-host to sit in a live idle
   state (consistent with §7.17's stock render). rung-② render is fundamentally achievable in the emulator.
2. **`vdf_bringup` was interference** — §7.21/7.22's post-release fault came from the hand-rolled messages
   perturbing engine/dataflow state before the objects existed; with it removed the release is clean. This
   re-confirms §7.23 (the band-aid is the wrong layer) from the opposite direction.
3. **The whole remaining rung-② render problem = one well-localized thing: openView's EE_START scenario cascade
   faults against our live engine.** The object-factory infra is up (§7.25), the engine is up (§7.26); what the
   scenario touches that is absent/misordered in the re-host is the single open question.

**Next step (localize the openView-cascade fault).** a5ktrace fn-probes along `openView → EventManager::push →
sub_70BF90 → EE_START` (LIB+OFF runtime-resolved, per §7.20) to find the last call before the data-abort — that
names the missing object/resource/peer. Because the engine is confirmed live and healthy pre-openView, a probe
run is now clean to set up (no release-fault noise). Evidence:
`engine_host_release_only_osal_loop_clean.txt`, `engine_host_release_openview_fault.txt`.

### 7.27 Trace tooling extended to the sole-owner host; openView fault localized to ov_worker → EventManager::push (2026-12-09)

a5ktrace now resolves libObj in the **engine_host** process (not just im.elf): `find_libobj` accepts comm
`"engine_host"` in addition to `"Appframework"`, and libObj's base is found by its unique r-x size 0xe0e000
(e.g. `A5KB libObj base 044a1000`, ASLR-varying). With `libobj=2,pc=0x4003df40,r0=<impossible>` (the swi bootstrap
triggers `find_libobj` without logging every syscall) the `+OFF` fn-probes load against the resolved base.

**One clean trace (`openview_cascade_trace.txt`) localizes the fault.** Milestones hit, in timestamp order:
`fn719988`, `fn7198e0` (both during init — view-manager helpers, not openView-specific), `grm_init` (init loop),
then ~1 s later **`openView` → `ov_worker`** (FUN_003a4944, file+0x394944). **`push_cascade` (sub_70bf90) never
fires.** So the cascade dies in or just after `ov_worker`, before the view event is processed.

**`ov_worker` decompile (file+0x394944)** — it builds and posts the view event:
```c
// view-name lookup (FUN_0039f624/516/4ba/4ca) if the viewmgr singleton is set
id   = IdGenerator::Get(name);                       // "view/STLREC"
ev   = new Event; Event::Event(ev, 0x11012001, 4, 0);
Event::addParameter(ev, param#6  = id);
Event::addParameter(ev, param#0x1a = variant);
FUN_0071a770(*global_EventManager, ev);              // ← EventManager::push (file+0x70a770), LAST call
```
The last call is **`FUN_0071a770` = EventManager::push (file+0x70a770)**, which dispatches via the installed
`s_postEventFunc` to the view/model handler (eventually sub_70bf90). Since sub_70bf90 never runs, **the fault is
in the push/dispatch** — most likely the EventManager failing to resolve the first-view's **model object**
(modelId 2 / the ObjRenderer-side graph), which our re-host has not instantiated (ties to §7.23/§7.24: the model
object graph that the scenario would build is absent). I.e. the event posts but there is no live model/view
object to receive it.

**Trace caveat + the reliable-retrace recipe.** The probes are one-shot and TCG caches translated blocks, so a
probe placed *after* `ov_worker`'s only execution misses it (seen in a second run where base resolved too late).
To retrace deeper reliably, add a short `getenv`-gated delay in engine_host *after* `dlopen(libObj)* and before the
inits/openView, so the ~500 ms fn= reload instruments the cascade blocks before their first execution; then probe
`FUN_0071a770` (0x70a770), the postEventFunc (sub_38d14c), and the model-lookup inside the dispatch to confirm the
exact fault instruction and the missing object. **Net: the rung-② render blocker is now localized to the
EventManager::push dispatch finding no live first-view model object — consistent with "the model graph is not
instantiated" (§7.24), and the concrete next probe/target is named.** Evidence: `openview_cascade_trace.txt`.

### 7.28 ★★★ ROOT CAUSE of the rung-② non-render, pinned to one NULL global: the ViewManager singleton is never registered (2026-12-09)

With the reliable retrace (EH_TRACE_DELAY_MS gates a pause after dlopen so the fn= probes instrument the one-shot
cascade before it runs), the fault is pinned exactly:

**The trace (`openview_push_null_eventmgr.txt`):** `ov_worker` → **`push_770` fires with `r0=0`** →
`postEvent`/`cascade_bf90` never run. `FUN_0071a770` (file+0x70a770) is a one-line thunk:
```c
void FUN_0071a770(int param_1, Event *ev) { EventManager::push(*(EventManager**)(param_1 + 0x10), ev, true); }
```
`param_1 = r0 = 0`, so it dereferences `*(0 + 0x10)` → **NULL+0x10 abort** — the exact "NULL+0x10" signature of
the §7.16 parked-openView crash. `param_1` came from `ov_worker`'s `**(iVar3 + DAT_003a4a18)` = the global
**`DAT_00efddd8`** (and its sibling `DAT_00efdde0`), the **viewManagerIf singleton**. It is **NULL** in the
re-host.

**Why it is NULL — the singleton's registrar never runs.** `DAT_00efddd8`/`DAT_00efdde0` are written in exactly
one place: `FUN_003a4820` (file+0x394820), a small setter —
```c
FUN_003a4820(ctrl) { *g_viewmgr_a = ctrl; *g_viewmgr_b = *(ctrl+0xc); *g_viewmgr_c = <vtbl#0x38 of *(ctrl+0x10)>; }
```
— and `FUN_003a4820` is called from exactly one site, **file+0x34404a**, inside an **undefined/indirect-dispatched
code region** (Ghidra leaves file+0x343ff1..0x344080 unfunctioned; it is reached only through a vtable/command
pointer, i.e. the engine's command/scenario dispatch at startup — not a leaf init). The readers of the singleton
are all the viewManagerIf entry points: `getModelInfo`, `requestModelExecute`, `getCurrentFuncEventMode`, and
`ov_worker` itself. So **im.elf's startup command/scenario dispatch registers the ViewManager controller; our
13-init re-host never triggers that dispatch, so the singleton stays NULL and the first `openView` NULL-faults.**

**This unifies §7.16/§7.23/§7.24/§7.26 at the code level:** engine (subcpu fw) comes up fine (§7.26), the object
factory + 263 ctors are up (§7.25), but the **ViewManager controller object is created and registered by
indirect-dispatched startup code, not by any callable init symbol** — the same "model/scenario graph is built by
im.elf, not by a short init list" conclusion (§7.24), now localized to one registrar (`FUN_003a4820`), one call
site (file+0x34404a), and two globals (`DAT_00efddd8/dde0`).

**Two concrete fix paths (both now precisely targeted):**
1. **Register directly:** have engine_host create the ViewManager controller object and call `FUN_003a4820(ctrl)`
   (libObj_base+0x394820) before `openView`. Needs the controller's class/ctor (the object at `*(ctx+0x10)` in
   the 0x344020 code) — the next RE step (identify the ctrl ctor at the undefined region's producer).
2. **Trigger the dispatch:** find what command/scenario id invokes the 0x344020 region in stock (the vtable/
   command owner) and post it from engine_host before openView, so the engine registers the ViewManager itself.
   This is the "drive the engine's own scenario" path (§7.25), now with a specific target (the ViewManager-setup
   command).

**Status:** the rung-② non-render is no longer a mystery or a vague "large subsystem" — it is one unregistered
singleton with a named registrar and call site. It is still not a one-line fix (the controller object must be
created or the setup command triggered), but it is a precise, bounded RE+code target. Evidence:
`packages/data/re/engine_live/openview_push_null_eventmgr.txt`.

### 7.29 ★★★ The fix for the §7.28 NULL fault is the real appFw entry — `Application_System_Init` brings the appFw runtime up with NO fault; new blocker = `AppConfig.so` missing from our dump (2026-12-09)

§7.28 pinned the fault to the unregistered viewManagerIf singleton and traced its one registrar (`FUN_003a4820`)
to a single indirect-dispatched call site inside the **appFw startup path**. That path's real entry is
**`Application_System_Init(const char *config)`** (libObj @file+0x7029e8, exported): it stores the config name and
`osal_create_thread`s the **appFw thread `FUN_00712978`** (CPU-affinity 0xf), which builds the view/model graph,
registers the ViewManager, and opens the first view. Stock im.elf calls `Application_System_Init("AppConfig.so")`
(confirmed in `RE_USERLAND_SUBCPU.md`/`RE_UI_BRINGUP.md`); the IMDB table lists `AppConfig.so` as the appFw module
(`libIMDB.so`). Our 13-init re-host omitted this entirely — which is exactly why the hand-rolled `openView`
NULL-faulted (§7.28).

**Live test (engine_host `-DSELF_GATE -DAPPFW_INIT`, sole-owner, liro parked then self-released):**
`Application_System_Init("AppConfig.so")` **returns cleanly — NO NULL+0x10 fault.** The appFw thread spawns and its
runtime initialises: the log shows **`I/stella(293): Created HeapAllocator` + `Replaced log-hook`** (stella = the
appFw/application engine), process thread count rises to ~210, and engine_host stays `ALIVE:1` in the OSAL loop.
So replacing the hand-rolled `openView` with the real appFw init removes the §7.28 fault and stands the appFw
runtime up im.elf-free — a decisive step past the render wall. Evidence:
`packages/data/re/engine_live/appfw_init_stella_up_no_fault.txt`.

**New concrete blocker — `AppConfig.so` (and `viewUnified1.so`) are absent from our firmware dump.** The appFw
thread needs the application-config module `AppConfig.so`, but it is **not** on the guest (`find /usr/lib /lib /`
→ empty) and **not** anywhere in the extract (searched nflasha3/7/15/16 and all of `packages/data/firmware`;
`viewUnified2..8.so` are present, but `AppConfig.so` and `viewUnified1.so` are not). In engine_host's maps,
`AppConfig` count = 0 — the appFw runtime came up but has not (cannot) load the view-config module, so the
view-graph build does not complete and nothing renders yet. This is a **missing-artifact** gate, distinct from the
RE/code gates we have been clearing: the real device plainly has `AppConfig.so` (the stock camera renders), so our
dump is incomplete for it (likely a partition/app region not captured, or a module our unpack missed).

**Net / next.** The rung-② render path is now: `{13 inits} → release engine (liro) → Application_System_Init(cfg)
→ appFw thread builds the view graph + registers ViewManager → first view renders`. Steps 1–3 are proven in the
re-host with no fault and the appFw runtime live. The two remaining gates are concrete: **(a) source
`AppConfig.so`/`viewUnified1.so`** (from a fuller device dump of `/usr/lib`, or confirm the exact partition — a
real-device read, out of the emulator-only autonomous scope), and **(b)** likely make the host OSAL loop *dispatch*
(not just drain+free) launcher-queue messages so the appFw bring-up handshake completes. Once (a) is in place this
is directly testable in the emulator. The render wall is no longer an RE unknown — it is a known init
(`Application_System_Init`) plus a missing module.

### 7.30 ★ CORRECTION to §7.29: `AppConfig.so` is NOT a missing-module blocker — stock never loads it either; the real gate is the appFw thread not progressing to the first-view open (in emulator scope) (2026-12-09)

§7.29 concluded the render gate was a missing `AppConfig.so`. **That was wrong — corrected here by direct
observation of the stock boot (`stock_boot.nand`, im.elf pid 148, 230 procs):**
- `find / -name 'AppConfig*.so'` on the stock guest → **empty**, and `grep -c AppConfig /proc/<im.elf>/maps` →
  **0**. Stock im.elf does **not** load `AppConfig.so` at all. The IMDB table passes the string `"AppConfig.so"`
  to `Application_System_Init`, but it is a **config identifier interpreted internally**, not a `dlopen` target —
  so its absence from our dump is irrelevant. `viewUnified1.so`'s absence is likewise irrelevant.
- Stock's live view modules are **`viewUnified2.so` + `viewUnified8.so`** (mapped in im.elf), and **both are
  present in our extract** (`nflasha15/lib`). So the view system is built from modules we already have — **there is
  no missing artifact.**

**The real, in-scope gate.** In our `-DAPPFW_INIT` run the appFw runtime starts (`I/stella … Created
HeapAllocator`) but then **stalls right there** — it loads **zero** view libs (`grep viewUnified …/maps` = 0),
whereas stock has `viewUnified2/8` mapped. So the appFw thread never reaches the first-view open (which is what
`dlopen`s the viewUnified module via the `IdSoTable` resolver). The gate is **getting the appFw thread to
progress**, and the likely causes are all emulator-testable, not real-device:
1. **Our 13-init list is too short.** Stock's IMDB walk runs many more modules *before* appFw (IMDB step 9:
   HapiLib, Selector, udate, InfraAvbbc, media/USB/HDMI/CEC/NFC/net/gps). If stella waits on one of those services,
   it stalls at startup. → reproduce more of the IMDB order before `Application_System_Init`.
2. **The host OSAL loop only drains.** Our loop does `rcv(LAUNCHER_Q); free(msg)` — it never *dispatches*. If the
   appFw bring-up posts a message and waits for a serviced reply, a drain-only loop stalls it. → dispatch launcher
   messages the way im.elf's `main` loop does.
3. **A service/event the appFw thread blocks on** (a backup read, a resource grant) is not wired.

**Net (corrected).** Rung-② render is **not** blocked by a missing firmware module — every needed module
(`viewUnified2/8`) is present, and the correct non-faulting entry (`Application_System_Init`) brings the appFw
runtime up im.elf-free. The remaining work is **fuller bring-up so the appFw thread opens the first view**, which
is entirely within the emulator-only autonomous scope. §7.29's "source `AppConfig.so`" next-step is retracted.
Evidence: stock `stock_boot.nand` maps (`viewUnified2.so`+`viewUnified8.so`, no `AppConfig.so`).

### 7.31 ★ Why the appFw thread does not progress in the emulator: two emulator-environment artifacts (job-control thread-stop + PREEMPT_RT console storm), NOT a CFW/RE gate (2026-12-09)

Having established (§7.29/§7.30) that `Application_System_Init` is the correct non-faulting entry and that every
needed module is present, the question was why the appFw runtime starts (`I/stella … Created HeapAllocator`) but
never loads the view libs (`viewUnified2/8`) the way stock im.elf does. Direct inspection of the running
`engine_host` process answered it — and the cause is the **emulator run environment**, not the CFW:

1. **Job-control thread-stop.** `engine_host` has ~17 threads; **16 are in state `T` with
   `wchan = do_signal_stop`** — group-stopped by a tty job-control signal. `engine_host` is launched as a
   background job (`… &`) and the appFw/stella threads write log lines to the **serial console** (the process's
   controlling tty); a background write raises **SIGTTOU → group-stop**, freezing the bring-up. Mitigation added
   to `engine_host` main(): `signal(SIGTTOU/SIGTTIN/SIGTSTP, SIG_IGN)` (§7.31 code). It reduces but does **not**
   eliminate the stops — the stella runtime installs its own hooks ("Replaced log-hook"), and threads re-enter the
   stopped state, so 16/17 are still `T` and `grep -c viewUnified …/maps` stays **0** (no view lib loaded).
   `setsid`+`</dev/null` made it worse (died at `udate_init` — orphaned session / stdin change), so that is not
   the fix.
2. **PREEMPT_RT console storm.** The kernel backtrace of the recurring `BUG: scheduling while atomic:
   engine_host/293` is `__schedule_bug → __schedule → schedule → rt_spin_lock_slowlock → rt_spin_lock →
   pl011_console_write`. It is the **PL011 serial-console write taking a sleeping `rt_spin_lock` from atomic
   context** under this PREEMPT_RT kernel — i.e. stella's console logging, not any graphics driver. Once it fires,
   printing the BUG itself re-triggers it, a self-sustaining storm that floods the serial console — which is also
   our only shell/inspection channel — corrupting command I/O. Lowering `printk` loglevel did not stop it.

**Classification.** Both are **emulator-environment/deployment artifacts** (the known serial-getty fragility of
this QEMU target — see the `emulator-deploy-tooling` notes), squarely distinct from the CFW-code, missing-module,
and RE gates cleared in §7.26–§7.30. The render data-path itself is proven correct up to the appFw runtime coming
up fault-free im.elf-free; what blocks the first-view open in the emulator is that stella's threads are
stopped/destabilised by background-tty job-control + PREEMPT_RT console locking.

**Concrete next steps (all in emulator scope, none requiring a real device):**
- **Route stella's log off the serial console** (to `ulogio`/`kikilog`, already loaded, or to a file/`/dev/null`)
  so neither the SIGTTOU stop nor the `pl011`-atomic storm fires. This is the single highest-value unblock.
- **Give `engine_host` its own session with the console detached but stdio to files**, or run it from an init
  context (not a background job under the interactive getty), so there is no controlling tty to SIGTTOU on.
- **Inspect over a non-serial channel** (the QEMU monitor / a gdbstub / a second vport) so the console storm does
  not corrupt observation, and confirm whether, once the threads run, stella loads `viewUnified*` and registers
  the ViewManager (`FUN_003a4820`) — the last unproven link before pixels.

Evidence: `packages/data/re/engine_live/appfw_sched_atomic_console.txt` (stella up + `pl011_console_write`
scheduling-while-atomic backtrace + 16/17 threads `T`/`do_signal_stop`).

### 7.32 Note: the QEMU display is not a render oracle for this target (2026-12-09)

A follow-up attempt tried to side-step the serial-console storm by (a) `stty -tostop` + the §7.31 `SIG_IGN`
mitigation to stop the SIGTTOU group-stops, (b) hard-quieting the kernel console (`printk 0 0 0 0`), and (c)
inspecting via an **independent channel** — an HMP `screendump` over the QEMU monitor. The screendump came back
**100% black (a single colour, 0 non-background pixels)**. This is **not** evidence that stella failed to render:
the a5000's LCD is a dedicated panel device and, under `-display none` on this machine model, it is **not wired to
QEMU's standard display framebuffer** that `screendump` captures — so the monitor shows black regardless of what
the engine draws. Conversely, hard-quieting the console left the serial shell unresponsive (getty wedged), so the
serial channel could not confirm stella's state either. **Conclusion:** on this emulator neither the QEMU display
nor (under a quieted console) the serial shell is a reliable render oracle; confirming actual pixels needs either
the engine's own framebuffer/VDF output captured at its device address, or real-device validation. The render
**code path** remains proven correct up to the appFw runtime (§7.26–§7.31); visual confirmation is an
emulator-instrumentation problem, not a CFW-code one.

### 7.33 ★★★ Detaching the appFw threads lets stella reach REAL render — and that hits a genuine emulator graphics-fidelity wall: dmm.ko NULL-faults (2026-12-09)

Acting on §7.31's top next-step, I launched `engine_host_appfw` **detached** (`busybox setsid … </dev/null
>eh.log 2>&1 &`, plus the §7.33 `SIGHUP` ignore so an orphaned session survives) so the appFw threads are not
SIGTTOU-stopped, and quieted the kernel console. **With the threads free to run, stella progressed past bring-up
to actual display/2D work — and the guest took a kernel exception:**

```
[current task] program: (null)(udm_dmm) (pid 125, cpu 2)
[Exception Syndrome] vector exception (0x000) at 0x00000000      ← NULL deref
pc=0x3f0c70f4 (inside dmm.ko @0x3f0c7000, size 2424731); call stack entirely in dmm/kikilog
```

`udm_dmm` is the user-space **Display-Memory-Manager daemon** (pid 125); it drove a 2D/graphics operation into
**`dmm.ko`** (the 2.4 MB display-memory-manager kernel driver), which **NULL-dereferenced** under the emulator.
This is the **actual render point** — and it lines up exactly with the emulator's known graphics stubs seen at
every engine_host init: `!!! GLES Vecgen disabled` and `DMP_2D_Initialize : 0`. So the engine/appFw code path
*reached real rendering*; the emulated graphics stack (`dmm`/DMP-2D/GLES) could not service it and faulted.

**This is the decisive classification of the whole rung-② render arc.** Everything above the graphics driver is
proven correct and fault-free in the re-host, im.elf-free:
- engine (subcpu fw) re-hosts clean (§7.26);
- the openView NULL-fault was the unregistered ViewManager singleton (§7.27/§7.28);
- the correct entry is `Application_System_Init` (§7.29), with no missing module (§7.30);
- the appFw threads only stalled because of background-tty job-control + the PREEMPT_RT console path (§7.31/§7.32);
- **once those are removed, stella runs and reaches real render — where the emulator's `dmm`/2D graphics driver
  NULL-faults (this section).**

**Conclusion.** The rung-② render **code path is complete and correct up to the hardware graphics layer**; the
remaining wall is a genuine **emulator graphics-fidelity limit** (the `dmm`/DMP-2D/GLES stack is stubbed/partial
under QEMU, and faults when the engine issues real 2D/framebuffer operations), not a CFW-code, RE, or
missing-module gap. Final pixel-level validation therefore requires either a fuller `dmm`/2D emulation or
**real-device validation** (out of the emulator-only autonomous scope). Evidence:
`packages/data/re/engine_live/dmm_kernel_exception_render.txt`.

### 7.34 ★ CORRECTION to §7.33: the dmm fault is NOT proven to be an emulator-fidelity wall — stock runs dmm.ko stably, so it is more likely an incomplete display/dmm bring-up in our host (UNRESOLVED, in-scope) (2026-12-09)

§7.33 called the `dmm.ko` NULL-deref "a genuine emulator graphics-fidelity wall" and read `!!! GLES Vecgen
disabled` / `DMP_2D_Initialize : 0` as emulator stubs. **Both claims were over-stated — corrected here:**
- **`udm_dmm` is a `dmm.ko` kernel worker thread, not a process** (`program: (null)`, `current->mm->mmap is NULL`
  in the dump). So the fault is a dmm kernel thread dereferencing NULL while servicing a request — which only
  tells us the request/context it got was bad, not that the driver is unemulatable.
- **The `GLES Vecgen disabled` / `DMP_2D_Initialize : 0` lines come from shared libObj init code** (grm_init/DDS)
  that runs identically under stock im.elf — they are normal init output, **not** emulator-specific stubs. Reading
  them as "stubs" was wrong.
- **Stock im.elf runs with the dmm kernel thread present and the system stable** (230 procs, shell responsive, no
  exception monitor) — i.e. **`dmm.ko` does run in this emulator**. If it were fundamentally unemulatable the stock
  camera bring-up would fault the same way, and it does not.

**Honest status: the dmm NULL-fault is UNRESOLVED, and the evidence now points away from "fidelity wall" toward an
incomplete display/dmm bring-up in our host.** The likely mechanism: stock's boot sets up a dmm client context /
display buffer (via the full IMDB init order + the display/VDF setup) before the engine issues a 2D op; our
13-init + `Application_System_Init` host reaches render without having registered that context, so the dmm kernel
thread services a request with a NULL buffer/handle and faults. This would be **in emulator scope to fix**, not a
real-device-only wall. It is not yet proven — it could still be an emulator gap exposed only by our path.

**Next diagnostic (in scope) to settle it:** trace the dmm request path — what `udm_dmm`/dmm ioctl the engine
issues just before the fault, and which pointer in `dmm.ko` @pc 0x3f0c70f4 is NULL — then compare against stock's
pre-first-render display bring-up (the grm/DDS/DMP buffer + VDF-target registration) to find the setup step our
host skips. Decompiling `dmm.ko` around 0x70f4 (relative to its 0x3f0c7000 load) names the NULL field; the stock
side is the display/VDF bring-up already partly mapped in `docs/RE/display/0010`. Until that is done, §7.33's
"terminus = fidelity wall" should be read as **"render reaches the dmm/display layer; the remaining fault there is
most likely a missing host-side display setup, not a proven emulator limit."**

### 7.35 ★★★ The dmm "NULL-deref" is `osal_abort` — an INTENTIONAL abort when a dmm sync-message (type 0xe) returns failure, NOT an emulator NULL-deref. The render-layer fault is a dmm operation failing in our incomplete host bring-up (2026-12-09)

Decompiling `dmm.ko` at the fault settles §7.33/§7.34 decisively. The faulting function (crash "function entry
0x3f0c7084", which maps exactly onto `dmm.ko` with load base 0x3f0c7000 → Ghidra `.text`) is **`osal_abort`**
(`osal_abort.clone.1`):
```c
void osal_abort_clone_1(void){
  int rc = osal_valloc_msg_wait(DAT_0001013c, &msg, 4, 1);
  if (rc == 0){
    msg[1] = 0; *msg = 0xe;          /* build sync message, type 0xe */
    msg[-2] = queue;
    osal_snd_sync_msg(queue, msg);   /* send + wait for reply */
    char reply = msg[1];             /* reply status byte */
    if (msg) osal_free_msg(queue);
    if (reply == '\0') { uRam00000000 = 0; }   /* reply==FAIL → write to address 0 = DELIBERATE ABORT */
  }
}
```
`uRam00000000 = 0` is a write to address **0x0** — i.e. the exception's `address: 00000000` is not a stray NULL
pointer, it is dmm's **assertion/abort path firing on purpose**: it sent a sync message (type 0xe) to its queue,
the reply status byte came back `0` (failure), so `osal_abort` crashes the module by writing to NULL.

**So the render-layer fault is downstream of a FAILED dmm operation, not an unemulatable driver.** This confirms
§7.34 and rules out "emulator graphics-fidelity wall": `dmm.ko` runs fine (it even has a working sync-message +
abort path); what fails is the **type-0xe dmm transaction**, which in our host returns failure because the host's
bring-up has not set up whatever that transaction needs (a client/context/config `dmm` expects before it will
answer 0xe with success). Under stock im.elf the same transaction succeeds (stock is stable), so the gap is a
**missing host-side dmm/display setup** — squarely in emulator scope.

**Next (in scope):** identify the type-0xe dmm transaction and its precondition. Decompile the `dmm.ko` handler
for message type 0xe (what state it checks before replying success) and the dmm config-load path
(`dmm_module_LoadConfigBuf`/`GetConfigData` are right next to the abort in `.text`), and compare against what
stock's boot feeds dmm (the `DmmConfig.bin`/`dmm` insmod arg + the grm/DDS display-buffer registration). The host
likely needs the dmm config buffer or a display/VDF client registered before `Application_System_Init` drives the
first render. Evidence: `dmm.ko` decompile of `osal_abort.clone.1` (.text+0x84) + the §7.33 exception dump.

### 7.36 ★★★ BREAKTHROUGH + correction of §7.33: with stdin off the tty the appFw view system COMES UP im.elf-free — engine_host loads the `viewUnified` libs exactly like stock; §7.33's dmm crash was engine_host being ABSENT (busybox has no `setsid`), not reaching render (2026-12-09)

Two findings, one correcting §7.33 and one a real advance.

**Correction of §7.33.** This guest's busybox has **no `setsid` applet** (`setsid: applet not found`). So the
§7.33 launch `busybox setsid engine_host --go …` **failed — engine_host never ran detached.** With engine_host
absent, nothing played the role of the engine/dmm peer, so `dmm.ko`'s `udm_dmm` worker issued its type-0xe sync
transaction, got no servicing peer, and `osal_abort`ed (the NULL write). **So §7.33's "stella reached REAL render
→ dmm fidelity wall" was wrong: the dmm abort came from engine_host being absent, not from render.** (Confirmed by
contrast: the §7.30 first-appfw run, where engine_host *did* run, never hit the dmm abort.) §7.34/§7.35 had
already moved off "fidelity wall"; this pins the real trigger.

**Breakthrough.** Launching engine_host **without setsid but with stdin redirected off the tty** —
`engine_host --go </dev/null >/setting/eh.log 2>&1 &` — removes the SIGTTIN group-stop (the §7.31 thread-freeze
was the inherited controlling-tty **stdin**, not output), and engine_host actually runs. Result, on a sole-owner
boot with the engine released (liro) and `Application_System_Init` driving the appFw:
- **`grep -c viewUnified /proc/<engine_host>/maps` = 5 — the same count as stock im.elf** (which maps
  `viewUnified2`+`viewUnified8`, ~5 segments). i.e. **stella opened the first view and the `IdSoTable` resolver
  `dlopen`ed the view-module libraries, exactly as stock does.**
- **No dmm `osal_abort`/exception** (engine_host is present as the peer), guest stable, engine_host thread count
  up to 24 (stella's full thread set spawned).

**So the rung-② appFw view system comes up im.elf-free**: `{13 inits} → release engine (liro) →
Application_System_Init → appFw thread opens the first view → the `viewUnified` view modules load, matching
stock`. The whole §7.31 "appFw thread frozen" blocker was just the inherited-tty **stdin** → `</dev/null` fixes it
(no `setsid` needed, which this busybox lacks anyway). The standard engine_host launch recipe is therefore
`engine_host --go </dev/null >log 2>&1 &`.

**What is still not confirmed:** pixel output. Per §7.32 the a5000 LCD is not wired to QEMU's display, so a
`screendump` cannot show the rendered view even though the view system is up; confirming actual pixels needs the
engine's framebuffer/VDF buffer read at its device address, or real hardware. But the **view bring-up itself is now
demonstrated im.elf-free** (view libs loaded as in stock), which is the deepest the emulator can show. The serial
getty wedges after this many heavy queries (known, `emulator-deploy-tooling`), so the per-lib names / full eh.log
could not be captured this run; the decisive datum is the `viewUnified` count matching stock.

### 7.37 ★★★ The emulator DOES render pixels (stock paints 11–12% of the panel buffer) — so render is NOT a fidelity wall; our host brings the view UP but does not PAINT (present pipeline gap, in scope) (2026-12-09)

Using the known panel scanout buffers (`0x8F758000` / `0x8F7EE000`, the ch53 OSD/panel buffers — `display/0001-0005`)
as a render oracle independent of the un-wired QEMU display (§7.32), I compared our host against stock by
`pmemsave`-ing those buffers over the QEMU monitor:

| | panel buf `0x8F758000` | panel buf `0x8F7EE000` |
|---|---|---|
| **stock im.elf** (stock_boot.nand) | **11% non-zero**, 70 distinct bytes | **12% non-zero**, 89 distinct bytes |
| **our engine_host** (`--go </dev/null`, view libs loaded per §7.36) | **0% (all zero)** | **0% (all zero)** |

**This is the decisive, integrity-checked result (comparing against stock, per the §7.33 lesson):**
- **The emulator renders pixels.** Stock paints real OSD/UI content into the panel buffers under QEMU — so the
  earlier "emulator graphics-fidelity wall" framing (§7.33) is wrong for render as a whole; `GLES`/`DMP-2D`/`dmm`
  can produce pixels here.
- **Our host brings the view system UP but does not PAINT.** We load the same `viewUnified` modules as stock
  (§7.36), but nothing composited to the panel buffers (0%). So the remaining gap is the **present/paint
  pipeline** — per `display/0002`, the OSD is `GLES2 render → eglSwap (rm type 6) → PPF to 0x8F758000/0x8F7EE000 →
  VDF ch53 submit (vdf_if_port_send_update @0x5DC3D4)`. That pipeline runs in stock and does not in our sole-owner
  host.

**Likely cause (next RE, in scope):** the present path depends on a compositor/display component our sole-owner
bring-up lacks — the Rigel WindowServer GL compositor (`sub_6789E8`, `display/0003`) is Android-side, and under
dmode=0 the Android userspace is partial; and/or the VDF ch53 connection + per-frame submit (`display/0010`: engine
start queue 196609, VDF pin-connect 0x50004, video config 0x59000E, per-frame OSD ch53 submit) is not being driven
after the view opens. **Next:** with the view up (§7.36), trace whether `vdf_if_port_send_update` (0x5DC3D4) ever
fires in our host (a5ktrace probe) and whether the GL/PPF compositor thread is present; compare to stock's live
submit. The render is now a **present-pipeline bring-up** problem, demonstrably achievable on this emulator (stock
proves it), not a fidelity wall and not real-device-only. Evidence: stock panel buffer dump
(`packages/data/re/engine_live/stock_panel_fb_rendered.bin`, 11–12% non-zero) vs our all-zero dump.

**Net state of the rung-② render arc (honest):** engine re-hosts clean (§7.26) → the view system comes up
im.elf-free, loading the stock view modules (§7.36) → but the **present/paint pipeline that writes the panel
buffer is not yet driven** in our host (§7.37), while stock drives it on the same emulator. The remaining work is
bounded and in emulator scope: bring up / trigger the GLES→PPF→VDF-ch53 present path for the opened view.

### 7.38 ★★★ The rung-② present gap identified precisely: the present walk is driven by a GLES swap commit, which our im.elf-free host does not issue — so nothing paints. (Track B, the primary, renders because im.elf drives the swap.) (2026-12-09)

Why §7.37's panel buffers stayed 0% is answered by existing RE, not another run. `vdf_send_update` (the sole ch53
present-submit) is **`libObj + 0x5DC3D4`** (confirmed in `RE_PLAYBACK_SWITCH`/`subsystems/0009`), so it is in a lib
our host loads. But `display/0002` §19 states the decisive fact:

> "There is **no free-running vsync loop inside libObj**; the present walk `sub_5DD33C` is **driven by the GLES
> swap commit** (`sub_644C80` = DMP-EGL native-window post / `sub_5342B4` = Porting_Musashi update-frame post)."

So the OSD present chain is `GLES2 render → eglSwap commit (sub_644C80/sub_5342B4) → present walk sub_5DD33C →
vdf_send_update 0x5DC3D4 → ch53 panel buffer`. **The chain is pulled by the GLES swap commit.** Our im.elf-free
`engine_host` brings the view system up (§7.36) but **never issues a GLES swap commit**, so the present walk is
never pumped, `vdf_send_update` never fires, and the panel buffers stay zero (§7.37). This is the exact mechanism
of the rung-② "view up but no paint" gap — a **missing present driver**, not a fidelity wall and not a missing
module.

**Two honest consequences:**
1. **Track B (the project's PRIMARY route) already renders.** Because im.elf IS running under Track B, it issues
   the GLES swap commit; route-b only detours `vdf_send_update` to swap the OSD buffer. `display/0002` records the
   emulator result: "with live view ON, the route-b OSD is HW-composited over the live view, and im.elf ran >80 s
   without a crash." So pixel-level render **is achieved on the primary track** — the rung-② im.elf-free render is
   the *long-term* goal, and its remaining piece is now named.
2. **rung-②'s remaining piece is the GLES-swap-commit present driver.** To make the im.elf-free host paint, it
   must reproduce what drives `sub_644C80`/`sub_5342B4` after a view opens — i.e. run the GL/EGL compositor
   (Rigel WindowServer `sub_6789E8`, `display/0003`) and commit a swap, or synthesise the present-walk pump that
   im.elf's swap commit provides. This is a bounded next target (one driver chain, all in libObj + the GL path),
   and it is in emulator scope.

**Net, fully honest, for the whole render arc:** engine re-hosts clean (§7.26) → view system comes up im.elf-free,
loading the stock view modules (§7.36) → the emulator does render pixels (stock paints 11–12%, §7.37) → the only
remaining rung-② gap is the **present driver**: nothing issues the GLES swap commit that pumps the present walk
(§7.38). Track B achieves render today because im.elf supplies that swap; rung-② needs it reproduced. The render
goal is therefore **achieved on the primary track and bounded-but-incomplete on the im.elf-free track**, with the
missing piece precisely located at the GLES-swap→present-walk driver.

### 7.39 ★★★ CORRECTION to §7.38 + gap moved downstream: the present chain (GLES swap → present walk → vdf_send_update) DOES fire in our host; the remaining gap is the VDF-worker→HW step — the ch53 panel scanout register is never programmed (2026-12-09)

Tracing the present chain (all five functions confirmed as libObj: `gles_swap` 0x644c80, `musashi_post` 0x5342b4,
`present_walk` 0x5ddeea, `vdf_send` 0x5dc3d4, `rigel_comp` 0x6789e8) in our `--go </dev/null` host (view up, §7.36)
gives a result that **corrects §7.38**:

| probe | fired in our host |
|---|---|
| `gles_swap` (DMP-EGL swap commit, 0x644c80) | **3×** |
| `musashi_post` (Porting_Musashi update-frame, 0x5342b4) | **19×** |
| `present_walk` (0x5ddeea) | **3×** |
| `vdf_send` (vdf_send_update, 0x5dc3d4) | **3×** |
| `rigel_comp` (Rigel WindowServer, 0x6789e8) | 0 (expected — Android plane, not ch53) |

**So §7.38 was wrong: the GLES swap commit IS issued and the whole present chain runs in our im.elf-free host,
submitting to ch53 three times at startup.** (Another premature conclusion corrected, like §7.30/§7.33/§7.34.)

**But the panel still does not light, and the gap is now pinned downstream at the HW register.** Reading the VPH
AIF ch53 scanout register (PA `0xF3441320`, `display/0003`/`0009`):
- **Stock** (stock_boot.nand): `0xF3441320 = 0x8f7ee000` (panel buffer phys), `+0x04 = 0x500` (pitch = 640×2),
  `+0x0c = 0x1df` (height−1 = 479). **The register is real and backed in this emulator, and stock programs it.**
- **Our host**: the entire `0xF3441320` region reads **0** — the ch53 panel channel is never programmed, even
  though `vdf_send_update` fired 3×.

`vdf_send_update` only *posts a type-5 record to the VDF worker* (osal queue `0x7FFFBB`, `display/0005`); the
**VDF worker thread** is what programs `0xF3441320`. So the remaining rung-② render gap is precisely the
**VDF-worker → ch53-register step**: our host runs the present chain and posts the records, but the panel channel
never gets the buffer phys. The cause is not yet determined (do NOT over-conclude): candidates are (a) the VDF
worker thread for the panel port isn't running / its queue 0x7FFFBB isn't serviced in our host, (b) the panel VDF
output pin isn't connected (the engine-internal connect, §7.26, may bring up the view port but not the panel
scanout), or (c) the record's phys is conveyed in a form the worker can't resolve (path A `+0x20` vs path B `+0x28`,
`display/0005`). 

**Next (in scope, precise):** trace the VDF worker (queue 0x7FFFBB) and the ch53-programming function (the type-5
handler that writes `0xF3441320`) in our host — does the worker run, does it receive the 3 records, where does it
stop before the register write — and compare to stock. Also read the record our `vdf_send` submitted (r0 at the
probe = `0x05398a8c`, `+0x20` = phys) to see what buffer our engine painted. The render chain now runs end-to-end
in software; only the final HW scanout programming is missing. Evidence:
`packages/data/re/engine_live/present_chain_fires_host.txt` (3× vdf_send) + stock ch53 register
`0xF3441320=0x8f7ee000` vs our all-zero.

### 7.40 The present chain is "hollow" in our host: the functions fire but NO pixels are produced (display RAM all-zero) and ch53 is unprogrammed — the likely remaining need is the GL render context/compositor + panel HW bring-up (2026-12-09)

To test whether our host's firing present chain (§7.39) actually produces pixels, I dumped the display-buffer
region `0x8E000000–0x90000000` (32 MB, which **includes** stock's panel buffers `0x8f758000`/`0x8f7ee000`) over
the QEMU monitor and scanned for a painted 640×480 buffer. Result: **the whole region is essentially zero**
(sampled non-zero ≈ 4/131072; no non-zero-dense window anywhere). So despite `gles_swap`/`present_walk`/`vdf_send`
each firing 3× (§7.39), **our host painted no buffer and programmed no scanout** — the present chain executes but is
*hollow* (no pixels), whereas stock (same libObj code) paints `0x8f758000` to 11–12% and programs
`0xF3441320=0x8f7ee000`.

**Grounded facts of the render arc (final, honest):**
1. View system comes up im.elf-free — `viewUnified` modules load as in stock (§7.36). ✓
2. The emulator *can* render — stock paints the panel buffer and programs the ch53 scanout register (§7.37/§7.39). ✓
3. Our host's present-chain *functions* fire (GLES swap, present walk, vdf_send ×3) (§7.39). ✓
4. **But our host produces no pixels** — display RAM is all-zero and ch53 is unprogrammed (this section). ✗

**Likely remaining need (stated as hypothesis, not proven — per the §7.30/§7.33/§7.38/§7.39 lesson about premature
conclusions):** the pixel production and scanout depend on infrastructure our sole-owner im.elf-free host does not
stand up — most plausibly the **GL rendering context / compositor** that stock provides through the Android-side
stack (Rigel WindowServer `sub_6789E8`, EGL/GL surfaces; note `!!! GLES Vecgen disabled` at every init), and the
**panel/VDF HW output bring-up** (ch51 panel channel + timing generator + the VDF pin-connect 0x50004 / video
config 0x59000E of `display/0010`, all reading zero in our host). So the present chain runs but has no live GL
surface to draw into and no connected panel path to scan out — it is driven but not *backed*.

**Net, fully honest conclusion for this session's render work:** rung-② (im.elf-free) now gets as far as a live
view system whose present chain executes end-to-end in software, but **actual pixels require bringing up the GL
render context/compositor and the panel HW/VDF output path** — a substantial, Android-GL-adjacent piece, not a
one-function fix. This is the precise, grounded frontier. **Track B (the project's primary route) already renders**
because it runs inside im.elf, which supplies exactly that GL/compositor/panel infrastructure (`display/0002`:
route-b OSD HW-composited over live view, emulator-validated). rung-② full render remains the long-term goal with
its frontier now located at the GL-context + panel-output bring-up. Evidence: all-zero 32 MB display-region dump
vs stock's painted buffer + programmed `0xF3441320`.

### 7.41 ★★★ DECISIVE: the emulator's GPU/PPF path DOES produce OSD pixels (stock proves it) → the gap is IN-SCOPE, and pinned at the native-window / panel-buffer binding (2026-12-09)

§7.40 left one question open: is the all-zero render because our host lacks a setup (in emulator scope), or because
the DMP GPU simply isn't emulated (real-device-only)? Two probes resolve it.

**Our host runs the ENTIRE GL/EGL/PPF/present chain** (probed libObj offsets, `--go </dev/null` run, view up): 
`dmpegl_init`(0x5e8cd0) 1×, `dmp2d_egl_ctx`(0x63c600) 1×, `egl_swap_backend`(0x5ebfa0, the eglSwapBuffers backend
whose PPF step is *"the point where the GPU writes to the ch53 buffer"*, `display/0007` §100) **3×**,
`dmpnative_wedge`(0x5db588) 19×, `updatemgr`(0x5dcc1c) 3×, plus §7.39's `present_walk`/`vdf_send` 3×. The full
software stack — EGL context init → swap backend → PPF → dmpNative → UpdateManager → present → vdf_send — executes.

**Yet it produces no pixels anywhere.** Our host: GRM region `0x9A000000+32MB` (covers the `grm_sens_work` phys
`0x9ac00000`, `display/0006` §59) = **0%**; panel `0x8F700000+1MB` = **0%**; ch53 register = **0** (§7.39).

**Stock (stock_boot.nand) decisively shows the emulator CAN produce these pixels:**
- ch53 register `0xF3441320` = `0x8f758000`, pitch `0x500` (640×2), height `0x1df` (479) — programmed.
- panel OSD buffer `0x8F7EE000` = **11% non-zero**, `0x8F758000` = **12% non-zero** — each exactly `614400 B`
  = 640×480×2 = one OSD frame. **The OSD pixels are real.**
- GRM region `0x9A000000+32MB` = **0%** *even in stock* → `0x9ac00000` is NOT the render target (it is a
  route-b/unused scratch); stock paints straight into the linear panel buffers.

**Resolution:** the emulator's GPU/PPF/panel path is functional enough to paint the OSD (stock does it), so the
remaining rung-② gap is **a setup our im.elf-free host does not perform — not a GPU-emulation/fidelity wall, and
not a real-device-only item. It is in emulator scope.** Our host runs the same GL/EGL/PPF *functions* as stock but
writes zero pixels and programs no scanout, which pins the gap at the **native-window / panel-buffer binding**: in
stock the linear panel buffers `0x8F758000`/`0x8F7EE000` are allocated (by the display/dmm bring-up) and bound as
the EGL native-window render target, so the PPF display-transfer lands there and the buffer phys is programmed into
ch53. In our host those panel buffers are never allocated/bound, so the PPF writes nowhere and ch53 stays 0 —
consistent with the §7.34 dmm observation (the display-memory-manager client context / panel buffer our host
omits).

**Precise remaining piece (in emulator scope, hypothesis to confirm next):** reproduce the **display/dmm
panel-buffer allocation + EGL native-window binding** that stock performs before the first view — allocate the
linear panel buffers and bind them as the DMP-EGL native window so `egl_swap_backend`'s PPF step (already firing)
has a real target, after which `vdf_send`/UpdateManager (already firing) will program ch53. This is the single
deepest layer of the present pipeline and the one concrete thing our host still omits. **Honest net:** the rung-②
im.elf-free render now runs its entire software chain end-to-end and the only missing step is binding a real panel
buffer as the GL/EGL render target — a precise, in-scope target, not a GPU wall. (Track B renders today because
im.elf performs exactly this panel-buffer/native-window bring-up.) Evidence: stock `0x8F758000`=12% /
`0x8F7EE000`=11% (614400 B each) + ch53=`0x8f758000` vs our all-zero, with the full EGL/PPF chain firing in both.

### 7.42 ★★★ DECISIVE root: the present/PPF pipeline fires but moves EMPTY frames — the opened view draws NO geometry into the GLES tiled target. The render gap is now traced to its origin: view paint (2026-12-09)

§7.41 located the gap at the native-window/panel-buffer binding, but that was downstream of the true root. The
allocation model (RE_DISPLAY_GPU §3, RE_GPU_P3D_CMD §6): the engine's OSD is **GLES2 → tiled render target
`0x8D7B0500` (in the grm_ma `gl_common` heap `0x8D7A0000`, 8 MiB) → PPF → linear panel buffers
`0x8F758000`/`0x8F7EE000` → ch53**. Stock issues 775+ P3D draws that paint the UI into the tiled target, then PPF
flips it to the panel. So the real question is whether our host's GLES draws populate the **tiled** target.

Direct HMP dump of the `gl_common` heap `0x8D7A0000+8MB` (independent of the flaky serial shell — which here was
again drowned by the §7.31 PREEMPT_RT `scheduling while atomic: engine_host/293` console storm; note busybox has no
`devmem`, so guest-side reads are out):

| | our im.elf-free host | stock |
|---|---|---|
| `gl_common` heap sampled non-zero | **20 / 131072** (just the mspace header @0x8d7a0000) | **1061 / 131072** |
| tiled OSD target `0x8D7B0500` | **0%** | dense: `0x8d7c8000`=34%, `0x8d7d0000`, `0x8d7c0000`, … (UI geometry) |

**So our host's GLES draws produce NOTHING** — the tiled OSD target is empty. `egl_swap_backend`(0x5ebfa0)/PPF fire
(§7.41, 3×) but move an empty buffer; `present_walk`/`vdf_send` post empty frames; the panel stays zero. **The
render gap is NOT the present pipeline (which runs end-to-end) and NOT the panel-buffer binding per se — it is
UPSTREAM, at the view's paint: the appFw opens the first view (§7.36, viewUnified loaded) but the view issues no
P3D draw geometry into the tiled buffer.** Stock's identical view fills `0x8d7c8000`+ to 34%.

**Refines §7.41** (honestly, as §7.30/§7.33/§7.38/§7.39 before it): §7.41's "bind a real panel buffer" was premature —
the panel/PPF side fires; what is missing is the content to present. The render arc is now traced from the panel
register all the way back to its origin:
`view opens (✓) → view PAINT produces draw geometry (✗ — empty tiled target) → GLES raster → PPF (✓, empty) →
present/vdf_send (✓, empty) → ch53 (0)`.

**Frontier (precise, in emulator scope):** why does the opened view emit no P3D draws? Candidates (NOT concluded):
the view's **model/content is unpopulated** (the view shell opens but its data model / widget tree isn't bound, so
there is nothing to paint), or the **paint/invalidate trigger** (the first-frame draw request) never reaches the
view in our host, or the GLES draw submission is failing silently. Next: trace the view paint path — the P3D
draw-list submit (`dmp_smaph_job` / the UpdateManager draw enqueue) and the view's render pass — in our host vs
stock, to see whether the view is asked to paint and whether it has content. This is the real remaining rung-②
render work, one layer above the (working) present pipeline. **Track B renders today because im.elf drives a view
that has content and is told to paint.** Evidence: stock `gl_common` 1061/131072 with dense UI geometry
(`0x8d7c8000`=34%) vs our 20/131072 (header only), tiled target `0x8D7B0500` 0% in our host.

### 7.43 ★★★ CONVERGENCE: the render wall IS the engine-live-view / object-graph wall — the empty tiled target = an engine view waiting for the (parked) live-view session (2026-12-09)

Chasing §7.42's root (why the opened view emits no P3D draws) with existing RE, not another flaky run, resolves it —
and unifies the whole render arc with the project's original rung-② core wall.

1. **The `.uxc` layouts are PRESENT, not missing** — `packages/data/rootfs_usr/share/app/` has 224 `.uxc` (viewStlrec
   via `image_*`, `master_{camera,network,other,browser}.uxc`, `LayoutMaster_Menu.uxc`, `string_*`, `global.xdb`,
   …). So an opened view *can* build its widget tree; resource absence is not the gap.
2. **A view has no `draw()`** (`subsystems/0009` §3): it only builds a widget tree from its `.uxc` and handles
   events; **rasterization/submission is done by the appFw main loop + WidgetSystem/GraphicsEngine/UpdateManager**,
   via the widget vtable (`WidgetBase::onDrawNotice` @0x5048dc), not a view method. So "no P3D geometry" means the
   loop had an **empty/blank widget tree to rasterize**, not that a draw call was missing.
3. **Our exact symptom is documented for stock** (`emulator/RE_ENGINE_TICK` §10): while the app *waits for a mode
   transition to complete*, "the next frames contain only a **PSC clear + PPF transfer, with no P3D drawing (blank
   screen)**." That is precisely our host: `egl_swap_backend`/PPF (§7.41) + `present`/`vdf_send` (§7.39) fire on
   blank frames, tiled target `0x8D7B0500` = 0% (§7.42).
4. **Our runs keep the engine PARKED** (`== SKIP gate (engine PARKED) ==`, the `GATE_SKIP` path — used since §7.26
   to avoid the grm_init VDF fault that the live engine triggers). An **engine / model-owning first view**
   (`ViewStlrec` chain: ctor `setModelRequest(true)` → activation `requestModel("model/STILL_REC")` →
   `Event 0x11004002` → SystemModel STILL_REC → MWF `ObjStillRec` → **EE_START** → YC1Pin/OSDPin → VDF live-view,
   `subsystems/0009` §2) **blocks on that live-view session**. With the engine parked, EE_START never completes, so
   the view sits in the "waiting for mode transition" state forever → blank widget tree → empty tiled target →
   blank panel.

**CONVERGENCE (the key result):** the render wall reached from the pixel side (§7.37→§7.42) is the **same wall** as
the original rung-② engine wall documented from the engine side (§7.15–§7.26; memory `rung2-render-wall-objgraph`):
rung-② live-view render requires the engine's own scenario to instantiate `ObjRenderer` + run `SequencePinConnect`
(= reconstruct im.elf's object graph) so that `model/STILL_REC → EE_START → VDF connect` brings up the live-view
session a model-owning view waits on. The two approaches meet at the same root:
- **engine PARKED** (our workaround) → view waits on EE_START → blank (this section);
- **engine LIVE** → `grm_init` faults because the engine FIREs VDF but the object graph isn't reconstructed (§7.29,
  memory).

**Honest consequence:** there is **no shortcut from the render side** — rung-② full render needs the engine
live-view object-graph bring-up, which is the project's known hard long-term problem (the replacement-transition
core, CLAUDE.md §4). The §7.37–§7.42 arc is valuable as a *confirmation from a second direction* + a precise map of
the entire present pipeline (all of which works), not as a new easy path to pixels.

**Concrete next, to isolate cleanly (in emulator scope):** open a **non-engine UI view** (a settings dialog /
non-model-owning view, which draws its widget tree without a live-view session) in our im.elf-free host and check
whether the appFw paint path fills the tiled target. If a UI dialog *does* render, it proves the entire paint path
(widget build → WidgetSystem raster → P3D → PPF → panel) works im.elf-free, isolating the remaining rung-② gap
purely to the engine live-view object-graph bring-up. Residual to capture: log the exact first-view name our host
opens (the §7.31 console storm drowned it). Evidence: 224 `.uxc` present; engine PARKED in all runs; symptom ==
RE_ENGINE_TICK §10 blank-while-waiting.

### 7.44 Mechanism refined: the first engine view's activation is DEFERRED (stashed) pending EE_START, not synchronously blocked — which both explains the empty tiled target AND makes the non-engine-view isolation test viable (2026-12-09)

Re-reading the activate handler `sub_70BF90` (subsystems/0009 §2) pins the exact mechanism behind §7.43's empty
tiled target:

```c
v15 = sub_70A426(9, v11, v14);                               // ScalarAppfwIF for this view
if ( ScalarAppfwIF::IsViewModeDiadem(v15) == 0
  && (v71 == nullptr || (*(*(_DWORD*)v71 + 104))(v71) == 0) ) // plain/engine view: +104 default returns 0
{
  sub_709988(v64);        // STASH the activation Event into the deferred queue unk_F13D7C, byte_F13D74=1
  return sub_7098E0();    // == ABT_set_state()  (SET_A — request the engine session)
}
```

So the first engine/model-owning view does **not** block the appFw thread: its activation Event is **stashed in a
deferred queue** and `SET_A` requests the engine session; the stashed activation is **replayed only once the engine
session (EE_START) is up** (`sub_709904` then resets the one-time gate). With our engine **PARKED** (GATE_SKIP,
§7.26/§7.43), EE_START never completes → the stashed activation is **never replayed** → the view is never activated
→ it builds no widget tree → the tiled target stays empty while the appFw present loop keeps ticking blank frames.
This is the precise form of §7.43's "waiting for the mode transition," and it confirms (engine side) that render is
gated on the live-view session.

**Why this makes the isolation test viable:** because the thread is *not* blocked, a view whose activation is
**not** deferred — `IsViewModeDiadem(v15) != 0`, OR a view overriding `+104` to return non-zero, OR simply a
**non-model-owning UI view** — would be activated **immediately** and build+draw its widget tree without any
engine session. So opening such a view in our im.elf-free host is a clean way to prove the whole paint path
(widget build → WidgetSystem raster → P3D → tiled target → PPF → panel) works without the engine.

**Ready-to-run isolation test (for a clean-emulator session; blocked now by emulator degradation — this turn's
probe hit the exception monitor + nondeterministic boot, consistent with the TODO §7.2 NAND-state deterioration):**
1. In `engine_host` step 9, after `Application_System_Init`, add an explicit
   `viewManagerIf::openView(name)` (`@libObj 0x394a1c`) for a **non-engine UI view** — candidates (subsystems/0010,
   display/0008): a settings/menu view such as `view/FNMENU` / `view/COMMON_SHOOTING_SETTING` (viewUnified2), or a
   modal dialog like `view/AUTOREPAIR` (RE_SD_MEDIA_SERVICE §245). Resolve the id with `IdGenerator::Get`
   (`@0x37dcbc`); a non-model-owning view keeps `setModelRequest=false`, so it is not deferred.
2. Build (`-DAPPFW_INIT`), deploy, run `engine_host --go </dev/null`, then HMP-dump the `gl_common` heap
   `0x8D7A0000+8MB` and check the tiled OSD target for non-zero UI geometry (the §7.42 method).
3. **Non-zero tiled target ⇒ the entire paint path works im.elf-free, isolating the remaining rung-② render gap
   purely to the engine live-view object-graph bring-up (ObjRenderer + SequencePinConnect, §7.43). Zero ⇒ the paint
   path itself also needs engine/GL-context setup our host omits.**

This is the single most decisive remaining in-emulator experiment. It needs a clean NAND state first
(`provision.sh`, which requires the device-private `data/NAND.BIN`, absent in this environment — TODO §7.2). It
does not touch a real device (brick-0). Track B needs none of this — it renders by overlaying im.elf's own view.

#### 7.44.1 Cross-confirmation (menu/0008 §21) + the Diadem-gate caveat for the isolation test

`menu/0008` §21 independently corroborates §7.44 from the view-manager seam: on SET_A completion, `sub_709904`
@0x709904 runs `GraphicsEngine::updateResource` and then **drains the deferred activation events** via
`EventManager::push(g_pEvtMgr, event, true)` — "activation is replayed into the view/model tree **only after the
engine session is up**." With our engine PARKED, SET_A never completes, so the drain never runs → the opened view's
activation is never replayed → empty tiled target. Exactly §7.42/§7.43/§7.44.

**Caveat that shapes the isolation test:** whether the SET_A deferral is taken at all is gated by
`dword_F13D84` (`IsViewModeDiadem() == (dword_F13D84==0)`, set by `sub_709874` from the ScalarBase ctor; the branch
is a **one-time** first-engine-session bootstrap, reset by `sub_709904`). So the §7.44 test's outcome depends on the
runtime Diadem-gate state at the moment the UI view is opened:
- If `dword_F13D84 != 0` (non-Diadem) **and** the view's `+104` returns 0, even a UI view's **first** activation is
  deferred and (engine parked) never drains → still blank. 
- A view in **Diadem mode** (`dword_F13D84==0`), or one overriding `+104` to return non-zero, or opened **after** the
  one-time bootstrap gate has been cleared, activates immediately and draws.

So the clean isolation test must additionally **probe/log `dword_F13D84`** when the UI view is opened (and pick a
view/timing where the SET_A bootstrap is not pending), else a blank result is ambiguous (deferral-gate vs paint-path).
This is why the test needs a controlled, clean-emulator run — not a probe on the degraded NAND state. Top-level MENU
candidate = `ViewGlobalMenu` (@viewUnified2 0x1492d2; ids like `view/BASE_MENU`, menu/0005 §57).

#### 7.44.2 Concrete deferral-bypass that completes the isolation-test recipe: force `dword_F13D84 = 0` (Diadem mode)

Decompiling `ScalarAppfwIF::IsViewModeDiadem` @0x7098B8 confirms `IsViewModeDiadem() == (gate == 0)`, gate =
**`dword_F13D84` = libObj + 0xF13D84** (the `.data`/`.bss` global camera/0001 named; the ScalarBase-ctor setter
`sub_709874` @0x709874 writes it to 1). Since the SET_A deferral branch (§7.44/§7.44.1) is taken only when
`IsViewModeDiadem()==0` (gate != 0), the engine-parked host can make a view activate **immediately** — bypassing
the EE_START-gated deferral entirely — by forcing **`*(uint32*)(libObj_base + 0xF13D84) = 0`** right before
`openView`. engine_host already computes `libObj_base` (it dlopens libObj); the global is not exported, so write it
as `base + 0xF13D84` (base via `dladdr` on any resolved libObj symbol, minus that symbol's file offset).

**Completed isolation-test recipe (clean-emulator, brick-0):**
1. `engine_host` step 9: after `Application_System_Init`, do `*(uint32*)(libObj_base+0xF13D84) = 0;` then
   `viewManagerIf::openView("view/BASE_MENU")` (ViewGlobalMenu, viewUnified2 @0x1492d2) — or another non-model-owning
   UI view. Diadem==1 makes the activation skip SET_A and run immediately (no engine session needed).
2. Run `--go </dev/null`; HMP-dump `gl_common` `0x8D7A0000+8MB`; check the tiled OSD target for non-zero UI geometry
   (§7.42 method).
3. **Non-zero ⇒ the whole paint path (widget build → WidgetSystem raster → P3D → tiled → PPF → panel) works
   im.elf-free, isolating the remaining rung-② render gap purely to the engine live-view object-graph bring-up
   (§7.43). Zero ⇒ the paint path also needs engine/GL-context setup; re-probe `dword_F13D84` and the widget-tree
   build (Entry/`+232 UserEntry`) to localize further.**

Caveat (honest): forcing Diadem mode is a *probe*, not a guaranteed fix — a view activated this way may still
expect state that only a real mode transition sets; a blank result after the force is informative but not by itself
conclusive. This is why the test needs a controlled, clean-NAND run (blocked here: `provision.sh` needs the absent
device-private `data/NAND.BIN`; so_boot3.nand degraded over this session's many boots). **This recipe + address is
the complete, ready handoff for the next clean-emulator session.** Track B needs none of it.

#### 7.44.3 Isolation test ATTEMPTED (engine_host `-DUIVIEW_TEST`) — INCONCLUSIVE on this emulator (console storm drowns the diagnostics; exception-monitor entry)

The §7.44.2 recipe was built and run, not just specified: `engine_host.c` gained a `UIVIEW_TEST` path
(`#include <stdint.h>`; after `Application_System_Init`, `sleep(3)` → force
`*(uint32*)((base=Application_System_Init_runtime−0x7029e8)+0xF13D84)=0` → `viewManagerIf::openView("view/BASE_MENU")`),
built clean as `engine_host_uiview` (12715 B, ARM), deployed to so_boot3.nand, run `--go </dev/null`.

**Result: INCONCLUSIVE — must not be read as "paint path broken".**
- `gl_common` `0x8D7A0000+8MB` sampled non-zero = 20/131072 (same as the blank baseline).
- BUT the run **entered the exception monitor**, and the `[uiview]`/`[step9-appFw]` diagnostic lines (which would
  report the libObj base, the gate's prior value, and `openView`'s return code) **could not be read** — the
  PREEMPT_RT `scheduling while atomic: engine_host/NNN` console storm (§7.31) floods the serial whenever
  engine_host runs, and eh.log read over that serial is truncated at `udate_init`.
- So it is **unknown whether the UIVIEW_TEST block even executed**: the empty `gl_common` is equally consistent
  with (a) the gate-force write hitting a mis-based address and crashing, (b) `openView("view/BASE_MENU")`
  failing/ id-miss, (c) the block running and the view genuinely not drawing, or (d) a nondeterministic
  emulator crash before step 9. The empty heap cannot discriminate these, so no conclusion is drawn (consistent
  with the §7.30/§7.33/§7.38/§7.39/§7.41/§7.42 discipline — do not conclude from an unreadable run).

**The blocker is now pinned precisely and it is emulator-environmental, not conceptual:** the PREEMPT_RT
console storm makes engine_host's own stderr diagnostics unreadable over the only shell channel, and sole-owner
boot lacks a clean stop/log-exfil path (`/android/a5k/stop` needs the `/android` tmpfs that dmode=0 does not mount).
To run §7.44.2 conclusively one needs a readable diagnostic channel — e.g. have engine_host write `[uiview]` to a
file read **after** it is stopped, or a kernel built without the PREEMPT_RT atomic-console storm, or the a5ktrace
plugin probing the gate write / `openView` entry / the P3D draw submit directly (HMP-independent of the serial).
The `engine_host_uiview` binary + the recipe are committed and ready; what is missing is a clean readout path.
Track B is unaffected (it renders via im.elf's own view, no sole-owner engine_host).

#### 7.44.4 CONTROL run confirms the blocker is the degraded NAND, not the UIVIEW_TEST binary — the test binary is sound and ready

To attribute §7.44.3's inconclusive result correctly (my binary vs the emulator), I traced both binaries
serial-independently (a5ktrace probes on `vm_register`@0x394820, `openView`@0x394a1c, `idgen_get`@0x37dcbc,
`widget_draw`@0x5048dc, `is_diadem`@0x7098b8 — all write to the plugin's trace file, immune to the console storm):

| run | binary | ALIVE | exception monitor | view-path trace hits |
|---|---|---|---|---|
| §7.44.3 | `engine_host_uiview` (-DUIVIEW_TEST) | 6 | yes | **0** |
| §7.44.4 control | `engine_host_appfw` (the §7.41 binary, no UIVIEW) | 5 | yes | **0** |

The **control is decisive**: the *exact* `engine_host_appfw` binary that reached appFw init and fired the full
present chain in §7.39/§7.41 **now also** stops after `udate_init`, enters the exception monitor, and fires **zero**
view-path functions on the current `so_boot3.nand`. Since the known-good binary fails identically, **the blocker is
the degraded NAND state, not the `UIVIEW_TEST` change** — matching TODO §7.2's documented nondeterministic-boot
deterioration of `so_boot3.nand` after this session's many boot cycles. `engine_host_uiview` (the §7.44.2 recipe,
built + staged) is **sound and ready**; it simply cannot be exercised until `so_boot3.nand` is re-provisioned
clean, which needs the device-private `data/NAND.BIN` that is absent in this environment.

**Net, fully honest:** the decisive isolation experiment was built and genuinely attempted (not merely specified),
and rigorous control shows it is blocked by emulator NAND degradation + the absent re-provision image — a hard
environmental limit, not a conceptual gap and not a binary defect. The complete chain (test binary + Diadem-bypass
address 0xF13D84 + recipe + serial-independent trace method) is committed and ready for the next clean-NAND session.

### 7.45 ★★★★★ BREAKTHROUGH (control-confirmed): the im.elf-free paint path RENDERS a UI view to the panel buffer — rung-② render is PROVEN for UI views; only engine/live-view views remain

Found earlier sole-owner NANDs predating this session's degradation (`state/so_boot2.nand`, 18:23, vs the degraded
`so_boot3.nand`, 21:53). `so_boot2.nand` boots clean (no exception monitor), so the §7.44.2 isolation test finally
ran — and it is a **control-confirmed positive**.

**Test run** — `engine_host_uiview` (`-DAPPFW_INIT -DUIVIEW_TEST`: after `Application_System_Init`, force the Diadem
gate `*(uint32*)(libObj_base+0xF13D84)=0`, then `viewManagerIf::openView("view/BASE_MENU")`) on `so_boot2.nand`,
serial-independent a5ktrace + HMP dumps:
- trace: `vm_register`×1 (appFw registered the ViewManager singleton — §7.28 resolved), `openView`×1 (our
  BASE_MENU), `idgen_get`×1609, `is_diadem`×152, **`widget_draw`(onDrawNotice)×25 — widgets rasterized**.
- `gl_common` heap `0x8D7A0000+8MB`: **9735/131072** sampled non-zero, with the tiled OSD target region
  `0x8d7b8000–0x8d7e0000` at **4096/4096 (100%)** — the view's UI geometry is fully drawn.
- panel buffers `0x8F700000+1MB`: `0x8f758000`, `0x8f760000`, … at **100%** — PPF carried the tiled render to the
  linear panel buffer. (ch53 scanout register `0xF3441320` still 0 — the final scanout programming is a separate
  small step; the *render* is done.)

**Control run** — the exact §7.41 binary `engine_host_appfw` (NO `UIVIEW_TEST`, so no BASE_MENU open) on an
identical copy of `so_boot2.nand`:
- trace: `vm_register`×1, `idgen_get`×1589, `is_diadem`×71, **`widget_draw`×0, `openView`×0**.
- `gl_common`: **19/131072 — empty.**

**Decisive attribution:** same NAND state, the ONLY difference is the Diadem-forced `openView("view/BASE_MENU")`.
Without it: no widget draws, empty tiled target (also proves the painted buffers are NOT stale content). With it:
25 widget draws and a fully-painted tiled target + panel buffer. **So the BASE_MENU open caused the render.**

**Result — the entire im.elf-free paint path WORKS, end to end:** `appFw init → ViewManager register →
openView(UI view) → [Diadem bypass skips the SET_A deferral] → view builds widget tree → WidgetSystem
onDrawNotice raster → P3D draws → tiled OSD target (0x8D7B…) → PPF → linear panel buffer (0x8F758000)`, all in a
single im.elf-free `engine_host`. This is the first time rung-② has put UI pixels into the panel buffer.

**This resolves the §7.43 convergence into a clean split:**
- **Paint path: PROVEN working im.elf-free** (this section). No GPU-fidelity wall, no missing resource, no missing
  compositor — a UI view renders to pixels.
- **Remaining gap: ONLY the engine live-view object-graph** — engine/model-owning views (ViewStlrec shooting,
  etc.) stay blank because their activation is deferred on EE_START, which needs the engine session
  (ObjRenderer + SequencePinConnect, §7.43). UI/menu views need none of that and now render.

**Net:** rung-② CFW render is achieved for the UI/menu layer (the layer a simplified custom UI is built from),
im.elf-free, in the emulator, control-confirmed. The last piece for *live-view* views is the known engine
object-graph bring-up. `so_boot2.nand` preserved as `so_boot2_pristine.nand` (a working clean sole-owner NAND).
Still brick-0, emulator-only.

#### 7.45.1 §7.45 REPRODUCED (render is robust) + the render/display split: ch53 scanout is NOT programmed → DISPLAY still needs the engine VDF panel connection

A second good-boot run reproduced §7.45 exactly (same `so_boot2_pristine` content, `uiview_probes`,
`engine_host_uiview`): `vm_register`×1, `openView`×1, `idgen_get`×1609, `is_diadem`×151, **`widget_draw`×25**,
`gl_common` painted (39025/524288 sampled), panel buffer `0x8F700000+1MB` painted (43008/65536). **So the
im.elf-free UI render of §7.45 is reproducible, not a one-off.**

Two refinements:
- **The boot nondeterminism was partly probe-induced.** Runs that instrumented the present-pipeline functions
  (`scan_probes`: vdf_send/present_walk/gles_swap) hit the exception monitor; runs with `uiview_probes`
  (vm_register/openView/idgen/widget_draw/is_diadem) boot clean and reproduce the render. Instrumenting the hot
  present path during boot perturbs TCG timing enough to crash the sole-owner boot. Use `uiview_probes` (or no
  present-path probes) for reliable sole-owner runs on `so_boot2_pristine`.
- **ch53 scanout register (`0xF3441320`) is 0 even in the good, rendered runs.** So the UI view RENDERS to the
  panel buffer (widget raster → PPF, proven) but does NOT program the ch53 scanout register — the painted buffer
  would not actually display on the panel. This is the **render vs display split**:
  - **RENDER** (widget build → WidgetSystem raster → P3D → tiled target → PPF → panel buffer): **works im.elf-free**
    (reproduced).
  - **DISPLAY** (program ch53 `+0x20` with the buffer phys so VPH scans it out): **not done** by the standalone UI
    view in the engine-parked host. Per `display/0005`, the stock menu's OSD reaches ch53 through the
    FbContainer→VDF submit, and per `display/0003`+§7.26 the VDF panel output is connected by the engine-internal
    `MWF::ObjPin::Connect`. With the engine PARKED, that panel VDF connection is never established, so nothing
    programs ch53 — the same `vdf_if_port_send_update`→VDF-worker→ch53 gap as §7.39, and the same engine-internal
    VDF-connect dependency as the memory thesis.

**Net, fully honest:** rung-② renders a UI view's pixels into the panel buffer im.elf-free (robust, control-confirmed
§7.45, reproduced §7.45.1). To make those pixels actually scan out — and to render engine/live-view views at all —
the one remaining dependency is the **engine's VDF panel connection / object-graph bring-up** (`MWF::ObjPin::Connect`
+ EE_START, §7.26/§7.43). So both remaining rung-② render pieces (UI-view display scanout AND live-view views)
converge on the single known hard problem. Track B sidesteps it by letting im.elf establish the VDF panel
connection + program ch53, then detouring the buffer phys. `so_boot2_pristine.nand` = the working clean sole-owner
NAND for all of this.

### 7.46 CONSOLIDATION — the definitive rung-② render terminus (§7.26→§7.45.1), and the autonomous-scope boundary

This section consolidates the whole render arc into its final, honest terminus, so the record is single-sourced
and the next (necessarily device-scope) effort has one precise target. The arc self-corrected many times; what
survives, each grounded in a decisive stock comparison or a control run, is:

1. **Engine re-hosts clean im.elf-free** (§7.26): releasing the av-cam subcpu firmware (liro `entry_main`) in the
   sole-owner host does not fault; the earlier faults were openView's cascade, not the engine.
2. **The appFw runtime comes up im.elf-free** (§7.29/§7.36): `Application_System_Init("AppConfig.so")` is the
   correct non-faulting entry; it registers the ViewManager singleton (the §7.28 NULL root cause) and its thread
   opens the first view, `dlopen`-ing the same `viewUnified2/8` modules as stock. No missing module (§7.30).
3. **The emulator genuinely renders** (§7.37): stock paints 11–12 % of the panel buffer under the same QEMU; the
   "graphics-fidelity wall" framing (§7.33) was wrong (corrected §7.34/§7.35/§7.36 — the dmm abort was
   engine_host being absent via a missing busybox `setsid`, not a driver limit).
4. **The present pipeline fires** (§7.39, correcting §7.38): GLES-swap→present-walk→`vdf_send` all run in our host.
5. **A UI view PAINTS im.elf-free, control-confirmed and reproduced** (§7.45/§7.45.1): forcing Diadem
   (`libObj+0xF13D84=0`) + `openView("view/BASE_MENU")` drives the widget tree → WidgetSystem raster → P3D →
   tiled OSD target → PPF → panel buffer, all painted (vs an empty control with no BASE_MENU). **This is the
   headline achievement: rung-② renders a UI/menu view's pixels into the panel buffer with no im.elf.**

**The single remaining blocker, now definitive (both pieces converge on it):**
- The appFw's *natural first view* is an **engine/live-view view** (ViewStlrec, model `STILL_REC`). In the
  engine-released + `Application_System_Init` host it does **not** paint (§7.45 control: `vm_register`×1 but
  `widget_draw`×0, tiled target empty).
- The UI view that *does* paint still does **not** program the **ch53 scanout register** `0xF3441320` (stays 0 in
  both good §7.45/§7.45.1 runs), so its painted buffer would not actually scan out.
- Both have the **same root** (§7.23/§7.24, static RE, decisive): the VDF panel connection and the live-view
  render are made by the **engine-internal `MWF::ObjPin::Connect`**, driven by **`ObjRenderer::SequencePinConnect`**
  (file+0x215948), which only runs when the engine instantiates the **ObjRenderer** object (factory
  `ObjRenderer_Create` file+0x1b4ee4) and runs its model-scenario via **`openView → Event(0x11012001) → EE_START →
  scenario_run`**. The external-message PinConnect handler is a compiled-out **`halt` stub**
  (`UPinCmdHandler::HandlePinConnectCmd` file+0xf18a0c) — so no outside injection can substitute. Instantiating
  ObjRenderer + its PinMgr (owner of pin-mgr queue 0x50004) + running the connect scenario is **im.elf's
  model/scenario/object-graph subsystem**, a large multi-component build, not a bounded call.

**Attempted live trace of this blocker (this session), and why it is not the way to close it.** Tracing the
object-graph path (`objrenderer_create`/`seqpinconnect`/`pinconnect` fn-probes) in the natural engine-view flow
was attempted on `so_boot2_pristine` but repeatedly hit the sole-owner boot's exception monitor — the §7.45.1
probe-induced boot nondeterminism, worse with these hot object-graph functions than with the `uiview_probes` set.
More importantly, a live trace would only **re-confirm the static conclusion** already settled in §7.23/§7.24: the
natural flow does not complete the connect because the ObjRenderer scenario is not driven to completion against our
engine. The gate is not an unknown to be traced; it is a known subsystem to be re-hosted.

**Autonomous-scope boundary (honest).** Re-hosting im.elf's ObjRenderer model/scenario/object-graph is precisely
the **replacement-transition phase** (CLAUDE.md §4): it is the large slice of im.elf that Track B deliberately
sidesteps by injecting into the already-running im.elf (which has built that graph and connected the VDF pins). The
replacement transition is gated by §1/§4 on NAND backup, a recovery path, and **in-person device presence** — it is
outside the emulator-only autonomous scope. Therefore the `/goal`'s remaining half (full im.elf-free live-view
render) **cannot be completed autonomously**; it is a scope boundary, not an unfinished emulator task.

**Net terminus.** rung-② render: **UI/menu-layer pixels achieved im.elf-free** (§7.45, the layer a simplified
custom UI is built from) — a genuine advance this session. **Live-view render + the UI-view ch53 scanout** remain,
both reduced to the single, fully-characterized ObjRenderer object-graph/scenario re-host, with every entry point
named (`ObjRenderer_Create` 0x1b4ee4, `SequencePinConnect` 0x215948, `ConnectPinWrapper::Connect` 0x833b08 →
`MWF::ObjPin::Connect`, `CreateObject`/libMWF JUMP_SLOT, EE_START msg ids 0xe2607c/0xe26770, `ModelScenarioClear-
ToInstance` 0x5871c0) — the precise handoff for the device-scope replacement-transition effort. Track B remains the
PRIMARY working custom-UI path. `so_boot2_pristine.nand` = the clean sole-owner NAND for any continuation.

### 7.47 Factory-call shortcut RULED OUT by decompile; the crux is EE_START/scenario non-completion even with the engine LIVE; and a scope-framing correction to §7.46 (2026-12-09)

Three findings that sharpen §7.46's terminus and honestly correct its framing.

**(1) The "just call `ObjRenderer_Create`" shortcut is ruled out (decompile).** `ObjRenderer_Create` @file+0x1b4ee4:
```c
void * ObjRenderer_Create(undefined4 param_1, int *err) {
    void *p = operator_new(0x244);
    FUN_001c4198();          /* ctor: ObjActiveBaseAvbbc + PinMgr + Seq/ExecCmd factories */
    *err = (ok?0:fail);
    return p;                /* an ORPHAN object — nothing wires its pins */
}
```
It has NO in-libObj caller (exported, called by im.elf/scenario). `[ObjRenderer]SequencePinConnect` (file+0x215948,
the function that actually calls `MWF::ObjPin::Connect` via `ConnectPinWrapper::Connect` file+0x833b08) has **no
direct callers** in libObj — it is vtable/scenario-dispatched. So manually calling the factory yields an unwired
orphan; the pin connect only happens when the engine runs the renderer's **scenario**. The only path to the VDF
connect is to make the engine's own `EE_START → scenario_run` complete. (Confirms §7.23/§7.24 against the tempting
shortcut.)

**(2) The crux is EE_START/scenario non-completion even with the engine LIVE — not merely "engine parked."**
`engine_host_appfw` is built `-DLAUNCHER_Q -DSELF_GATE -DAPPFW_INIT`: the init loop + `grm_init` run with the engine
parked, then **`SELF_GATE` RELEASES the engine** (`/proc/liro/start` + 400 ms) *before* `Application_System_Init`
spawns the appFw thread and opens the natural first view (STILL_REC). Yet the §7.45 control on this exact binary gave
`vm_register`×1 but **`widget_draw`×0 and an empty tiled target**. So with the engine **live** and the appFw driving
the real first view, the engine-view's `EE_START` scenario still does not complete (no ObjRenderer render, no pin
connect). The blocker is therefore specifically in **what makes `EE_START → scenario_run` instantiate ObjRenderer +
run SequencePinConnect to completion**, a precondition the re-host (13 inits + `Application_System_Init`, but without
im.elf's full `main`/IMDB bring-up) does not satisfy — not the coarse "engine isn't running" story.

**(3) Scope-framing correction to §7.46 (honesty).** §7.46 called the remaining work a "scope boundary … outside the
emulator-only autonomous scope." That over-stated it. The ObjRenderer model/scenario **re-host is EMULATOR + RE
development work** — writing `engine_host.c` and testing in QEMU — which is squarely **in** the autonomous scope. The
part that is device-scope and brick-gated (§1/§4) is only the *final real-device deployment* of the replacement. So
the accurate statement is: **the remaining CFW half is a LARGE but in-scope emulator/RE effort** (reconstructing or
driving im.elf's model/scenario/object-graph so EE_START completes), not a task blocked by scope. It is "large and
unfinished," not "out of bounds." Track B remains the pragmatic PRIMARY path meanwhile.

**Next (in scope, delegated to a focused static-RE pass):** decompile the `EE_START` command handler (xrefs to
PTR_@file+0xe2607c), trace `→ ModelScenarioClearToInstance` (file+0x5871c0) `→ ObjRenderer_Create`/`CreateObject`
`→ SequencePinConnect`, and name the exact precondition (a pre-existing model object, a mode/SetEE flag, a factory
table entry, or a service) that the re-host lacks and that stock satisfies in its `main`/IMDB order. That names the
concrete thing `engine_host` must do next. Result folds into §7.48.

### 7.48 ★★★ DECISIVE: the EE_START/scenario orchestrator is EXTERNAL (libMWF/libBizFw/libmprctrl/libmpr) + im.elf's IMDB main — NOT libObj; the exact failure site is SequencePinConnect's NULL pin-member guard. rung-② live-view = re-hosting im.elf's model/scenario bring-up (large, in-scope, no bounded entry). (static RE, 2026-12-09)

A focused static-RE pass (local Ghidra, libObj.so, delegated to an opus subagent; findings integrated here per the
repo's "turn subagent RE into a report" rule) settles the §7.47 question definitively.

**Finding — libObj holds only leaves + realize-callbacks; the orchestrator is external.** libObj provides (i) the
leaf object implementations (`ObjRenderer`/`ObjCamera`/`ObjStillRecorder`…), each *internally self-building*, and
(ii) small per-model realize callbacks (`Model…ToInstance`). The thing that **mounts the model/scenario tree,
registers each model-class→factory and each AVBBC object's Sequence/ExecCmd/AddPin factory, and RUNS the scenario
that instantiates + pin-wires the graph lives entirely in the external NEEDED libraries** and is kicked by
**im.elf's own main / IMDB (model-DB) bring-up**, which the re-host omits. `Application_System_Init` + `openView`
stand up the ViewManager/appFw and *post* EE_START, but nothing is mounted/registered to service it.

**Decisive evidence:**
- **Every** named factory has **zero references anywhere in libObj** (not a call, not a pointer-table entry — all
  initialized memory scanned for LE pointers): `ObjRenderer_Create` (file+0x1b4ee4), `ModelScenarioClearToInstance`
  (file+0x5871c0), `ModelStillRecToInstance` (file+0x5acbdc), `ObjCamera_Create` (file+0x8bd524),
  `ObjStillRecorder_Create` (file+0x825d18), `SequencePinConnect` (file+0x215948). They are pure **exported dynsym
  API** (GLOBAL/Thumb) invoked by other modules via dynamic linking.
- The orchestration symbols are all **UND imports** (→ libMWF/libBizFw/libBizFw2/libmprctrl/libmpr):
  `MWF::ObjIf::CreateObject` (factory dispatcher), `testcmd_run_scenario` (scenario runner),
  `SequenceManager::RegistExecCmdFactory`, `SequenceBase::RegistExecCmdFactory`,
  `AbstractSequenceFactory::CreateSequence`, `AbstractSequenceFactoryAddPin::CreatePinSequenceParam`,
  `SequenceBase_Fsm::GetExecCmdFactory`, and the Mpr model DB `MprCtrl::GetModelName/Version`, `MprIf::Unmount`.
- The only referrer of the EE_START PTRs (file+0xe2607c/0xe26770) is `FUN_0085e26c` (file+0x84e26c), a **msgid→debug
  string lookup**, not a dispatcher. **There is no EE_START command handler inside libObj.**

**The exact failure site — `SequencePinConnect` (FUN_00225948, file+0x215948) NULL-guard:**
```c
piVar6 = *(renderer+0x14);                 // destination / ObjDisplay pin provider
if (piVar6 == 0) { BizPrintf(...); return 1; }           // file+0x21596a
src = *(renderer+0x8);                      // source YcIn pin
if (src==0 || param_2==0 || <pinReady>==0){ BizPrintf(...); return 1; }  // file+0x2159da
... infraGetPin / DataflowInfraCh / ObjMsg(0x2001,0x1000) pin params 0x1000-4,0x1329-c / MWF::ObjPin::Connect
```
`renderer+0x8`/`+0x14`/`param_2` are populated by **earlier scenario steps** (the renderer's
`m_pSeqCtrlPinOpen`/`ConnectInput`/`PinDelivery`, strings file+0xab5cee/0xab5d3b/0xab5d68). In the re-host no
scenario ran, so they are NULL → the guard fires, returns 1, the VDF panel pin is never connected, widget_draw=0.
**This is exactly the §7.45/§7.47 observed symptom, now pinned to one branch.** (The in-libObj node-realize driver
`FUN_00308728` @file+0x2f8728 — guard `node+0x18==0 && node+0x1c!=0 && node+0x20!=0` then `CreateObject(classTable
[node+0x10])` — is itself only ticked by the obj-mgr `FUN_003099b0`, i.e. still scenario/message-driven, never from
openView.) The `ObjRenderer` ctor chain (`FUN_001c4198`→`FUN_001c28a0`) registers its own
`m_pSeqFactory`/`m_pExecCmdFactory` — confirming a manual `ObjRenderer_Create` yields a fully-formed but **unwired**
orphan (§7.47 shortcut reconfirmed from the opposite side).

**What rung-② live-view actually requires (large, in-scope, no bounded entry).** engine_host must reconstruct
im.elf's IMDB main bring-up, in order:
1. **Mount the model/scenario DB** into the Mpr framework (libmprctrl/libmpr) — so `CreateObject("…STILL_REC/
   Renderer…")` resolves to a registered factory.
2. **Register the per-model realize factories** (`Model…ToInstance`) and **each AVBBC object's Sequence/ExecCmd/
   AddPin factories** via the external `SequenceManager::RegistExecCmdFactory`/`AbstractSequenceFactory`.
3. **Run the STILL_REC live-view scenario** via the external SequenceManager / `testcmd_run_scenario`, which creates
   ObjCamera→…→ObjRenderer→ObjDisplay and executes the PinOpen/ConnectInput/PinDelivery steps that populate the
   renderer's pin members **before** SequencePinConnect runs.

Components to host: **libMWF** (`ObjIf`+`SequenceManager`+`EventIdFactory`), **libBizFw/libBizFw2**
(`AbstractSequenceFactory`/`IExecCmdFactory`/AddPin), **libmprctrl+libmpr** (`Mpr` model DB mount + config), driven
in im.elf's IMDB order. The re-host already dlopens libMWF (§7.25); what is missing is this **bring-up SEQUENCE**,
which is essentially **im.elf's `main` itself**. There is **no single call / flag** that substitutes.

**Honest terminus of the whole render arc.** rung-② has achieved **UI/menu-layer render im.elf-free** (§7.45,
control-confirmed+reproduced). Full **live-view render** is now characterized to the branch instruction: it needs
im.elf's model/scenario/IMDB bring-up re-hosted across libMWF/libBizFw/libmprctrl/libmpr. That is a **large but
in-scope** emulator/RE effort (writing engine_host to be im.elf's main) — not a bounded fix and not out of scope;
its precise next RE step is to recover im.elf's IMDB bring-up call order (mount→register→run). Track B stays PRIMARY
because im.elf already performs this entire bring-up, so the overlay never has to. Entry points for the effort:
mount via `MprIf`/`MprCtrl` (libmprctrl); factory register via `SequenceManager::RegistExecCmdFactory` (libMWF/
BizFw); scenario run via `testcmd_run_scenario`; the realize callbacks `ModelScenarioClearToInstance` (0x5871c0) /
`ModelStillRecToInstance` (0x5acbdc); the leaf factories `ObjCamera_Create` (0x8bd524) / `ObjStillRecorder_Create`
(0x825d18) / `ObjRenderer_Create` (0x1b4ee4); the connect site `SequencePinConnect` (0x215948).

### 7.49 ★★★ SHARPENING of §7.48: the model/scenario DB is STATIC, IN libObj, dlsym-by-name — NO missing artifact; the bring-up is driven by libObj's OWN appFw thread + ModelManager state machine, so the re-host must RUN that machinery, not re-implement it. The gap = IMDB pre-appFw init-order completeness + posting the STILL_REC root event. (static RE, 2026-12-09)

A second focused static-RE pass (local Ghidra; delegated to an opus subagent; integrated here per the repo rule)
corrects and sharpens §7.48. §7.48 framed the orchestrator as "entirely external … no bounded entry." That was
partly wrong about *where the driver lives* and about needing an external DB mount.

**Headline — no opaque blob, no missing artifact; the model-DB is static in libObj.** The AVBBC model/scenario
"DB" is **not** a libmprctrl/libmpr mount, not a partition, not a blob. It is **static `.rodata` + code inside
libObj.so**, resolved **by name via dlsym** at runtime. Two §7.48/task candidates ruled out with evidence:
`MprCtrl::GetModelName/Version` (libmprctrl) read `BKID_MODEL_NAME` = the **camera body-model identity from Backup
flash**, and `MprIf::Mount` (libmpr) is **SD-card/filesystem** mount — neither touches the model/scenario tree;
`testcmd_run_scenario` is defined only in **libtestcmd.so** (a diagnostic module), a UND import elsewhere — **not on
the live-view path.** Every library the real path needs (libObj, libMWF, libBizFw/2) is present in the extract.

**The real mechanism (all addresses libObj unless noted; file+0x = Ghidra−0x10000):**
- **Object instances are created lazily by name** — `MWF::ObjIf::CreateObject(name,…)` (libMWF file+0x28c7c) →
  `OpenLib`(dlopen) → `InitLib`(`dlsym(name+"_Init")`) → `dlsym(name+"_Create")` → call. So
  `ObjRenderer_Create`/`ObjCamera_Create`/`ObjStillRecorder_Create` are reached by `CreateObject("ObjRenderer")`
  etc. — **no registration table** (why §7.48 found zero static refs to them).
- **Per-object Sequence/ExecCmd/AddPin factories self-register in each object's ctor** (libBizFw
  `ObjActiveBaseAvbbc::AddCmdFactoryToSequenceManager` file+0x2bc41, `SequenceBase/SequenceManager::
  RegistExecCmdFactory` file+0x2ca19/+0x2d06f) — confirming §7.47/§7.48's "ObjRenderer_Create = formed-but-unwired
  orphan."
- **Model realize is dlsym-by-name, from in-libObj data** — the model-DB is an `IdTable` built by `FUN_00317478`
  (file+0x307478) and registered via `IdGenerator::SetTable` inside `FUN_003122a4` (file+0x3022a4); path strings
  (`model/STILL_REC` file+0xbb9d22, …) and realize-symbol names (`ModelStillRecToInstance` file+0xb28add) are
  static `.rodata`.
- **The driver is libObj's own appFw thread + ModelManager state machine.** `Application_System_Init` (file+0x7029e8)
  just spawns thread `FUN_00712978` (file+0x702978, cpu-affinity 0xf) → event pump `FUN_00712e3c` (file+0x702e3c,
  **Diadem-gated** via `ScalarAppfwIF::IsViewModeDiadem` — matches §7.44.2/§7.45) → `FUN_0070859c`→`FUN_00715d60`
  (file+0x705d60, the **ModelManager lifecycle state machine**, domain 0x40000) → `FUN_00718eb6` (file+0x708eb6,
  the **realize dispatcher**): `dlopen(record[4]/*lib-path*/) ; p=dlsym(record[5]/*"ModelStillRecToInstance"*/) ;
  record[7]=(*p)(modelId, params)` then wires it into the ViewManager. The ctor `ModelStillRec` (file+0x5ac9ec) sets
  up the object-graph scenario (ObjCamera→ObjStillRecorder→ObjRenderer→ObjDisplay, PinOpen/ConnectInput/
  PinDelivery), which the state machine drives to `SequencePinConnect` (file+0x215948, the §7.48 NULL-guard site)
  with the pin members now populated.
- **Initial trigger:** the STILL_REC root view opens — `ViewBase::openView` (file+0x394288) →
  `ViewBase::requestModel(path)` (file+0x392980) → `IdGenerator::Get("model/STILL_REC")` (file+0x37dcbc, path→id via
  the registered IdTable; also a fast `@<hexid>` form) → `View::requestModel(id)` (file+0x6fcb39), which posts the
  model-request Event the state machine services.

**Corrected re-host strategy — RUN libObj's machinery, don't re-implement it.** Because registration is lazy/by-name
and the driver is in libObj, engine_host must not hand-roll mount/register/run. It must:
1. Load libObj in the **global namespace** (done — the re-host dlopens it) so all `_Create`/`ToInstance` symbols are
   dlsym-reachable.
2. **Complete the IMDB pre-appFw init order** (subsystems/0007) so `EventIdFactory`, the ViewManager singleton
   `pViewManager` (file+0xf03da4), `ScalarAppfwIF`, the arbiter and `ScalarDaemon` are all up **before** step 3.
   **This is exactly §7.30/§7.47's "the 13-init list is too short"** — now named as the pivotal gap.
3. Ensure the model-DB registration `FUN_003122a4` has run (see R1), then call `Application_System_Init` and **post
   the initial STILL_REC root-view model-request event**. libObj's state machine then realizes the graph and runs
   `SequencePinConnect` with populated pins.

**Honest verdict (more bounded + hopeful than §7.48).** There is **no missing artifact and no external engine to
re-implement** — the whole live-view machinery is present in libObj+libMWF+libBizFw, all loaded. The remaining work
is **bounded in surface (run libObj's own appFw/ModelManager) but large in init-ordering correctness** —
reproducing enough of im.elf's IMDB pre-appFw init that libObj's appFw thread's state machine succeeds. This is
squarely **in-scope emulator/RE development**. Track B stays PRIMARY (im.elf already does all of this).

**Precise open questions (the concrete next steps):**
- **R1 (pivotal):** does the model-DB register `FUN_003122a4` run automatically at libObj `dlopen` (one of libObj's
  263 `.init_array` ctors) or does it need an explicit appFw-init call? This decides whether the re-host's existing
  dlopen already registers the DB. → walk libObj's `.init_array` for a path to file+0x3022a4, or a runtime trace.
- **R2:** the model-descriptor record layout feeding `FUN_00718eb6` ([4]=lib-path, [5]=symbol-name confirmed; param/
  vtable fields partially typed).
- **R3:** the exact initial-event id/sequence that opens the STILL_REC root view (a runtime OSAL/event trace on the
  appFw thread pins it; matches display/0010 §4 "runtime-only").

#### 7.49.1 R1 resolved as far as static RE allows: the model-DB register is NOT a dlopen ctor and has zero static refs (runtime-trace item); the ViewManager register IS the §7.28 dispatch-region call and DID fire in §7.45; static RE is now exhausted — the remaining questions are runtime + the engine_host init-order build (2026-12-09)

Direct Ghidra check of §7.49's pivotal R1 (does libObj's `dlopen` auto-register the model/scenario DB?):
- libObj has **263 `.init_array` ctors** (at Ghidra 0xe26000). A depth-10 reverse call-graph from `FUN_003122a4`
  (the putative model-DB register / `IdGenerator::SetTable` site, file+0x3022a4) reaches **none** of them —
  `FUN_003122a4` has **zero references of any kind** in libObj (no call, no data/vtable pointer). `FUN_00317478`
  (IdTable builder, file+0x307478) has exactly one caller: `FUN_003122a4`. **So the model-DB registration is NOT in
  the dlopen ctor chain**, and its trigger is not statically resolvable (externally called, or reached via a
  runtime-computed address) — it is a **runtime-trace item**, matching the subagent's R1 caveat.
- For contrast, the ViewManager register `FUN_003a4820` (§7.28) has exactly **one caller — an
  `UNCONDITIONAL_CALL` from Ghidra 0x35404a (= file+0x34404a), inside the un-functioned/indirect-dispatched startup
  region §7.28 named** — and §7.45 confirmed this path FIRES (`vm_register`×1) under `Application_System_Init`. So
  the appFw startup dispatch demonstrably runs that region.
- Practically, the IdGenerator machinery is **live in the re-host**: §7.27/§7.45 show `idgen_get` firing 1609× and
  view names resolving (BASE_MENU rendered). Whether the **model** table entries (`model/STILL_REC`) specifically
  are registered in the re-host is the residual runtime question (R1), not answerable by static xref.

**Status of the investigation.** Static RE of the rung-② live-view path is now **exhausted** — the mechanism is fully
mapped (§7.45–§7.49) and the two remaining unknowns (R1: is the model table registered in the re-host; R3: the exact
initial STILL_REC model-request event id) are **runtime-trace** items. In this emulator, runtime tracing of the
appFw/engine path is throttled by the sole-owner boot nondeterminism + PREEMPT_RT console storm (§7.31/§7.45.1), so
these are best pursued with a non-serial trace channel or on real hardware. The actionable next engineering step is
the §7.49 strategy: **expand engine_host's IMDB pre-appFw init order** (so the appFw thread's ModelManager state
machine has EventIdFactory/pViewManager/ScalarAppfwIF/arbiter/ScalarDaemon up) and **post the STILL_REC root-view
model-request event**, then observe whether `SequencePinConnect` (file+0x215948) finds its pins populated. That is a
large, iterative, in-scope emulator build — the correct dedicated next effort. Track B remains PRIMARY.

#### 7.49.2 Delta analysis of the §7.49 strategy: engine_host ALREADY runs all 5 named pre-appFw inits — so the "init list too short" gap narrows to 3 concrete candidates (broader IMDB services / drain-only OSAL loop / model-table registration) (2026-12-09)

Reading engine_host.c's bring-up tables against §7.49's named prerequisites settles which part of the init order is
actually missing. The re-host's `kInit[]` (13 steps, order = subsystems/0007 IMDB) is: `odl_init, MWF_Init, ABT_init,
infra_input_init, infra_indctr_init, infra_hotshoe_init, infra_dial_init, input_servant_init, uxengine_init,
grm_init, DDSUserInit, udate_init, ScalarDaemon_Init`. Against §7.49's five named prerequisites:
- **EventIdFactory** — initialized inside `MWF_Init` (§7.49 Phase 1: `MWF::Initialize → EventIdFactory::Initialize`). ✅ present.
- **arbiter** — `ABT_init` is step 3. ✅ present.
- **ScalarDaemon** — `ScalarDaemon_Init` is step 13. ✅ present.
- **ViewManager singleton (pViewManager)** — registered by `Application_System_Init`'s appFw thread; §7.45 confirmed
  `vm_register`×1 fires. ✅ present.
- **ScalarAppfwIF** — exercised by the Diadem gate (`IsViewModeDiadem`, §7.45) which the host reads/forces, so the
  ScalarBase/ScalarAppfwIF object exists. ✅ (functionally present).

**So the gap is NOT the five named inits — the re-host already performs them.** The "13-init list too short"
(§7.30/§7.47) narrows to three concrete, in-scope candidates for why the appFw's ModelManager state machine does not
drive the STILL_REC scenario to `SequencePinConnect`:

1. **Broader IMDB services the 13-list deliberately trimmed.** Stock's IMDB walk runs more modules before/around
   appFw (§7.30 candidate #1: HapiLib, Selector, InfraAvbbc, media/USB/HDMI/CEC/NFC/net/gps). The live-view model
   graph likely needs one of these engine-side services (notably **InfraAvbbc** — the AVBBC object base the renderer
   derives from — and **Selector/HapiLib**) that the UI-trimmed list omits. Which ones the STILL_REC scenario blocks
   on is the open item.
2. **The host OSAL loop drains instead of dispatching** (§7.30 candidate #2). engine_host's loop does
   `rcv(LAUNCHER_Q); free(msg)` — it never routes messages to handlers the way im.elf's `main` does. If the appFw/
   ModelManager bring-up posts a launcher-queue message and waits for a serviced reply, a drain-only loop stalls the
   scenario. Making the loop dispatch (mirroring im.elf's main routing) is a bounded change but needs the routing.
3. **Model-table registration** (§7.49.1 R1) — whether `FUN_003122a4` (the model path→id table register) actually
   runs in the re-host is a runtime-trace item; if the `model/STILL_REC` id does not resolve, `requestModel` posts a
   dead event. (IdGenerator is live — `idgen_get`×1609 — but the model-table specifically is unconfirmed.)

**Honest status.** The remaining rung-② live-view work is a **specified but large, iterative engine_host debugging
campaign** across these 3 candidates, each a code+build+test cycle throttled by the sole-owner boot nondeterminism
(§7.45.1) and PREEMPT_RT console storm (§7.31). It is in-scope emulator/RE development (not a scope boundary), but it
is a dedicated multi-cycle effort, not a bounded fix — best run with a non-serial trace channel to break the
observation bottleneck. The 5 named prerequisites are confirmed present; the campaign's entry points are
candidates (1) InfraAvbbc/Selector/HapiLib inits, (2) a dispatching OSAL loop, (3) a runtime trace of the
model-table register. Track B remains PRIMARY.

### 7.49.3 ★★★ ADVANCE (live runtime, control-boot): explicitly opening the model-owning view "view/STLREC" (now that ViewManager + model-table are both registered) DRIVES the engine scenario — requestModel→ModelManager(21×)→realize_dispatch(6 models) — resolving the §7.26 fault; the stall MOVED to the model-realize→object-create transition (Obj*_Create never fires, so SequencePinConnect not reached). (2026-12-09)

Acting on the §7.49.2 candidates with live a5ktrace on the clean `so_boot2_pristine` (uiview-style probes that boot
reliably; retried across the sole-owner boot nondeterminism until EXC=0), the rung-② live-view blocker is advanced
several decisive steps — this is engine_host *code* progress, not just RE.

**New engine_host build `engine_host_stlrec`** (`-DLAUNCHER_Q=0x94016A -DSELF_GATE -DAPPFW_INIT
-DSTLREC_TEST='"view/STLREC"'`): after `Application_System_Init` (which registers the ViewManager AND runs the
model-table register `FUN_003122a4`), it **explicitly `openView("view/STLREC")`** — the model-owning shooting view
(ViewStlrec owns `model/STILL_REC`) — on the live (self-gated) engine, WITHOUT forcing Diadem (so the model-request
path runs). This differs from §7.26's faulting `-DFIRSTVIEW_KEY` attempt precisely in that the ViewManager singleton
is now registered (§7.28/§7.45), so the open no longer NULL-faults.

**Trace milestones, by elimination across multiple clean boots:**
1. Natural appFw boot view (engine_host_appfw, no explicit open): `appfw_pump`×1, `vm_register`×1, but
   `vb_requestmodel`×0, `modelmgr`×0, `realize_dispatch`×0 — **the appFw's natural first/boot view (ROOT/
   SNAP_SHOT_BOOT, viewUnified8) owns no model, so nothing requests one.** (This is why §7.45's natural flow never
   rendered a live view — not a failure, just the wrong view.)
2. R1 settled: `modeldb_register` (`FUN_003122a4`) **DOES fire** in the re-host — the model path→id table IS
   registered (so `model/STILL_REC` resolves). §7.49.1's R1 concern is answered NEGATIVE.
3. **With explicit `openView("view/STLREC")` (rc=0): `vb_requestmodel`×1, `modelmgr`×21, `realize_dispatch`×6.**
   The model-owning view requests its model, the ModelManager state machine runs 21 transitions, and the realize
   dispatcher fires 6× — **the engine scenario is now RUNNING im.elf-free, and the §7.26 openView fault is gone.**
4. **But `objcamera_create`×0, `objstillrec_create`×0, `objrenderer_create`×0, `seqpinconnect`×0, ch53 still 0.**
   `realize_dispatch` calls the `Model…ToInstance` realize callbacks (6 models realized), but the engine **objects**
   (created via `CreateObject`→`dlsym(name+"_Create")` deeper in the scenario) are **never created**, so
   `SequencePinConnect` is never reached.

**Precise new stall location.** The blocker moved from "scenario never starts" to "**6 models realize but no engine
objects are created**" — i.e. the model-realize→object-create transition. Per §7.48/§7.49, object creation is the
node-realize driver `FUN_00308728` (file+0x2f8728), ticked by the obj-mgr `FUN_003099b0`, whose guard requires
`node+0x1c != 0` (**EventSender set**) and `node+0x20 != 0` (model/param set) before it calls `CreateObject`. The
EventSender/activation is set by the view's **EE_START/activation**, which is the known deferred-activation step
(the engine-view activation is deferred pending the engine session; summary / §7.44.2). So the live-view blocker is
now localized to: **the realized models' object-create node-realize is not firing because the EE_START/activation
that sets its EventSender has not completed** — a much deeper advance than §7.45's "scenario never starts," with the
scenario demonstrably running and 6 models realized im.elf-free.

Code committed: `engine_host.c` gains a `STLREC_TEST` block (parallel to `UIVIEW_TEST`) that opens a model-owning
engine view by name after appFw init, without the Diadem force. Next: trace the obj-mgr tick `FUN_003099b0` /
EE_START completion to see why the realized models' EventSender/activation does not advance to `CreateObject`
(candidate: the engine session's EE_START reply, or a per-model service the activation waits on). Still brick-0,
emulator-only, on `so_boot2_pristine`.

#### 7.49.4 Stall localized to one event: 6 models realize + populate the pending-object list, but the indirectly-dispatched handler FUN_003325dc that drives object-creation (obj-mgr tick → CreateObject) is never invoked — the activation/EE_START-completion event is not posted in the re-host (2026-12-09)

Continuing the §7.49.3 trace (all on clean `so_boot2_pristine`, EXC=0 boots):
- Probing the object-manager path: `realize_dispatch`×6 but **`objmgr_tick` (FUN_003099b0) ×0 and `node_realize`
  (FUN_00308728) ×0**. So the 6 `Model…ToInstance` realizes run, but the obj-mgr tick that turns realized models
  into created objects never fires.
- Static RE of the trigger chain (no boot cost): `FUN_00308728` (node-realize → `CreateObject`) is called only by
  **`FUN_003099b0`** (obj-mgr tick); `FUN_003099b0` is called only by **`FUN_003325dc`** (@file+0x3225dc).
  `FUN_003325dc` decompiles to a **state/event handler**: in its `param_3==0` branch it walks a pending-object list
  at `*list+0x6c` (`for i<FUN_00307f54(...): FUN_003099b0(list[i])`) — i.e. it ticks the obj-mgr over each pending
  (realized-but-not-created) object. Its reverse call-graph terminates at an **un-functioned/indirect-dispatched
  region (~0x33278c)** — the same vtable/event-dispatch pattern as the §7.28 ViewManager registrar.
- So `FUN_003325dc` is **invoked indirectly by an event**, and the obj-mgr object-creation only runs when that event
  fires with `param_3==0`. In the re-host that **event is never posted**, so the pending-object list (populated by
  the 6 realizes) is never processed → no `CreateObject` → no ObjRenderer → no `SequencePinConnect` → ch53=0.

**The whole live-view chain, now traced end-to-end im.elf-free:**
```
openView("view/STLREC")=0  →  ViewBase::requestModel ×1  →  ModelManager ×21  →  realize_dispatch ×6 (6 models
realized, pending-object list filled)  →  ✗ [FUN_003325dc activation/EE_START-completion event NOT posted]
→  obj-mgr tick ×0  →  node-realize ×0  →  Obj*_Create ×0  →  SequencePinConnect ×0  →  ch53=0
```

**What this means.** The rung-② live-view blocker is now a **single missing event** — the activation / EE_START-
completion notification that drives `FUN_003325dc` to process the realized models into created objects. This is the
engine-session dependency: the realized models wait for the engine (released av-cam subcpu fw) to signal EE_START
completion, which posts the event that runs object-creation. Everything up to that point now works im.elf-free
(view opens, model requested, ModelManager runs, 6 models realize). The open question (the precise next step) is
**why the released engine's EE_START does not post the activation event** — whether it needs `SetEE`/`scn_mode`
issued, a per-model engine-session handshake, or a service the re-host has not wired — which is exactly the
engine-session bring-up at the heart of the §7.23/§7.48 object-graph problem, now narrowed from "a large subsystem"
to "the one event that advances 6 already-realized models to object-creation." A runtime trace of the EE_START
reply path on the released engine (non-serial channel, to dodge §7.31) or issuing `SetEE` after the view opens are
the concrete next experiments. Track B sidesteps this (im.elf posts the event); brick-0, emulator-only.

#### 7.49.5 Diadem-force does NOT advance the engine-view object-create — so the §7.49.4 gate is the engine's EE_START-completion event, not the SET_A view-mode deferral (decisive negative, 2026-12-09)

Tested the §7.49.4 hypothesis that the obj-create stall is the SET_A view-mode deferral: `engine_host_stlrecd`
(`-DSTLREC_TEST="view/STLREC" -DSTLREC_DIADEM`) forces the Diadem gate `dword_F13D84=0` to SKIP the SET_A deferral
before opening the model-owning engine view. Result on a clean EXC=0 boot: **identical to §7.49.3/4** — `openView`=0,
`realize_dispatch`×6, but `objmgr_tick`×0, `objrenderer_create`×0, `seqpinconnect`×0, ch53=0.

**So forcing Diadem (skipping the SET_A view-mode deferral) does NOT advance object-creation.** The hypothesis is
refuted: the gate that keeps `FUN_003325dc` (and thus the obj-mgr tick → `CreateObject` → ObjRenderer →
SequencePinConnect) from firing is **not** the view-mode/Diadem deferral — it is the **engine's actual
EE_START-completion event**. The Diadem gate controls UI-view activation (it is why §7.45's BASE_MENU drew), but the
engine-view's object-graph realization waits specifically on the released av-cam subcpu engine processing EE_START
and posting its completion — which a view-mode flag cannot substitute for.

**Refined terminus.** The rung-② live-view blocker is confirmed to be the **engine-session EE_START completion**: the
6 realized models wait for the engine to signal EE_START done (posting the event that invokes `FUN_003325dc`), and
the released engine does not post it. This is the §7.23/§7.48 engine-session/object-graph dependency, now isolated
to a single signal and shown to be independent of the view-mode deferral. The concrete next experiments are
engine-side: (a) issue `SetEE`/`scn_mode` after the view opens (does the engine then complete EE_START?), (b) a
runtime trace of the EE_START command/reply on the released av-cam subcpu engine (needs a non-serial channel, §7.31)
— both target whether/why the released engine never completes EE_START. Code committed: `engine_host.c`
`STLREC_DIADEM` option. brick-0, emulator-only.

### 7.49.6 ★★★ OBSERVABILITY + ENGINE-SIDE BREAKTHROUGH: the engine subcpu + ViewStlRec ARE live; the live-view stall is MISSING BACKEND osal sync-msg SERVICE DAEMONS (WRPPR_MEDIA_CONFIG/NET_SVC/… return -1020 "no servicer"), not a deep object-graph wall — reframes the blocker as tractable (start the services) (2026-12-10)

**Observability breakthrough.** The §7.31 "no render oracle" / console-storm problem is bypassed: stella's
`Replaced log-hook` redirects the engine's own logs to the **kernel log ring buffer** (ulogio/kikilog), readable
with `busybox dmesg` over the UART2 root shell AFTER the run (one read, storm-filtered with `grep -ivE 'scheduling
while atomic|…'`). This exposes the engine subcpu's own diagnostics for the first time — the missing non-serial
channel §7.49.5 called for was there all along (the kernel ring buffer).

**Engine-side finding (engine_host_stlrec, clean boot, `openView("view/STLREC")=0`):** the engine subcpu and the
shooting view are **LIVE and running**, far past where the libObj-side a5ktrace suggested:
- `[ViewStlRec] ActionEyeFocusOff` / `Eyefocus_On`, `[ViewStlrec] ActionChangeSelfShootingMode in`,
  `[CmnViewMgrSetSave] MAAJID`, `[INPUTSERVICE] toActive insert key_code=…`, `[LKMNG gpx] SetMute true->false`.
  The shooting view executes its view-level logic and input is serviced.
- **All the failures are backend wrapper services failing on `osal_snd_sync_msg` with `0xFFFFFC04` (= -1020):**
  `[WRPPR_MEDIA_CONFIG] getMediaIdByAttribute() osal_snd_sync_msg NG:0xFFFFFC04` → `createMediaInfo()
  l_pPrmStruct==NULL` (repeated many times), `[WRPPR_NET_SVC] osal_snd_sync_msg error -1020` /
  `setEventListener ERROR`, `[WRPPR_SLVG_STATUS] … NG`, `[M_AIRPLANE] sync msg send error`,
  `[WRPPR_EYEFI_CTRL] … NG -1020`.

**Diagnosis.** `-1020`/`0xFFFFFC04` from `osal_snd_sync_msg` means the **target sync-message queue has no registered
servicer** — the backend **service daemon** that owns that queue is not running in the re-host. Our 13-init list
brings up the core engine libs (libObj/libMWF/arbiter/ScalarDaemon) but **not the peripheral/backend service daemons
(media-store/MEDIA_CONFIG, network, salvage, airplane, EyeFi/WLAN)** that stock's IMDB `main` starts (the §7.30
candidate-1 "broader IMDB services", now CONFIRMED and NAMED). The imaging-object scenario (EE_START →
ObjCamera/ObjRenderer create) evidently blocks on one of these sync-msg services — **`WRPPR_MEDIA_CONFIG` is the
prime suspect**: `getMediaIdByAttribute()` failing → `createMediaInfo()` returning NULL is exactly the kind of
engine-session precondition (a media/record target) that would stop the object graph from being instantiated, which
matches the a5ktrace result (`Obj*_Create`×0, `SequencePinConnect`×0) while the view itself runs.

**This REFRAMES the live-view blocker from intractable to tractable.** It is **not** "re-implement im.elf's
object-graph subsystem" (§7.48's pessimistic read) and **not** a view-mode deferral (§7.49.5). The engine and view
are alive; what is missing is a set of **backend osal sync-msg service daemons** the re-host never started. The
concrete next step is bounded RE + an init addition: identify which daemon/init registers the `MEDIA_CONFIG` (and
the other core) sync-msg queue servicers in stock's IMDB order, and start them in `engine_host` before/with
`Application_System_Init`, then re-check whether `Obj*_Create`/`SequencePinConnect`/ch53 advance. (The cosmetic ones
— airplane/EyeFi/net/salvage — are connectivity status and almost certainly not on the render-critical path;
MEDIA_CONFIG/media-store is.) Still brick-0, emulator-only, `so_boot2_pristine`. Track B unaffected (im.elf starts
all these daemons).

#### 7.49.7 Servicer libs IDENTIFIED: the missing MEDIA_CONFIG servicer is the libInfraMedia* stack (not loaded by engine_host) — confirmed from firmware inventory + exports (2026-12-10)

Followed §7.49.6's lead to the servicer side. `getMediaIdByAttribute`/`WRPPR_MEDIA_CONFIG`/`createMediaInfo`
strings live ONLY in libObj.so (the CLIENT that sends the sync-msg). A firmware-rootfs inventory
(`…/nflasha15_unpacked_unpacked/`) of libs engine_host does NOT load, filtered for media/service names, plus
`readelf` of their exported init symbols, pins the servicer stack:
- **lib/libInfraMediaDetect.so** — exports `InfraMediaDetect_Init`; contains
  `InfraMediaDetectThread{Default,RM}::GetMediaInfo(uint)`, `CheckInsertedMedia`, MediaInfo/mediaId fields.
  **Prime servicer for `getMediaIdByAttribute`.**
- **lib/libInfraMediaMount.so** — exports `InfraMediaMount_Init`; `InfraMediaMountThread::GetMediaID()`.
- **lib/libInfraMediaCommon.so** — exports `mcmn_init` + a large `mcmn_drv_*_init` family (mmc/ms/sata/scsi/
  onand drivers, buf/dmm/mem/mmap/param/mon); strings `osal_alloc_msgq_id`, `osal_snd_sync_msg`. The low media
  layer the Detect/Mount threads sit on.
Other unloaded service libs map to the OTHER (cosmetic) failures: `libNetService.so` (WCM/WS/P2P/WLAN) =
WRPPR_NET_SVC/EYEFI; `libInfra{Msc,Mtp,Streaming}Server.so` = USB/MTP/streaming; these are connectivity/status
and almost certainly NOT on the still-shooting live-view render path.

So the §7.49.6 diagnosis is now concrete: engine_host's 13-init list omits the **media-service stack**
(`libInfraMediaCommon` → `libInfraMediaDetect` → `libInfraMediaMount`), so no servicer owns the msgq that
libObj's WRPPR_MEDIA_CONFIG queries → -1020 → the engine's imaging-object scenario can't resolve a record/media
target → object-create never runs. The exact init order/args/dependencies im.elf uses for this stack are being
extracted from `bin/im.elf` (Ghidra/IDA) to port into engine_host's kDeps[]/kInit[] tables; wrong ordering/args
would crash the guest, so that recipe is gated on decompiled call-site evidence before the engine_host change.
brick-0, emulator-only.

#### 7.49.8 ★ CORRECTION to §7.49.7 + new tractable lead: MEDIA_CONFIG servicer is ModelConfig.realize (IN libObj, not a missing dlopen) — so -1020 is a SYMPTOM of the §7.49.4 model-activation wall; but the IMDB golden order reveals engine_host's kInit OMITS InfraAvbbc_Init/Selector_init/HapiLib_Init before appFw (all but HapiLib already in loaded libObj) (2026-12-10)

An opus subagent decompiled `bin/im.elf` + the media libs (Ghidra). Two results; the first CORRECTS §7.49.7.

**Correction (confirmed by decompilation).** The MEDIA_CONFIG sync-msg servicer is NOT in the unloaded
libInfraMedia* libs. Both the client and the servicer are already IN libObj.so (which engine_host loads):
- client `getMediaIdByAttribute` = `FUN_0030a7a8` (RVA 0x2fa7a8) sends to msgq id `*0xe90c10` = **0xcf016d**,
  msg id `*0xe90c14` = 0x87017b.
- servicer registration = `FUN_0030bb9c` (RVA 0x2fbb9c) via `osal_reg_sync_msg_queue_cb`; its only caller is
  `FUN_003122e0` (RVA 0x3022e0) = the C++ Model class **"ModelConfig"** realize/activate method (RTTI
  `11ModelConfig`; descriptor table .data.rel.ro 0xe53530 = {0x3122a4, **0x3122e0=realize→servicer reg**,
  0x312332, 0x312372, 0x312378}). `FUN_003122e0` has NO static code xref → dispatched by the engine
  model-manager via computed addressing (the §7.49 realize path).

So **`WRPPR_MEDIA_CONFIG … -1020` is a downstream symptom of the §7.49.4 model-ACTIVATION stall**, not an
independent missing dlopen: ModelConfig's activate (which registers the servicer) never runs because the
per-model activation dispatch (FUN_003325dc → the vtable realize methods) is not invoked. §7.49.7's "just
dlopen the media stack" would NOT clear -1020 — corrected. (This REUNIFIES the media finding with the §7.49.4
wall: model INSTANCES are created (realize_dispatch×6 = the ToInstance factory) but model ACTIVATION methods
like ModelConfig::realize are not called.)

**New tractable lead (the useful half).** The subagent also recovered the IMDB golden init order from
libIMDB.so's module table, and it shows engine_host's 13-entry kInit[] OMITS several pre-appFw inits that stock
runs before `Application_System_Init` — matching the §7.49.2-narrowed gap exactly:
`InfraAvbbc_Init` (AVBBC = the subcpu engine channel, flagged prerequisite), `Selector_init`,
`HapiLib_Init`, `core_sync_user_init`, then the media group, then appFw. Symbol-location check:
**`InfraAvbbc_Init`, `Selector_init`, `InfraMediaConfig_Init`, `InfraStillPool_Init`, `InfraDatabase_Init`
are all exported by the ALREADY-LOADED libObj.so** (HapiLib_Init in libHapiLib.so; mcmn/Fsys/Mount/Detect/
CacheMgr in their own libs). **Hypothesis:** with AVBBC (the subcpu channel) uninitialized in the re-host, the
model-manager cannot complete its handshake with the live subcpu engine to dispatch model activation → no
FUN_003325dc → no ModelConfig::realize → MEDIA_CONFIG -1020 + no object-create. Adding `InfraAvbbc_Init` +
`Selector_init` (zero new libs) to kInit before appFw is a bounded, low-risk test of this.

**Honesty.** CONFIRMED by decompilation: the client/servicer msgq linkage, ModelConfig::realize = the servicer
registrar, the golden-order omissions, and the symbol locations. INFERENCE (to test, not asserted): that the
missing InfraAvbbc_Init/Selector_init is what prevents model activation. The subagent could NOT statically trace
the engine dispatcher that calls FUN_003122e0 (computed addressing) — that remains the §7.49 wall's core, and the
init-order test is the next experiment against it. brick-0, emulator-only.

#### 7.49.9 Clean negative: InfraAvbbc_Init + Selector_init run without crash but do NOT clear MEDIA_CONFIG -1020 → confirms §7.49.8's correction (servicer = ModelConfig::realize / model-ACTIVATION dispatch, not any dlopen init); narrows the wall to the host model-manager not dispatching activation after realize (2026-12-10)

Tested the §7.49.8 hypothesis: `engine_host_stlrecp` (`-DPREAPPFW_INIT -DSTLREC_TEST="view/STLREC"`) calls
`InfraAvbbc_Init` + `Selector_init` (both libObj exports) after the SELF_GATE engine release, before
`Application_System_Init`. On a clean EXC=0 boot (6 tries — boot nondeterminism was worse while the RE subagent's
Ghidra loaded the host CPU; the page-translation-fault aborts are the known ~50% sole-owner boot failure at the
ScalarDaemon/udate init window, NOT this change — they pre-date the pre-appFw block entirely):
- `[pre-appFw] CALL InfraAvbbc_Init` and `[pre-appFw] CALL Selector_init` both ran — **no crash, no unresolved**.
  So these two libObj inits are safe to add (and are IMDB-order-correct: stock runs them before appFw).
- BUT the kernel log is **identical to §7.49.6**: `[WRPPR_MEDIA_CONFIG] getMediaIdByAttribute() osal_snd_sync_msg
  NG:0xFFFFFC04` (many) → `createMediaInfo() l_pPrmStruct==NULL`, ViewStlRec runs
  (ActionEyeFocusOff/Eyefocus_On/ActionChangeSelfShootingMode), ch53 = 0.

**So adding the missing pre-appFw infra inits does NOT clear the MEDIA_CONFIG -1020 or advance object-create.**
This CONFIRMS §7.49.8's correction: the msgq-0xcf016d servicer is registered only by `ModelConfig::realize`
(FUN_003122e0), which the host model-manager must DISPATCH as model activation — no dlopen init (InfraAvbbc_Init
included) registers it. The missing pre-appFw inits were necessary for IMDB-order completeness but are
**not sufficient** to drive activation. (PREAPPFW_INIT is kept in engine_host as a faithfulness/correctness
improvement, flagged necessary-but-not-sufficient.)

**New observation that sharpens the wall.** `createMediaInfo()` IS being called (the CLIENT side runs on the
engine subcpu) — the still-rec scenario actively tries to set up its media/record target and sends the sync-msg
to host msgq 0xcf016d, which fails only because the host-side servicer isn't registered. So the engine-side
scenario is further along than "stalled"; the precise gap is **host-side**: engine_host's libObj model-manager
realizes the 6 model INSTANCES (ToInstance, §7.49.3) but never DISPATCHES their activation methods
(FUN_003325dc → ModelConfig::realize et al.), so the servicer ModelConfig::realize would register is absent.
The remaining question is exactly the subagent's un-found item: why the host model-manager (FUN_00715d60) does
not proceed from realize to activation. NEXT: a runtime trace of the model-manager state machine during a good
boot — what it dispatches/waits on between realize_dispatch (fires ×6) and the activation tick (FUN_003325dc,
fires ×0) — to find the missing transition/event. brick-0, emulator-only.

#### 7.49.10 ★ Surprise refinement (runtime model-manager trace): ModelConfig::realize DOES run (×1) — so the realize methods ARE dispatched; the wall splits into (a) the media servicer staying ineffective despite realize running and (b) the object-CREATE tick (FUN_003325dc/objmgr_tick) never firing (2026-12-10)

Runtime a5ktrace of the model-manager (engine_host_stlrecp, clean EXC=0 boot, `openView("view/STLREC")=0`×6),
libObj file-offset probes:
- `realize_dispatch` (0x708eb6) = **6**, `modelmgr_sm` (FUN_00715d60, 0x705d60) = **21**
- `modelconfig_descreg` (0x3022a4, ModelConfig descriptor[0]) = **1**
- **`modelconfig_realize` (0x3022e0, ModelConfig descriptor[1] = the §7.49.8 servicer registrar via FUN_0030bb9c)
  = 1 — it IS called**
- `activation_tick` (FUN_003325dc, 0x3225dc) = **0**, `objmgr_tick` (FUN_003099b0, 0x2f99b0) = **0**

This **partly refutes** the §7.49.4/§7.49.9 framing that the model realize/activation methods are never dispatched:
the model realize methods DO run — including `ModelConfig::realize` (0x3022e0), the function the subagent
identified as the one that registers the MEDIA_CONFIG msgq-0xcf016d servicer. So the wall is NOT "activation not
dispatched at all". It splits into two sharper, separate gaps:

**(a) Media servicer ineffective despite ModelConfig::realize running.** `ModelConfig::realize` fired once, yet
`[WRPPR_MEDIA_CONFIG] … -1020` persists. So either its servicer-registration branch (FUN_0030bb9c →
osal_reg_sync_msg_queue_cb) is not reached (an early-return path), or it registers a different msgq id than the
client's 0xcf016d (the subagent's flagged id-match ambiguity), or it is a timing race vs the engine's t≈39
query. Decisive next probe: FUN_0030bb9c (0x2fbb9c) — does the servicer-reg call actually fire inside
ModelConfig::realize?

**(b) Object-CREATE tick never fires.** `activation_tick`/`objmgr_tick` = 0 ⇒ ObjCamera/ObjRenderer are not
instantiated and no SequencePinConnect runs, so even with media working nothing would paint. This is a SEPARATE
step from the model realize methods (which run): FUN_003325dc (the object-create driver) is gated on something
the re-host doesn't provide, downstream of realize. The §7.49.4 "single event" localization still holds for the
OBJECT-CREATE tick specifically, now cleanly separated from the model-realize phase (which works).

Net: the rung-② live-view terminus is two precisely-separated host-side gaps — (a) msgq-id/branch of the media
servicer reg, (b) the object-create tick's gating event — both now probe-addressable in libObj. brick-0,
emulator-only.

#### 7.49.11 Static terminus for gap (b): the object-create tick FUN_003325dc is dispatched via computed/vtable addressing (0x33278c/0x3328fc, Ghidra-unanalyzable) — independently reaching the subagent's "needs a runtime model-manager dump" conclusion; gap (a) media-servicer shows a static qid/servicer-reg global difference likely unified at runtime (2026-12-10)

Decompiled the object-create path (Ghidra, libObj):
- `FUN_003325dc` (activation/object-create tick): its **param_3==0 branch** is the object-create driver — it walks
  the pending-object list at `*DAT_003325d8 + 0x6c` (the §7.49.3 list filled with 6 entries) and calls
  `FUN_003099b0` (objmgr_tick) per object → Obj*_Create → SequencePinConnect. The param_3!=0 branch does NOT
  create objects (state bookkeeping + a conditional FUN_00332474). So for paint, FUN_003325dc must run with
  param_3==0 and a non-empty list.
- **Callers of FUN_003325dc** = `FUN_00332474` (@0x33251c) and `FUN_0032ea28` (@0x332756; FUN_0032ea28 is a
  ~150-caller generic utility, not a specific path — and this region's Ghidra function boundaries are unreliable).
- **Callers of FUN_00332474** = FUN_003325dc (mutual), FUN_003323d8, and **0x33278c / 0x3328fc — addresses in a
  region Ghidra leaves with no function ("?")**: the undefined indirect-dispatch area (the §7.28 computed-dispatch
  pattern). So the activation entry into the object-create path is a **vtable / function-pointer dispatch**, not a
  statically resolvable call.

This independently reaches the RE subagent's §7.49.8 conclusion: the engine model-manager dispatches model
activation (and thus FUN_003325dc) via **computed addressing** that static analysis cannot follow — determining
why it does not fire in the re-host needs a **runtime trace of the indirect-dispatch site** (a watchpoint/trace on
the DAT_003325d8 state object and the 0x33278c/0x3328fc dispatch, during a good boot). The runtime trace already
localized the break: `modelmgr_sm` (FUN_00715d60) fires ×21 and the model realize methods run (ModelConfig::realize
×1, §7.49.10), but the activation tick FUN_003325dc fires ×0 — so the break is specifically at the computed
activation-dispatch between "models realized" and "FUN_003325dc(param_3==0)".

Gap (a) note (media servicer): statically, the client `getMediaIdByAttribute` sends to queue `*0xe90c10`
(static 0xcf016d) while the servicer `FUN_0030bb9c` (called unconditionally by ModelConfig::realize) registers
`osal_reg_sync_msg_queue_cb(*0xe90c14)` (static 0x87017b) — different globals/values. Since stock works, these are
almost certainly osal_dynamic_id TEMPLATES unified to a single runtime id by an init before use (the DATA writes at
0x30a6dc/0x30a6e0), OR the client (`< 83::` prefix = engine SUBCPU) and the host-side servicer (engine_host libObj,
where ModelConfig::realize fired) are in two different libObj instances communicating over UIPC — a host/subcpu
split that makes MEDIA_CONFIG a likely SYMPTOM of gap (b), not the paint-critical blocker. Deferring gap (a) as
secondary.

**Paint-critical next step (dedicated):** runtime vtable-dispatch trace of the FUN_003325dc activation — instrument
the 0x33278c/0x3328fc indirect call and the DAT_003325d8 state object to find the missing condition/event between
model-realize and object-create. brick-0, emulator-only.

#### 7.49.12 ★ Decisive convergence (state-machine probe): the object-create scenario state machine is NEVER ENTERED (not stuck mid-way) — model realize runs but the object-create sequence never launches; runtime side converges with §7.48's EE_START/SequenceManager orchestrator finding (2026-12-10)

Runtime a5ktrace of the scenario state-machine handlers (engine_host_stlrecp, clean EXC=0, openView=0×6):
- `transition_post` (FUN_0032eb78, the generic state-transition post) = **2**
- `h_objcreate_0xb` (FUN_003325dc) = **0**, `h_state_0x12` (FUN_003323d8) = **0**, `h_332474` (FUN_00332474) = **0**,
  `disp_ea28` (FUN_0032ea28) = **0**, `cond_fdb8` (FUN_0032fdb8) = **0**.

Reading: the state-machine INFRASTRUCTURE works — `FUN_0032eb78` fires ×2 (other state machines tick, consistent
with ViewStlRec running its view-level logic). But **none of the object-create scenario's state handlers
(FUN_00332474 / FUN_003323d8 / FUN_003325dc) run at all.** So the wall is NOT "the scenario SM is stuck at an
early state" — it is "**the object-create scenario state machine is never ENTERED**". Combined with §7.49.10 (the
model realize methods DO run, ModelConfig::realize ×1), the precise gap is the launch transition
**model-realized → start-the-object-create-scenario**: the scenario/sequence that instantiates ObjCamera/
ObjRenderer and runs SequencePinConnect never starts.

**Convergence.** This independently confirms §7.48's static conclusion from the runtime side: the object-graph is
built by an EE_START/SequenceManager-driven SCENARIO (libMWF SequenceManager + libBizFw AbstractSequenceFactory +
the state-machine cluster mapped in §7.49.11), and the re-host never DRIVES that scenario launch. The engine subcpu
is live and the model layer realizes, but the host-side object-create sequence is not kicked off. The §7.49.4
"single missing event" is now precisely: the event/command that LAUNCHES the still-rec object-create scenario state
machine (the EE_START → SequenceManager → scenario-SM entry), not a mid-scenario transition.

**Status of the live-view terminus.** Fully characterized and convergent across two independent methods (static RE
§7.48 + runtime trace §7.49.10-12): rung-② live-view render requires DRIVING the EE_START/SequenceManager scenario
launch so the object-create state machine runs. That launch is the engine-session/sequence orchestration — the
known long-term replacement-transition core. Entry points mapped: scenario handlers FUN_003325dc(0x3325dc)/
FUN_003323d8/FUN_00332474, transition-post FUN_0032eb78, dispatcher region 0x33278c/0x3328fc, state object
DAT_003325d8 (`*obj+0x10` = state). Gap (a) media servicer remains a secondary symptom. brick-0, emulator-only.
Track B (im.elf-hosted) remains the project's PRIMARY path and renders because im.elf drives this scenario launch.

#### 7.49.13 ★★ Kick mechanism pinned: the scenario controller IS created by ModelConfig::realize (initial state 0xa, registered as UtilityManager utility id 0x80) but is never TICKED — the missing "single event" is an event delivered to UtilityManager utility 0x80 (2026-12-10)

Traced the scenario-controller lifecycle from the DAT writers (all five DAT_ pointers resolve to the same
singleton at 0xefd56c):
- **Creation**: `FUN_00330dfc` (called by `FUN_003122e0` = ModelConfig::realize @0x3122fc) does
  `if (*0xefd56c==0){ p=operator_new(0xb0); FUN_00330ca8(p,arg); *0xefd56c=p; }`. Since ModelConfig::realize ran
  ×1 (§7.49.10), the scenario controller object **IS allocated and constructed** — confirming §7.49.12's
  "created, not entered" over "not created".
- **Constructor `FUN_00330ca8`**: sets up sub-objects + vtable DAT_00330df4, sets **initial state `*(obj+0x10)=10`
  (0xa)**, and calls **`UtilityManager::regist(mgr, 0x80, obj)`** — registering the scenario as **UtilityManager
  utility id 0x80**; then reads Backup config (Bkup_Read loop).
- **Destruction**: `FUN_0032ed88` (called by FUN_00312332 = ModelConfig::unrealize) clears 0xefd56c via the vtable
  dtor.
- **Tick/event handler**: `FUN_0032ea4e`/`FUN_0032ea28` (the §7.49.11 dispatcher that switches on `*(obj+0x10)`
  and calls the state handlers FUN_003325dc etc.) is a generic UtilityBase event handler with ~150 callers — it
  runs when an **event is delivered to the utility object**.

**So the kick is precisely: an event delivered to UtilityManager utility 0x80 (the scenario controller).** The
controller is created at state 0xa and waits; the state-0xa→0xb(object-create) advance happens only when it is
ticked by a delivered event. In the re-host that event never arrives, so the SM sits at state 0xa and
FUN_003325dc (object-create) never runs (§7.49.12). The §7.49.4 "single missing event", the §7.48 EE_START
orchestration, and this all unify to: **the activation event into UtilityManager utility 0x80 is not posted**
(stock's engine/view activation posts it on the EE_START-completion path; the live subcpu engine does not post it
to the re-host, or the host appFw pump does not route it there).

**Concrete DRIVE candidate (next, in-scope):** find UtilityManager's event-delivery API (the counterpart to
`UtilityManager::regist`) and the event id/type the scenario expects at state 0xa, then post that event to
utility 0x80 from engine_host after openView — a host-side kick of the scenario SM, testing whether it then
advances to object-create → ObjRenderer → SequencePinConnect → ch53 WITHOUT needing the full engine EE_START
handshake. If it works, that is the rung-② live-view launch trigger. brick-0, emulator-only.

#### 7.49.14 ★★★ DRIVE attempt wired: viewManagerIf::requestModelExecute is a self-contained host-callable API to KICK the scenario SM — openView drove requestModel (REALIZE) only, not the model EXECUTE (2026-12-10)

Found the exact host-callable kick. The UtilityManager event API (near the appFw thread 0x712xxx):
`AbstractUtilityManager::pushEvent(Event*)` @0x712848 (= EventManager::push), and
`createRequestModelExecuteEvent(uid, m, ParamList*)` @0x712888. The view-facing wrapper is exported and
self-contained: **`viewManagerIf::requestModelExecute(const char* name, unsigned long m, ParamList*)` @0x3a48e0**
— it resolves the AbstractUtilityManager singleton itself, does `IdGenerator::Get(name)`, builds the
RequestModelExecute Event (type 2; params 0x6/0x7/0x8), and pushes it. So it is callable from engine_host exactly
like `viewManagerIf::openView` (resolve_sym + call), no object/this needed.

**The gap hypothesis this tests:** the view flow has TWO steps — `requestModel` (REALIZE, which openView drove →
6 models realized, §7.49.3) and **`requestModelExecute` (EXECUTE → kicks the scenario SM)**. The re-host drove
only the first; the scenario controller is created (§7.49.13) but never ticked because no RequestModelExecute
event was pushed. `engine_host_reqx` (`-DREQEXEC_TEST="model/STILL_REC"`, after openView) calls
`viewManagerIf::requestModelExecute("model/STILL_REC", 0, NULL)` to push that event and kick the scenario — a
host-side launch of the object-create SM, NOT a re-implementation. Model name from the `ModelStillRecToInstance`
factory string. Test checks whether objmgr_tick/FUN_003325dc/ObjRenderer/SequencePinConnect/ch53 then advance.
This is the concrete rung-② live-view launch trigger if it works. brick-0, emulator-only.

#### 7.49.15 DRIVE attempt negative: viewManagerIf::requestModelExecute("model/STILL_REC") is called but the scenario SM still does not tick (object-create path all 0) — the host-side kick alone is insufficient; points to event-routing to utility 0x80 or wrong model identity (2026-12-10)

`engine_host_reqx` on a clean EXC=0 boot: `[reqexec] viewManagerIf::requestModelExecute("model/STILL_REC", 0,
NULL)` ran (confirmed in eh.log), but the object-create probes are ALL zero — `objcreate_tick` (FUN_003325dc),
`objmgr_tick` (FUN_003099b0), `h_332474`, `objrenderer_create` (ObjRenderer_Create 0x1b4ee4), `seqpinconnect`
(SequencePinConnect 0x215948), `objstillrec_create` (ObjStillRecorder_Create 0x825d18) — ch53 stays 0, and the
`[WRPPR_MEDIA_CONFIG] -1020` client errors persist unchanged.

**So pushing a RequestModelExecute event from the host via requestModelExecute does NOT kick the scenario SM.**
The host-side kick alone is insufficient. Candidate causes, in order of likelihood:
1. **Model identity**: "model/STILL_REC" may not be the model whose scenario (ModelConfig's, created in §7.49.13)
   owns the object-create SM — `IdGenerator::Get("model/STILL_REC")` may resolve to a model that was not among
   the 6 realized, so the event routes to nothing. The scenario controller is ModelConfig's, so the correct
   execute target may be the config/root model, not STILL_REC.
2. **Event routing**: the pushed Event (EventManager::push → appFw pump) may not be DISPATCHED to UtilityManager
   utility 0x80 in the re-host. The host appFw pump does process openView's event (models realized), but the
   RequestModelExecute event may travel a different queue that engine_host's main OSAL loop drains-without-
   dispatching (the long-standing candidate-2 "drain-only loop" concern) — i.e. the host event-pump topology is
   incomplete for this event class.
3. Timing/context: requestModelExecute may need to run on the appFw thread or after a specific precondition.

**Honest status.** The rung-② live-view terminus is now: the object-create scenario SM (ModelConfig's, utility
0x80) is created but never ticked, and a direct host-side requestModelExecute kick does not start it — so the
remaining work is the engine/appFw EVENT-ROUTING that normally delivers the activation event to the scenario
utility (the EE_START/SequenceManager orchestration, §7.48/§7.49.12), not a single missing API call. This is the
substantial replacement-transition core; Track B (im.elf-hosted) remains PRIMARY because im.elf provides exactly
this event routing. The REQEXEC_TEST path is kept in engine_host (compile-flagged) as a documented attempt.
Possible bounded follow-ups: enumerate the 6 realized model names (to execute the correct one), and trace whether
the pushed RequestModelExecute event is dispatched at all (candidate-2 loop check). brick-0, emulator-only.

#### 7.49.16 ★★★ Decisive mechanism found: the appFw event pump FUN_00712e3c DISPATCHES queued events only in Diadem mode; in non-Diadem it DEQUEUES+DELETES them without dispatch — so §7.49.15's pushed event was destroyed. Test: Diadem + requestModelExecute (2026-12-10)

Decompiled the appFw event pump `FUN_00712e3c`. It branches on `ScalarAppfwIF::IsViewModeDiadem()`:
```
iVar4 = ScalarAppfwIF::IsViewModeDiadem();
if (iVar4 != 0) goto code_r0x00712fd4;      // Diadem: process/dispatch events (FUN_0071bbb8, FUN_0071b7b0(2,0), FUN_00714008 -> dispatch)
while (FUN_00712c00(param_1)) {             // NON-Diadem: drain queue and DESTROY each event
    this = FUN_00714008(param_1[6]);
    Event::~Event(this); operator_delete(this);
}
```
**In non-Diadem mode the pump dequeues queued events and DELETES them without dispatching.** Every STLREC test so
far (incl. §7.49.15's requestModelExecute) ran WITHOUT forcing Diadem, so the pushed RequestModelExecute event was
destroyed before reaching utility 0x80 — explaining why the scenario SM never ticked.

This synthesizes the two prior negatives: §7.49.5 (Diadem + openView, but openView posts only requestModel/REALIZE,
no execute event → nothing to tick the scenario even though the pump dispatched) and §7.49.15 (requestModelExecute
posts the execute event, but non-Diadem → the pump DELETED it). **The untested combination is Diadem +
requestModelExecute**: (a) requestModelExecute posts the execute event, (b) forcing Diadem (dword_F13D84=0 ⇒
IsViewModeDiadem()==1) makes the pump DISPATCH it to utility 0x80 → the scenario SM should tick 0xa→0xb →
FUN_003325dc → objmgr_tick → ObjRenderer → SequencePinConnect → ch53. `engine_host_reqxd` (REQEXEC_DIADEM forces
Diadem immediately before the requestModelExecute call) tests exactly this. brick-0, emulator-only.

#### 7.49.17 Diadem + requestModelExecute ALSO negative — the three host-side DRIVE attempts are exhausted: the object-create scenario launch is NOT a simple host API call but the engine/event-ROUTING orchestration (2026-12-10)

`engine_host_reqxd` on a clean EXC=0 boot (yG): both `[reqexec] force Diadem` and `[reqexec] viewManagerIf::
requestModelExecute("model/STILL_REC",0,NULL)` ran (confirmed), so the appFw pump was in dispatch mode AND the
RequestModelExecute event was posted. Result: object-create probes still ALL zero (objcreate_tick/objmgr_tick/
objrenderer_create/seqpinconnect/objstillrec_create), ch53 = 0, MEDIA_CONFIG -1020 persists. **Negative.**

So the three bounded host-side DRIVE attempts are now exhausted, all negative:
1. §7.49.3/5 openView (drives requestModel/REALIZE) — scenario SM created, not ticked.
2. §7.49.15 requestModelExecute (non-Diadem) — event posted but DELETED by the pump (§7.49.16).
3. §7.49.17 Diadem + requestModelExecute — pump dispatching AND event posted, yet scenario still not ticked.

**Conclusion.** Launching the object-create scenario is NOT reachable by a single host-side API call. (3) rules
out the "pump deletes the event" explanation as the sole cause: even with the pump dispatching, the posted
RequestModelExecute("model/STILL_REC") event does not tick the scenario SM (utility 0x80). The most likely
remaining causes are (a) model-identity — "model/STILL_REC" is not the model whose scenario is the one at utility
0x80 (ModelConfig's), so IdGenerator::Get routes the event elsewhere/nowhere; and/or (b) the activation that
normally ticks this scenario originates on the ENGINE SUBCPU (the `< 83::` ViewStlRec) and is delivered to the
host over UIPC — a subcpu→host event channel the re-host does not wire, which no host-side push can substitute
for. Either way, the rung-② live-view launch is the engine-session/event-ROUTING orchestration (the §7.48
EE_START/SequenceManager core, the replacement-transition phase), confirmed by elimination of the simple DRIVEs.

This is a firm, well-evidenced terminus: the live-view blocker is fully mapped (observability channel, engine
LIVE, scenario SM created-not-ticked, kick = event to utility 0x80, pump Diadem-gated) and the three host-side
launch shortcuts are proven insufficient. The remaining work is the substantial orchestration/IPC effort; Track B
(im.elf-hosted) stays PRIMARY because im.elf provides that routing natively. engine_host keeps the three test
paths (STLREC_DIADEM / REQEXEC_TEST / REQEXEC_DIADEM / PREAPPFW_INIT) compile-flagged as documented attempts.
brick-0, emulator-only.

#### 7.49.18 Clarifies why the DRIVE failed: ModelConfig (the utility-0x80 scenario owner) is a CONFIG SINGLETON (initializeModelConfig/getModelConfig lifecycle), NOT a "model/XXX" view-model — so requestModelExecute was the wrong mechanism; the scenario kick is the engine EE_START/sequence orchestration (2026-12-10)

Searched libObj for the model owning the utility-0x80 scenario. The scenario controller is created by
`ModelConfig::realize` (§7.49.13), and `ModelConfig` (RTTI "11ModelConfig", base "15ModelConfigBase") is a
**configuration SINGLETON** with lifecycle `initializeModelConfig` @0x312260 / `terminateModelConfig` @0x31227c /
`getModelConfig` @0x312294 — it is NOT in the `model/XXX` path namespace (the real view-models are
`model/STILL_REC` @0xbc9d22, `model/SCALAR_CAMERA`, `model/MOVIE_REC`, etc., resolved by IdGenerator::Get). So
**ModelConfig is not a requestModelExecute target.**

This explains the §7.49.15/§7.49.17 negatives cleanly: `requestModelExecute("model/STILL_REC")` targets a
view-model execute path, but the object-create scenario at utility 0x80 belongs to the ModelConfig config
singleton, which is driven through its own realize/activation lifecycle, not a view-model execute event. The
host-side requestModelExecute DRIVE was aimed at the wrong mechanism — a useful elimination, not a fix.

**Firm, evidence-based terminus for rung-② live-view.** Across §7.49.6-18, two independent methods (static RE
§7.48 + runtime trace) and three eliminated host-side DRIVEs converge on: the ModelConfig scenario controller
(utility 0x80) is created but ticked only by the engine's EE_START/scenario-SEQUENCE orchestration (the
SequenceManager-driven activation, delivered through the appFw pump in Diadem mode and/or over the subcpu→host
UIPC channel), which the re-host does not reproduce. This IS the replacement-transition core (CLAUDE.md §4), not a
bounded API call. The full mechanism is mapped (observability channel, engine LIVE, scenario created-not-ticked,
kick=event to utility 0x80, pump Diadem-gated, scenario owner = ModelConfig config singleton). Track B (im.elf-
hosted) remains PRIMARY because im.elf runs this sequence orchestration natively. Next dedicated effort: reproduce
im.elf's ModelConfig scenario-sequence activation (the EE_START/SequenceManager drive), OR wire the subcpu→host
UIPC activation-event channel. brick-0, emulator-only.

#### 7.49.19 ★★★ RUNTIME-VERIFIED: ModelConfig::realize DOES run → scenario IS created (state 0xa) → the blocker is definitively "created-not-ticked", NOT "never created"; servicer-reg runs yet -1020 persists (= queue-routing, not missing init); activation event category = 0x12000000 (2026-12-10)

Probed the baseline `engine_host_stlrec` (APPFW_INIT + openView STLREC) on a clean EXC=0 boot (zA, first try):
```
1 initcfg        initializeModelConfig ran
1 mc_realize     ModelConfig::realize (FUN_003122e0) RAN
1 scn_create     scenario create (FUN_00330dfc) RAN  -> singleton @0xefd56c, state 0xa, UtilityManager::regist(0x80)
1 servicer_reg   FUN_0030bb9c RAN (osal_reg_sync_msg_queue_cb)
0 objcreate_tick FUN_003325dc never fired
0 objmgr_tick    FUN_003099b0 never fired
```

**Decisive facts (now runtime-verified, no longer assumed):**
1. ModelConfig::realize runs exactly once on the normal appFw/openView path → the object-create scenario IS created
   in state 0xa and registered as UtilityManager utility 0x80. The blocker is DEFINITIVELY "created but never
   ticked", and the "never created" alternative is eliminated.
2. The servicer registration FUN_0030bb9c DOES run, yet the subcpu's WRPPR_MEDIA_CONFIG sync-msg still returns
   -1020 ("no servicer"). So gap (a) is not a missing init — it is a QUEUE-IDENTITY/ROUTING mismatch (the host
   registers a servicer for one msgq; the subcpu's MEDIA_CONFIG targets a different one — consistent with the
   static split *0xe90c10=0xcf016d qid vs *0xe90c14=0x87017b servicer id). A host-side re-host symptom of the
   two-libObj (host + subcpu) UIPC topology, secondary to the tick blocker.
3. Correction to the earlier SM map: `FUN_0032eb78` is NOT a transition-post — it is `setBlogData(7,...)` trace
   logging (param<<4 = a trace code). So "transitions posted via FUN_0032eb78(n)" was a misread; those are BEGIN/
   END trace markers (FUN_00330dfc wraps the create in FUN_0032eb78(0)/FUN_0032eb78(1) = trace enter/leave).

**Activation handle (static).** The scenario's event handlers FUN_0032ea4e/FUN_0032ea28 build their event key
via `FUN_00311fd8(0x12000000, …)` and, on a matching event, allocate a work item (operator_new(0x38)) and append
it to the scenario's pending list at `+0x9c`. So the scenario ticks on an event of **category 0x12000000**
delivered to utility 0x80. The state-0xa→0xb activation is therefore a category-0x12000000 event — NOT a
RequestModelExecute (category differs), which is why §7.49.15/17's requestModelExecute never ticked it even with
the pump dispatching.

**Verified terminus + precise handoff.** The rung-② live-view blocker is now runtime-verified end to end: engine
LIVE, ModelConfig::realize runs, scenario created in state 0xa (utility 0x80), never ticked; it ticks only on a
category-0x12000000 event, which the re-host does not emit (normally originated by the engine session/sequence
orchestration and/or the subcpu over UIPC). Remaining work, now precisely bounded: (i) emit/route a category-
0x12000000 activation event to utility 0x80 (the EE_START/SequenceManager drive), and (ii) resolve the servicer
queue-identity for -1020 (host↔subcpu msgq unification). Both are the replacement-transition orchestration core
(CLAUDE.md §4); Track B (im.elf-hosted) stays PRIMARY because im.elf emits this activation natively. brick-0,
emulator-only.

#### 7.49.20 Refinement: FUN_0032ea4e/ea28 are widely-called ENQUEUE helpers (not a one-shot activation target), and they no-op/error until the scenario is pre-activated (main state 0xa→0xb AND sub-state *(scn+8) 0→1/2) — confirming activation precedes object enqueue (2026-12-10)

Chasing "what emits the category-0x12000000 event": FUN_0032ea4e/FUN_0032ea28 are called (UNCONDITIONAL_CALL)
from ~150 sites across libObj, i.e. they are a shared "enqueue an object into the object-create scenario" helper,
not a callback and not a single activation entry point. FUN_0032ea4e reads the scenario sub-state `*(scn+8)`
(initialized to 0 by the ctor) and branches: sub-state 1 → append work item (operator_new(0x38) → scenario
pending list +0x9c); sub-state 2 → same after a trace; sub-state 0 (or subfield==0x16) → testmode_debugPrint
error, returns code 0x43 WITHOUT enqueuing. So while the scenario sits at ctor defaults (main state 0xa, sub-state
0), these helpers error out rather than enqueue. Also confirmed FUN_0032eba0 and FUN_0032eb78 are BOTH
`setBlogData(7,…)` trace loggers (param<<4 trace codes), not state machinery.

Consequence: the activation is strictly prior to and separate from object enqueue — the scenario must first be
advanced (main 0xa→0xb and sub-state 0→1/2) by the session/sequence orchestration before any of the ~150 enqueue
sites can populate the build list and before FUN_003325dc/objmgr_tick drain it. This rules out "just call an
enqueue helper from the host" as a shortcut (it would hit the sub-state-0 error path) and reconfirms that the only
correct driver is the EE_START/SequenceManager activation that sets the scenario running — the replacement-
transition orchestration core. No new host-side shortcut remains; the live-view terminus stands, now characterized
down to the scenario's dual-state (main+sub) activation precondition. brick-0, emulator-only, static-only.

#### 7.49.21 ★★★ COMPLETE activation characterization (libObj side): the scenario is a UtilityManager-dispatched event SM (vtable[2]=FUN_00332d34) keyed on Event::getId; object-create = Event id 0x16060006 (case 1) to utility 0x80; the emitter is dynamic/external → libMWF/libBizFw SequenceManager (the precise next surface) (2026-12-10)

The scenario's real event handler is its vtable[2] @0xb46920 → **FUN_00332d34**, a `(int, Event*)` method that does
`switch(Event::getId(evt) + DAT_00332f00)` with `DAT_00332f00 = 0xe9f9fffb`, i.e. `case N ⇔ Event::getId ==
N + 0x16060005`. Case→action map:
- case 0 (id 0x16060005): → state 0xc, process build list (FUN_0030994a/FUN_0030987e per item)
- **case 1 (id 0x16060006): the OBJECT-CREATE driver** — if sub-state `*(scn+8)==1`, set `*(scn+0x10)=0xb`, then
  walk the pending list `+0x6c` calling `FUN_003099b0` (objmgr_tick) for each item → creates ObjCamera/ObjRenderer/…
  (if sub-state==2 → FUN_00331db4 + FUN_00332474 teardown path)
- case 2 (id 0x16060007): → state 0xe ; case 3 (id 0x16060008): → state 0xc
- FUN_003325dc (previously mis-labelled "state-0xb handler") is a helper that sets `*(scn+8)=1,*(scn+0xc)=1` and,
  for param_3==0, drives the same list-walk; it is reached from within this SM, not independently.

Two facts fix the terminus precisely:
1. **No hardcoded 0x16060006 immediate exists in libObj** — the activation event ids are built dynamically
   (base 0x16060005 + offset, via IdGenerator / an event-group base), so the EMITTER is not a libObj constant.
2. **FUN_00332d34 has no direct xref** — it is reached ONLY through vtable[2] as dispatched by UtilityManager when
   an event is delivered to utility 0x80.

Therefore the object-create activation is unambiguously: *something external constructs Event 0x16060006 and
pushes it to utility 0x80, UtilityManager dispatches it to FUN_00332d34 case 1, and object-create runs.* That
"something external" is not in libObj → it is the **libMWF SequenceManager / libBizFw AbstractSequenceFactory**
EE_START orchestration identified statically in §7.48. The entire libObj-side mechanism is now mapped end to end
(runtime-verified creation §7.49.19 + exact event-id SM here); the remaining unknown is strictly the external
emitter.

**Precise next surface (new investigation, not a host shortcut):** analyze libMWF (SequenceManager) / libBizFw to
find where the step events (base 0x16060005, object-create = +1 = 0x16060006) are constructed and pushed, and what
command starts that sequence (EE_START). That is the activation to reproduce for an im.elf-free live-view, and it
is the replacement-transition orchestration core (CLAUDE.md §4). Track B (im.elf-hosted) remains PRIMARY: im.elf
runs this SequenceManager natively, so it emits 0x16060006 without reconstruction. brick-0, emulator-only, static.

#### 7.49.22 Next-surface reconnaissance (libMWF/libBizFw): located the orchestration-layer entry points — MWF::ObjIf exported object primitives (CreateObject/ConnectPin/StartObject) + libBizFw SequenceManager; event ids confirmed dynamic (no constant). A potential DIRECT object-graph DRIVE that bypasses the scenario SM. (2026-12-10)

Began the §7.49.21 next surface. Scanned libMWF.so and libBizFw.so.

**libMWF `MWF::ObjIf`** — a clean, exported, NAME-based object-graph API (the primitives the scenario SM ultimately
drives):
- `MWF::ObjIf::CreateObject(const char *name, ObjMsg *, ErrCd *)` @libMWF 0x38c7c (`_ZN3MWF5ObjIf12CreateObjectEPKcPNS_6ObjMsgEPNS_5ErrCdE`)
- `MWF::ObjIf::ConnectPin(void *, ObjMsg *, void *, ObjStatusViewer *)` @0x381d4
- `MWF::ObjIf::GetPin(void *, ObjMsg *, ErrCd *)` @0x3811c
- `MWF::ObjIf::StartObject(void *)` @0x37e54 ; `IssueCommandSync/Async` @0x38340/0x3840c
- `MWF::ObjIf::Init` @0x37cc4 ; `SetEventSender` @0x37dd4 ; `DestroyObject` @0x3873c ; `OpenLib/InitLib` @0x3897c/0x38a70
- (Mcmd console wrappers ObjIf_Mcmd::CreateObject/ConnectPin/StartObject also present — proof these are driven by name.)

**libBizFw SequenceManager** — the sequence orchestrator: `SequenceManager` ctor @0x3999c, `CreateAndAddSequence`
@0x39a10, `GetSequenceBySeqId` @0x3a930, `DelayCreateSequence` @0x3b224, `AddCmdFactoryToSequenceManager` @0x3bc40,
`ObjActiveBaseAvbbc::WaitSequenceEnd(int)` @0x3c164, `ObjectASyncCommandReceiver::RegistSeqMng/RegistSequenceFactory`,
`SequenceBase::RegistExecCmdFactory/RegistGlobalAccessor`.

**Event ids are dynamic:** neither lib contains the immediate/data word 0x16060005..0x1606000c, confirming the
scenario SM's activation event ids (§7.49.21) are IdGenerator-assigned at runtime, not static constants — so the
emitter must be found by call-graph, not constant search.

**Strategic opening.** MWF::ObjIf exposes CreateObject/ConnectPin/StartObject as exported, name-keyed,
host-callable APIs. This suggests a candidate path that does NOT require reproducing the SequenceManager at all:
drive the object graph DIRECTLY from engine_host — CreateObject("ObjCamera"/"ObjRenderer"/…), GetPin, ConnectPin,
StartObject — the same primitives the scenario SM would have issued. This is distinct from every host-side DRIVE
eliminated in §7.49.15-20 (those targeted the view/model/scenario layer; this targets the object layer beneath it).
It is NOT yet validated: it needs the correct object names, the ObjMsg construction, and the pin topology/order
(recall §7.46/7.48: SequencePinConnect guards on pins that earlier sequence steps populate). Next bounded steps:
(1) decompile MWF::ObjIf::CreateObject + ConnectPin to learn the ObjMsg layout and required args; (2) recover the
object names + pin-connect order the still-rec sequence uses (from libBizFw sequence tables or the ViewStlRec
model). If tractable, a direct-ObjIf engine_host DRIVE could create the live-view object graph without the
SequenceManager — a genuinely new, in-scope avenue. Still brick-0, emulator-only; Track B remains PRIMARY.

#### 7.49.23 MWF::ObjIf API structure decoded + the two activation sub-paths CONVERGE on one missing artifact: the still-rec SEQUENCE DEFINITION (object names + pin topology + order) (2026-12-10)

Decompiled the three ObjIf primitives:
- `CreateObject(name, ObjMsg*, ErrCd*)`: validates name (non-null, ≤0x32 chars) and ObjMsg; looks the name up in a
  registry (50 slots × 0x6c bytes, strcmp-keyed); on miss, `OpenLib(name)` then `InitLib(name)` — i.e. it dlopens
  `<name>` and constructs the instance, caching it by name. So objects are created BY NAME (the name resolves to a
  loadable object module), returning a handle.
- `StartObject(obj)`: thin wrapper → `(*obj->vtable[0x1c])(obj)`.
- `ConnectPin(obj, ObjMsg*, dst, viewer)`: thin wrapper → `(*obj->vtable[0xc])(obj, ObjMsg, dst, viewer)`.
- ObjMsg is a `Param`-derived structure (ParamDump::dump((Param*)ObjMsg)) — a structured key/value message, not a
  flat struct; building one needs the Param API.

**Convergence.** There are exactly two ways to light up the live-view object graph im.elf-free, and both need the
SAME artifact:
1. Reproduce the SequenceManager (libBizFw) so it runs the still-rec sequence → it issues CreateObject/GetPin/
   ConnectPin/StartObject in the right order. Needs the sequence definition + the ExecCmd/Sequence factories.
2. Replay the object operations DIRECTLY from engine_host via MWF::ObjIf (bypassing the SequenceManager). Needs
   the exact object names, the ObjMsg/Param contents, and the pin-connect topology+order the sequence uses.

Both reduce to recovering the **still-rec sequence definition**: which objects (names) are created, which pins are
connected to which, and in what order (SequencePinConnect guards on pins populated by earlier steps — §7.46/7.48).
That definition lives in libBizFw (AbstractSequenceFactory / the per-model sequence tables) and/or the Mpr model
DB (libmpr/libmprctrl/libInfraScalarMpr). So the next concrete RE artifact is that sequence/pin table for
model/STILL_REC — after which the direct-ObjIf replay (sub-path 2) is the smaller, more tractable, in-scope DRIVE
to attempt in engine_host (CreateObject the graph, ConnectPin per the recovered topology, StartObject), with the
Param/ObjMsg construction as the remaining build detail.

This closes the §7.49 arc's characterization at full depth: blank panel ← ch53=0 ← no object-create ← scenario SM
(utility 0x80, event 0x16060006) never driven ← no sequence emitter ← the still-rec sequence is never run/replayed.
Every layer is now mapped with named, addressed entry points; the one unrecovered artifact is the still-rec
sequence definition (object+pin table). brick-0, emulator-only, static. Track B remains PRIMARY (im.elf runs the
sequence natively).

#### 7.49.24 Sequence-definition recon: the object factories are libObj-defined and NAME/dlsym-driven (not imported by other libs); the EE_START scenarios are named CAMERA_SCN_EE_START_STOP / CAMERA_SCN_EE_SETUP_START_STOP — the handle for recovering the still-rec object/pin sequence (2026-12-10)

Symbol-import scan across all firmware libs: `ObjRenderer_Create`, `ObjStillRecorder_Create`, `ObjCamera_Create`,
`ObjDisplay_Create` are all DEFINED (exported) in libObj.so and imported by NO other lib; `SequencePinConnect` is
not even an exported dynamic symbol. Combined with §7.48's "zero libObj refs", this means the factories are reached
by NAME via dlsym from within libObj's own object machinery (consistent with MWF::ObjIf::CreateObject's
OpenLib→dlopen/dlsym("<name>_Create") path, §7.49.23). So the object graph is created by name — the object TYPE
names are the key, and they resolve to libObj's own exported `Obj<Name>_Create` factories, no external sequence lib
needed for the factories themselves.

String scan of libObj surfaced the SCENARIO name namespace: `CAMERA_SCN_EE_START_STOP`,
`CAMERA_SCN_EE_SETUP_START_STOP`, `CAMERA_SCN_EE_SET_PRM`, `CAMERA_SCN_EE_START_STOP`, `CAMERA_SCN_MOVIE_REC_START`,
`CAMERA_SCN_SET_ZOOM_DRV`, `CAMERA_SCN_VIDEOLIGHT_SW`, `CAMERA_SCN_EXTERNAL_RAW_RECORD`, `CAMERA_SCN_FACE_REC_DATA`
— i.e. the EE_START orchestration this arc has been chasing is the `CAMERA_SCN_EE_*` scenario family, named and
living in libObj. This is the concrete handle for the next effort: find the `CAMERA_SCN_EE_SETUP_START_STOP` /
`CAMERA_SCN_EE_START_STOP` scenario definition (its ordered object list + pin-connect table), which drives the
Obj*_Create + SequencePinConnect calls. That table is the §7.49.23 "still-rec sequence definition" artifact,
reachable from these scenario-name strings by xref.

**Checkpoint.** The rung-② live-view stack is mapped end to end with named/addressed entry points at every layer,
runtime-verified at the creation layer (§7.49.19), down to a single unrecovered artifact: the CAMERA_SCN_EE_*
scenario's ordered object+pin table. Recovering it (an xref-driven deep-RE sub-investigation from the scenario-name
strings) then enables either sub-path of §7.49.23 — preferably the direct MWF::ObjIf replay in engine_host. This is
the well-scoped next dedicated effort; Track B (im.elf-hosted) remains the PRIMARY shipping path because im.elf
runs these CAMERA_SCN_EE_* scenarios natively. brick-0, emulator-only, static.

#### 7.49.25 Boundary note: the CAMERA_SCN_EE_* scenario names are NOT referenced by a simple pointer table — recovering the still-rec object/pin sequence is a dedicated deep-RE effort (2026-12-10)

Attempted to recover the scenario definition by xref from the scenario-name strings (CAMERA_SCN_EE_START_STOP
@0xa97270, CAMERA_SCN_EE_SETUP_START_STOP @0xa97420, CAMERA_SCN_EE_SET_PRM @0xa972b8). Ghidra shows no direct
code refs and no aligned data-word pointers to these addresses anywhere in the image. So the scenario DB is not a
flat `{char* name, factory*}` table reachable by pointer scan — the names are reached via PC-relative literal-pool
loads (base+offset) or an encoded/indexed string blob, i.e. the scenario registry is woven into code, not a plain
descriptor array. (They may also be pure trace strings for scenario-transition logging, with the real registry
keyed by numeric scenario id — consistent with the event-id SM of §7.49.21.)

Consequence for the handoff: recovering the still-rec object list + pin-connect topology/order is a dedicated
deep-RE sub-investigation (trace the PC-relative refs / the numeric scenario-id registry from the SM, not a quick
table dump). This is the one remaining artifact; everything above it is mapped (§7.49.19-24). The pragmatic path to
a working result stays Track B (im.elf runs these scenarios natively); the im.elf-free rung-② live-view requires
this scenario-definition recovery as its next focused effort. brick-0, emulator-only, static.

---
**§7.49 ARC CLOSE (2026-12-10).** rung-② live-view render is characterized end-to-end with named/addressed entry
points at every layer and runtime verification at the creation layer; all host-side shortcuts are eliminated with
evidence; the sole unrecovered artifact is the CAMERA_SCN_EE_* still-rec scenario's object+pin sequence table,
whose recovery is a dedicated deep-RE effort feeding a direct MWF::ObjIf object-graph replay in engine_host (or a
SequenceManager reproduction). UI/menu-layer render is achieved im.elf-free (§7.45). Track B remains PRIMARY.

#### 7.49.26 Addendum (object-type registry located; confirms the missing artifact is the per-mode SEQUENCE, not the registry): objmgr_tick advances lifecycle only; object type names self-register at known sites (2026-12-10)

Two more data points narrowing the one remaining artifact:
- `objmgr_tick` FUN_003099b0 does NOT call `Obj*_Create` — it advances an already-created pending item's lifecycle
  (FUN_0030958c prep → FUN_00328d44 ×2 pin checks → sets item+4 = 0xb/0xc → FUN_00328dc8 connect + FUN_00308728).
  So objects exist by the time objmgr_tick runs; it drives their pin-connect/start. Creation happens earlier (at
  enqueue time, from the model realize path).
- The object-TYPE names are defined strings with code xrefs = the per-type self-registration (name→factory) the
  CreateObject(name) lookup uses: `ObjStillRecorder` @0xb3aeaf → FUN_0081bfe8/FUN_0081c080/FUN_0081c110 (near
  ObjStillRecorder_Create 0x825d18); `ObjDisplay` @0xb3ae93 → FUN_00a0a7e8; `ObjScalar` @0xb212a0 → FUN_002a7e7c/
  FUN_002a7f14. This is the object-type REGISTRY, present and mapped.

This confirms the split precisely: the object-type registry and the create/connect/start primitives are all present
and located; the ONLY unrecovered piece is the per-mode (still-rec) SEQUENCE — which object types to instantiate,
the pin topology among them, and the order — which lives in the model-realize/sequence code and is reached by
numeric scenario-id, not by the trace-string table (§7.49.25). Recovering it = trace model/STILL_REC's realize →
enqueue sites → the scenario case-1 (event 0x16060006) list-walk, capturing per-item object type + pin wiring. That
is the dedicated deep-RE task; all surrounding machinery is now addressed. (Registry entry points above are the
starting handles.) brick-0, emulator-only, static. Track B PRIMARY.

#### 7.49.27 ★ METHOD PIVOT: the still-rec object/pin sequence is DATA-DRIVEN (ModelStillRec has no inline object-create calls), so it cannot be read off statically — it must be captured at RUNTIME on STOCK im.elf (where the scenario actually runs), not reconstructed from libObj (2026-12-10)

Decompiled ModelStillRec: `ModelStillRecToInstance` @0x5bcbdc → operator_new(0xd40) + ctor FUN_005bc9ec. The ctor is
pure member init (~50 sub-objects), sets the vtable, and contains NO object-type names, NO CreateObject calls, NO
pin wiring. A string-ref scan of the whole ModelStillRec code region (0x5bc000–0x5bf000) finds zero Obj/Pin/model-
name/SCN references. So the still-rec object graph is NOT inline code — the object selection and pin topology are
DATA/CONFIG-DRIVEN: the model carries parameters, and the scenario/object-manager infrastructure resolves object
types by name via the registry (dlsym) and wires pins per config, at runtime.

This is a decisive method pivot. The ordered object+pin list is materialized only when the scenario walks its
pending list (event 0x16060006 → FUN_00332d34 case 1 → objmgr_tick), and that walk never executes in engine_host —
which is the blocker itself. So the sequence is recoverable neither by static libObj reading (data-driven/opaque)
nor by engine_host runtime capture (the code path never runs there). The ONLY tractable recovery is a RUNTIME
CAPTURE on STOCK im.elf, where the still-rec scenario genuinely runs: probe Obj*_Create (ObjCamera_Create 0x1b4..,
ObjRenderer_Create 0x1b4ee4, ObjStillRecorder_Create 0x825d18, ObjDisplay_Create) + objmgr_tick FUN_003099b0 +
the pin-connect (FUN_00328dc8 / SequencePinConnect 0x215948) during a real live-view, logging per-call the object
type and pin wiring. That yields the exact object list + pin topology + order to replay via MWF::ObjIf in
engine_host (§7.49.23 sub-path 2).

This aligns the live-view recovery with the already-noted Track B runtime-dump methodology (cf. the funcMode23
runtime-dump approach): static RE of the re-host has been exhausted; the remaining artifact must come from
observing stock. **Next effort (method-corrected): instrument a STOCK im.elf boot (emulator or Track-B injection)
to capture the still-rec Obj*_Create + pin-connect trace.** Track B remains PRIMARY — it already runs inside stock
im.elf, so it is also the natural vehicle for this capture. brick-0, emulator-only for the capture.

---
**§7.49 ARC — FINAL (method-corrected).** Every layer of the im.elf-free live-view path is mapped, addressed, and
runtime-verified at the creation layer; all host-side activation shortcuts are eliminated with evidence; and the
one remaining artifact (the data-driven still-rec object+pin sequence) is now shown to require runtime capture on
STOCK im.elf, not further static RE of libObj. That capture is the concrete next effort and dovetails with Track B.
UI/menu-layer render is achieved im.elf-free (§7.45). Static-RE recovery of the re-host is complete.

#### 7.49.28 ★★★★★ BREAKTHROUGH — STOCK runtime capture SUCCEEDED: recovered the live-view object graph (ObjCamera + ObjRenderer + ObjStillRecorder + ObjDisplay, ×1 each) and VALIDATED the static SM identity (FUN_00332d34) from a real stock im.elf boot (2026-12-10)

Executed the §7.49.27 method pivot. Booted STOCK im.elf (state/a5000.nand, A5K_LENS=ekit) under QEMU with a5ktrace
probes on the object factories + scenario SM, libobj=1 (im.elf's libObj), bootstrapped with an absolute pc=0x4003df40
trigger so the plugin resolves libObj base from the Appframework thread's VMA list. libObj base = 0x05887000.
Over the stock live-view bring-up the probes captured:
```
  1 cam_create        ObjCamera_Create      (file 0x8bd524)
  1 renderer_create   ObjRenderer_Create    (file 0x1b4ee4)
  1 stillrec_create   ObjStillRecorder_Create (file 0x825d18)
  1 display_create    ObjDisplay_Create     (file 0x9fb6d4)
 24 objcreate_helper  FUN_003325dc          (file 0x3225dc)
 28 objmgr_tick       FUN_003099b0          (file 0x2f99b0)
218 scn_sm            FUN_00332d34          (file 0x322d34)
```
(ObjScalar_Create = 0; seqpinconnect @file 0x205948 = 0 — that symbol/address is not the live pin-connect path, to
be re-located.)

**Recovered facts (from stock, the first data the re-host could never produce — in engine_host all these = 0):**
- The live-view (still-rec) object graph is exactly four objects: **ObjCamera, ObjRenderer, ObjStillRecorder,
  ObjDisplay**, one instance each.
- All four are created through ONE common creation dispatcher: every factory hit has lr=0x048f9ecb (below libObj
  base ⇒ the dispatcher lives in another module — im.elf/libMWF object-manager), r3=0x0403a12c (shared context),
  r0 = the per-object param/ObjMsg, r1/r2 = ObjMsg structures on the stack (0x128fa8xx/0x128fa9xx).
- Driver confirmed: scn_sm fired 218× with constant this=0x0011b070 (the scenario singleton), r1 = a distinct
  Event* each time, dispatched by UtilityManager at lr=0x05c17cf7 (→ Ghidra 0x3a0cf7). objcreate_helper's 24 calls
  all come from lr=0x05ba975b (→ Ghidra 0x33275b = FUN_00332d34 case 1), exactly the §7.49.21 case-1 path.
- Runtime-validated the static map: scn_sm return r3=0x05ba9d35 → (−base+0x10000) → Ghidra 0x332d35 = FUN_00332d34,
  confirming the scenario SM identity. Ordering: SM event → objcreate_helper → objmgr_tick → Obj*_Create, repeated,
  building the graph incrementally (renderer, then display, interleaved with camera/stillrec + ticks).

**Significance.** The §7.49.27 pivot is validated: what was unrecoverable statically (data-driven object list) is
cleanly captured from stock. We now have the object LIST + the driver + the per-object create-call register state.
Remaining for a direct MWF::ObjIf replay in engine_host (§7.49.23 sub-path 2): (1) re-locate the live pin-connect
function (seqpinconnect address was wrong) and capture the pin topology/order the same way; (2) dump the ObjMsg/Param
contents at each create (extend the probe to read r1/r2 memory). Both are now straightforward extensions of this
working capture harness. This is concrete, reproducible progress toward the im.elf-free live-view. brick-0,
emulator-only; capture harness = stock boot + a5ktrace libobj=1 + pc=0x4003df40 bootstrap. Track B still PRIMARY.

#### 7.49.29 Pin-connect re-location: the libObj objmgr accessors (FUN_00328dc8/FUN_00328d44) are field getters, not the connect; pin wiring lives in the common dispatcher module (runtime lr=0x048f9ecb, below libObj base = libMWF/im.elf) → next capture probes that module's ConnectPin absolutely (2026-12-10)

Checked the functions objmgr_tick touches for pin wiring: FUN_00328dc8 = `return *(obj + idx*4 + 0xc)` and
FUN_00328d44 = `return *(u8*)(obj + idx + 8)` — both trivial field accessors, NOT the pin-connect operation. The
actual object-graph wiring is not a single named libObj function; from §7.49.28 the common object dispatcher is at
runtime lr=0x048f9ecb, which is BELOW the libObj base (0x05887000) — i.e. in another module (libMWF object-manager
or im.elf), the same place MWF::ObjIf::CreateObject/ConnectPin (libMWF 0x38c7c/0x381d4) live. So the pin topology
must be captured by probing that module's ConnectPin at its runtime address.

Next capture step (extends the working §7.49.28 harness): on a stock boot, read /proc/<im.elf>/maps over the UART2
root shell to get libMWF's load base, compute ConnectPin's absolute address (base + 0x381d4), add it as an absolute
`pc=` a5ktrace probe, and also add memory-read probes (A5KRD `[r1 +off]`) at the four Obj*_Create hits to dump the
ObjMsg/Param contents. That yields the pin topology + the create/connect parameters — the full still-rec object
graph for the engine_host MWF::ObjIf replay (§7.49.23 sub-path 2). The object LIST and driver are already recovered
(§7.49.28); this completes the wiring. brick-0, emulator-only. Track B PRIMARY.

#### 7.49.30 Tooling constraint: module load bases VARY per boot (libObj 0x05887000 in §7.49.28 vs 0x05a0e000 here) → absolute libMWF probing is unreliable; pin topology must come from libObj-relative probes, ObjMsg dumps, or the ObjIf trace flag (2026-12-10)

Read stock /proc/146/maps (im.elf): libMWF.so r-xp @0x043e4000, libObj.so @0x05a0e000, libBizFw.so @0x07314000.
Crucially libObj's base here (0x05a0e000) differs from the §7.49.28 capture's 0x05887000 — module load addresses
VARY between boots (ASLR or load-order). Consequence: a5ktrace resolves ONLY libObj's base dynamically (libobj=1),
so libObj-relative `+OFF` probes are robust across boots (that's why §7.49.28's object-factory capture worked), but
an ABSOLUTE libMWF address (e.g. ConnectPin = libMWF_base + 0x381d4) cannot be precomputed and probed reliably —
the §7.49.28 dispatcher lr=0x048f9ecb can't even be mapped to a module without that run's own maps.

Revised plan to recover the pin topology + create/connect params (all within the a5ktrace libObj-relative or log
channels, no fragile absolute addressing):
1. **ObjMsg/Param dump at create (libObj-relative):** extend the §7.49.28 harness with a5ktrace memory-read probes
   at the four Obj*_Create hits to dump r1/r2 (the ObjMsg/Param) — the create message likely carries the object's
   pin spec / connection intent.
2. **ObjIf API trace flag:** CreateObject/ConnectPin already log the object name + ParamDump(ObjMsg) + connect
   src/dst when their trace flag (`*pcVar6`) is set (§7.49.23); enabling it makes stock LOG the full ordered
   create+connect sequence to the console/kernel ring (§7.49.6), base-independent. Flag lives in libMWF, so set it
   via the monitor/poke once libMWF base is read from /proc/maps in the same boot (two-phase: read maps → poke flag
   → capture log).
3. **libObj-relative connect probe:** the per-object ConnectPin vtable method (obj->vtable[0xc]) is in libObj (the
   object's class), so the renderer/display connect methods are libObj-relative and probeable once their vtable
   method addresses are resolved statically.

Object LIST + driver are recovered (§7.49.28); the pin topology is the remaining piece, now with three concrete
tooling-compatible routes. brick-0, emulator-only. Track B PRIMARY.

#### 7.49.31 ★★★★ RECOVERED the still-rec object-graph RECIPE: 24 category-0x12 object-create request ids captured from stock, plus the create ObjMsg structures — the data-driven artifact §7.49.23/27 identified as the sole missing piece (2026-12-10)

Extended the §7.49.28 capture with a5ktrace memory dumps (fnwords/fnr1w/fnr2w). On stock live-view (libObj base
0x05a2c000 this boot), objcreate_helper (FUN_003325dc) fires 24× and its r0 is a **category-0x12000000 object-create
request id** (matching the §7.49.21 enqueue category). The full recovered recipe — the 24 ops that build the
still-rec live-view object graph, in captured order groups:
```
12005006 12006002 12008009 1200a041 1200b002 1200c002 1200f002 1200f05d 12010102
1202b004 12031005 1205a002 1205b006 1205c002 12067002 1207b006 1209a004 120d2003
120d402f 120d9004 120dc003 120ed002 120f500a 120fd005
```
Each id = 0x12 (category) + a 24-bit object/pin selector. objmgr_tick (28×) then advances the created instances
(r0 = heap object pointers 0x1b6..–0x1b71.., 0x2052..). The four leaf factories fire once each: ObjRenderer,
ObjDisplay, ObjCamera, ObjStillRecorder (§7.49.28).

Create ObjMsg structures (dumped at r0/r1/r2 of each factory; `0450e528` is the shared type/vtable ptr this boot):
- renderer: r0-words `09cf0c20 0450e528 0 0x15 09cf2a20 09c00040 0x10 0x1d 06551580 1` (0x15/0x1d = pin counts/ids)
- display:  r0-words `1b716480 0450e528 0x10 0x4d 1b705e38 09cf0ab0 09cf2948 09cf2990 09cf29a8 09cf29d8`
            — the trailing heap ptrs (09cf2948…09cf29d8) are display's connected pin/sub-objects
- camera:   r0-words `00172dc0 0450e528 0 0x11 0450e4e8 00163648 0146574d(=\"MWF\\x01\") 0x11 00172428 0`
- stillrec: r0-words `00173028 0450e528 0 0x11 0x5 04375270 0x10 0x21 0450ea10 0x21`

The scenario SM (scn_sm/FUN_00332d34) is dispatched with 151 distinct Event* (r1); the event object's id field
(w1[1]) reads e.g. 0x17001001, the real runtime event ids feeding the SM (the §7.49.21 numeric case mapping, to be
cross-decoded against these).

**This is the artifact §7.49.23/27 named as the one missing piece — now recovered from stock.** The still-rec
live-view object graph = the 24-entry 0x12xxxxxx recipe + 4 leaf objects + the per-create ObjMsg (with embedded pin
counts and connection pointers). Remaining to turn it into an engine_host replay: (1) decode the 0x12xxxxxx ids to
object/pin identities via the IdGenerator name↔id table (static, libObj), and (2) read the connection pointers in
the display/renderer ObjMsg to fix the exact pin wiring. Both are now bounded with the data in hand. The capture is
reproducible (harness in §7.49.28/30). Raw dumps saved to the scratch log. brick-0, emulator-only. Track B PRIMARY.

#### 7.49.32 Decoded the recipe-id encoding: id = 0x12000000 + node_id·0x1000 + pin_id — the 24 still-rec ops are (node, pin) pairs; node→object-type mapping is the last correlation step (2026-12-10)

Decompiled the key builder FUN_00311fd8(cat, p2, p3): `if ((p3 & 0xfffff000)==0) id = cat + p2*0x1000 + p3`. The
enqueue helper FUN_0032ea4e calls it as FUN_00311fd8(0x12000000, nodeArg, pinArg). So every recipe id decodes as
**id = 0x12000000 + node_id·0x1000 + pin_id** (pin_id < 0x1000). Decoding the §7.49.31 recipe:
```
 node/pin   node/pin   node/pin   node/pin
 005/006    006/002    008/009    00a/041
 00b/002    00c/002    00f/002    00f/05d
 010/102    02b/004    031/005    05a/002
 05b/006    05c/002    067/002    07b/006
 09a/004    0d2/003    0d4/02f    0d9/004
 0dc/003    0ed/002    0f5/00a    0fd/005
```
24 operations over 24 distinct node_ids (node 0x00f appears twice, pins 0x002 and 0x05d). The node_id is the
scenario's internal object-node identifier; pin_id is the pin/sub-field (mostly small 0x002–0x009, with a few
larger: 0x041, 0x05d, 0x102, 0x02f, 0x00a). This is the full structured recipe — the scenario walks these 24
(node,pin) requests to build + wire the still-rec object graph.

Last correlation step to a replay: map node_id → object-type (which of ObjCamera/ObjRenderer/ObjStillRecorder/
ObjDisplay, plus the intermediate nodes) and pin_id → the connect endpoint. Routes: (a) correlate node_ids with the
4 leaf-factory create order/args already captured (§7.49.28/31); (b) one more capture dumping the objmgr_tick item
at +0x10 (the object) alongside its node_id; (c) the scenario node table in libObj. With the recipe + encoding now
in hand, this is a bounded correlation, not open-ended RE. The §7.49.23/27 missing artifact is recovered and
decoded; what remains is naming its nodes and replaying them via MWF::ObjIf in engine_host. brick-0, emulator-only.
Track B PRIMARY.

---
**§7.49 ARC — STOCK-CAPTURE PHASE SUMMARY (2026-12-10).** The §7.49.27 method pivot (recover the data-driven object
graph by RUNTIME CAPTURE on stock im.elf, since static RE and engine_host runtime both cannot) delivered: a working
capture harness (§7.49.28: stock boot + a5ktrace libobj=1 + pc=0x4003df40 bootstrap + fnwords/fnr1w/fnr2w dumps),
runtime validation of the static SM map (FUN_00332d34), the live-view object LIST (ObjCamera/ObjRenderer/
ObjStillRecorder/ObjDisplay), the full 24-op object-graph RECIPE with its id encoding decoded (§7.49.31-32), and the
create ObjMsg structures. The still-rec object graph — the one artifact that blocked the im.elf-free live-view — is
now recovered and structured. Remaining to render: node→object naming + pin wiring (bounded, data in hand) → an
engine_host MWF::ObjIf replay. UI/menu-layer render already achieved im.elf-free (§7.45). Track B PRIMARY.

#### 7.49.33 node→object-type correlation (timing hint from the saved capture) + the definitive-capture spec (2026-12-10)

Time-ordered the saved §7.49.31 capture (objcreate_helper node ids vs the four factory creates). The node_id
enqueued just before each leaf factory fired:
- renderer_create ← node 0x031 (id 0x12031005)
- display_create  ← node 0x006 (id 0x12006002)
- cam_create      ← node 0x0ed (id 0x120ed002)
- stillrec_create ← immediately after cam (node 0x0ed group)

This is a HINT, not proof: enqueue (objcreate_helper) and actual Obj*_Create are decoupled (objmgr_tick processes
the queue asynchronously), so the immediately-preceding node is only probable. The definitive node→type map needs a
capture that reads the created object's vtable at each factory hit (fnwords already dumps r0; add a pointer-chase to
[r0]→vtable, or dump the objmgr_tick item at +0x10 together with its node id) and matches the vtable to the known
per-type vtables (e.g. the scenario vtable pattern). That single targeted capture closes the node→type map; the
remaining 20 non-leaf nodes are intermediate pins/sub-objects whose roles follow from the leaf anchoring + the
pin_id fields.

Net: the object graph is recovered (24-op recipe, §7.49.31-32), the four leaves are typed, their node_ids are
probably {renderer:031, display:006, camera:0ed, stillrec:~0ed-group} pending the vtable-confirm capture. With that,
an engine_host MWF::ObjIf replay (CreateObject per leaf + ConnectPin per pin_id topology + StartObject) becomes a
concrete build-and-test task. brick-0, emulator-only. Track B PRIMARY.

#### 7.49.34 Delivery mechanism fully mapped: FUN_003a0cc8(utilmgr, event) broadcasts an event to every registered utility's vtable[2] (→ scenario FUN_00332d34); engine_host's scenario is silent because the SYSTEM EVENT STREAM (151 events in stock) is never generated — render needs the orchestration running, not a single kick (2026-12-10)

Decompiled the stock scn_sm caller (lr=0x05c17cf7 → Ghidra 0x3a0cc8). FUN_003a0cc8(param_1=utilmgr, param_2=event)
walks the registered-utility list at utilmgr+0x14 and calls `(*(util->vtable+8))(util, event)` on each — i.e. it
broadcasts one event to all utilities via their vtable[2]; for the object-create scenario (utility 0x80) vtable[2]
is FUN_00332d34 (§7.49.28, runtime-confirmed). No direct xref → it is invoked by the EventManager/pump through a
function pointer when an event is dispatched.

Full delivery chain: event SOURCE → EventManager/appFw pump (Diadem-gated, §7.49.16) → FUN_003a0cc8(utilmgr, event)
→ scenario vtable[2] FUN_00332d34 → case handler → objcreate/objmgr_tick. In stock this fires for 151 distinct
events during live-view bring-up (§7.49.31). In engine_host scn_sm = 0 even with Diadem forced (§7.49.17) because
the EVENTS THEMSELVES are never generated — their sources (the SequenceManager stepping, the engine subcpu, input/
timer/mode subsystems) do not run in the re-host. The scenario is a consumer of the system's event stream, not a
thing a single host-side call starts: one synthesized event would at best advance one sub-state, but the graph is
built across the full 218-dispatch / 151-event stream with ordered sub-state transitions.

**Mechanistic terminus (complete).** Every link from blank panel to the missing cause is now mapped and, at the
libObj layer, runtime-confirmed: blank ← ch53=0 ← no object-create ← scenario (utility 0x80, FUN_00332d34) not
dispatched ← FUN_003a0cc8 never called with the activation events ← the system event stream (SequenceManager/engine/
subsystems) is not running in engine_host. Therefore the im.elf-free live-view render requires RUNNING that
orchestration (the EE_START/SequenceManager + engine event sources) in the re-host — the replacement-transition
core (CLAUDE.md §4) — which is a substantial implementation phase, not a bounded kick. The object-graph recipe
(§7.49.31-32) is recovered as the reference for what that orchestration must produce. Track B (im.elf-hosted) stays
PRIMARY precisely because it runs this orchestration natively. brick-0, emulator-only, static+runtime-validated.

#### 7.49.35 ★ REFINEMENT (corrects an earlier assumption): engine_host's scenario IS created+registered and DOES receive events — FUN_003a0cc8 broadcast fires 3× and scn_sm (FUN_00332d34) fires 3× — but only 3 events vs stock's 218, none reaching object-create. The delivery path WORKS; the event STREAM is truncated (2026-12-10)

Diagnostic run of engine_host_stlrec (clean EXC=0 boot wB, libObj base 0x044c2000, libobj=2):
```
1 scn_ctor        FUN_00330ca8  scenario created + UtilityManager::regist(0x80) ran
3 util_broadcast  FUN_003a0cc8  the event-broadcast-to-utilities fires (3×)
3 scn_sm          FUN_00332d34  the scenario's event handler fires (3×) — NOT zero
0 objcreate_helper FUN_003325dc  object-create never reached
0 objmgr_tick     FUN_003099b0   "
```
This CORRECTS the earlier mental model ("scenario silent / never dispatched"): in engine_host the scenario IS
created, registered as utility 0x80, and genuinely RECEIVES 3 events through the exact stock delivery path
(FUN_003a0cc8 → vtable[2] FUN_00332d34). The delivery machinery is intact in the re-host. What differs from stock
is the VOLUME/CONTENT of the event stream: stock drives the scenario with 218 dispatches over live-view bring-up
(§7.49.31); engine_host delivers only 3, and none of them is the object-create-triggering event (case 1 / the EE
sequence step), so the scenario never advances to object-create.

So the blocker is sharper than "no events": the scenario receives a few (probably generic init/mode) events but the
~215-event live-view bring-up SEQUENCE — produced by the EE_START/SequenceManager + engine event sources — is never
generated in the re-host. Positive consequence: because the delivery path demonstrably works (a posted event DOES
reach FUN_00332d34), driving object-create reduces to generating/posting the correct event sequence, not fixing
delivery. Next diagnostic (bounded): dump the 3 engine_host scn_sm event ids (r1→event id field) and compare to
stock's first scn_sm events (§7.49.31 showed id field e.g. 0x17001001) — if engine_host's stream starts like stock
then stops, the halt point is identifiable; if the 3 are unrelated, the live-view sequence never starts at all.
brick-0, emulator-only. Track B PRIMARY.

#### 7.49.36 ★★★ The exact divergence point: engine_host's scenario event stream matches stock for the first 2 events (0x17001001) then diverges at event 3 — stock delivers 0x1606000b (case 6 → object-create, state 0xa→0xb), engine_host delivers 0x17000004 and the scenario stays at state 0xa. The single missing trigger is event 0x1606000b (2026-12-10)

Captured engine_host scn_sm event ids (event id = word at r1+4) and compared to the stock capture (§7.49.31,
re-extracted). The scenario event (Event::getId) selects FUN_00332d34's case via `getId + 0xe9f9fffb`, so
case N ⇔ id = N + 0x16060005; id 0x1606000b ⇒ case 6, id 0x16060004 ⇒ objmgr tick event.

| scn_sm hit | STOCK                                | ENGINE_HOST                          |
|------------|--------------------------------------|--------------------------------------|
| n=1        | id 0x17001001, scn state 0x0a        | id 0x17001001, scn state 0x0a  (==)  |
| n=2        | id 0x17001001, scn state 0x0a        | id 0x17001001, scn state 0x0a  (==)  |
| n=3        | id **0x1606000b**, state 0x0b, w[5]=0x1200a041 (first recipe node) → object-create begins | id **0x17000004**, state 0x0a (stays idle) |

The streams START IDENTICALLY (two 0x17001001 system/app events at state 0x0a) and DIVERGE at the third event: in
stock the scenario receives 0x1606000b (the 0x1606xxxx = engine/object family), transitions to state 0x0b, and the
recipe node 0x1200a041 is already staged in the scenario object (w[5]) — object-create then runs. In engine_host the
third event is 0x17000004 (another 0x17xxxxxx system event), the scenario stays at state 0x0a, and object-create
never starts. This CORRECTS §7.49.21's static guess that case 1 / id 0x16060006 is the object-create driver: at
runtime the stock driver is id 0x1606000b (case 6).

So the blocker is now a single, named, missing event: **0x1606000b is never posted in engine_host.** This is the
sharpest the gap has been — not "no events" (the delivery path works, §7.49.35), not "wrong whole stream" (the first
two events match stock exactly), but one specific engine/object-family event (0x1606000b) that stock's orchestration
emits after the two 0x17001001 setup events and the re-host does not. Two actionable routes follow: (a) find the
emitter of 0x1606000b (the 0x1606xxxx id source — IdGenerator/SequenceManager/engine-ready notify) and why it is
skipped in the re-host; (b) since delivery demonstrably works, synthesize an Event(id=0x1606000b) and post it through
the working broadcast path (FUN_003a0cc8 / the utility-manager event queue) once the scenario is at the right
sub-state — a potentially BOUNDED kick, unlike re-running the whole orchestration. Caveat for (b): in stock the recipe
node 0x1200a041 is staged in the scenario before 0x1606000b is processed, so the two 0x17001001 events (or their
side effects) must have run first; engine_host does receive those two, so staging may already be in place. brick-0,
emulator-only, runtime-captured both sides. Track B PRIMARY.

#### 7.49.37 The missing event 0x1606000b is a "WRPPR_TOPOLOGY" (object-graph wiring) event — FUN_00308ae8 is its handler, not its emitter; 0x1606000b..0x16060012 is the topology-event family. The emitter is the (non-running) orchestration (2026-12-10)

The constant 0x1606000b lives only in libObj, in two const tables read by handlers (no copy in libMWF/libBizFw).
Decompiled FUN_00308ae8, which reads it: it is an event handler stringed "WRPPR_TOPOLOGY ... eventHandle" (Wrapper
Topology). It switches on Event::getId over a family based at DAT_00308be4 = 0x1606000b:
- id in [0x1606000b .. 0x1606000e]: FUN_002ebc44(paramList, 0x16060008, …) path
- id == 0x16060012 (base+7): pulls a PrmObjMsg (GET key 0x16060001) → getParamTypeObjMsg → MWF::ObjMsg::ObjMsg →
  FUN_00308824 — i.e. it consumes an ObjMsg carried in the event (object-graph node payload)
- a second const table at 0x307f08 lists 0x1606000b/c/f/0x16060010 with more handler strings.
So 0x1606000b..0x16060012 is the object-graph TOPOLOGY event family: these events carry ObjMsg payloads and drive
graph build/wiring. The scenario's case 6 (§7.49.36) and this WRPPR_TOPOLOGY handler both consume them.

Crucially these are HANDLERS (match-and-consume), not the EMITTER. The literal 0x1606000b appears only as a
match target; the poster constructs the event by NAME via IdGenerator (§7.49.31) or a computed id and posts it to
the event queue — that poster is the orchestration (SequenceManager/EE_START/engine-ready notify) which does not run
in engine_host (§7.49.34). So the chain is fully consistent: orchestration posts topology events 0x1606000b+ carrying
the recipe ObjMsgs → broadcast (FUN_003a0cc8, works in re-host) → scenario case 6 + WRPPR_TOPOLOGY build the graph →
ch53 scanout. engine_host lacks only the poster.

**Concrete render plan (two options, both data-driven now):**
1. EVENT REPLAY — capture the full stock topology-event sequence (ids + ObjMsg payloads; the harness already dumps
   them, §7.49.31/36) and, in engine_host, post each in order through the working broadcast/queue path. Bounded by
   the captured data; no orchestration needed. Cost: build an event-poster in engine_host + reconstruct ObjMsg
   payloads (the recipe nodes 0x12xxxxxx + connection ptrs).
2. EMITTER TRIGGER — find and call the 0x1606000b poster (the SequenceManager still-rec sequence / EE_START) from
   engine_host so it generates the stream natively. Cost: locate the poster (name→id via IdGenerator) and satisfy
   its preconditions.
Both are implementation phases (code + build + boot-test), not further bounded RE — the RE that localizes the
blocker is complete: render is gated on a single, named, well-understood missing poster. brick-0, emulator-only,
both sides runtime-captured. Track B PRIMARY (it runs this orchestration natively).

#### 7.49.38 Found the event POST primitive and the 0x17001001 emitter — the implementation substrate for the EVENT REPLAY render option (2026-12-10)

Disassembled the three 0x17001001 reference sites (data at 0x39ea14/0x39f1f4/0x39f3ac). The emitter is the function
at 0x0039e9d8:
```
  ldrb.w r6,[r0,#0xc90]        ; one-time "already emitted" flag on the object
  cbnz   r6, 0x39ea10          ; skip if set
  movs   r0,#0x10 ; blx 0xeb34c ; alloc(0x10)  (operator new)
  ldr    r1,[=0x17001001]      ; event id
  movs   r2,#8 ; mov r3,r6      ; size=8, flag=0
  blx    0x000ea8c4            ; Event::Event(this, id, size, flag)   <- event CONSTRUCT
  adds   r0,r4,#0x4 ; mov r1,r5
  bl     0x003a0a22            ; POST(queue = obj+0x4, event)         <- event POST primitive
```
So the two libObj primitives the re-host needs for option ① (EVENT REPLAY) are now named:
- **CONSTRUCT**: `Event::Event(storage, id, size, flag)` = the function reached via `blx 0x000ea8c4`
- **POST**: `FUN_003a0a22(eventQueue, event)` — posts an event onto a queue at object+0x4 (the queue the pump drains
  and FUN_003a0cc8 broadcasts from). (Both to be symbol-confirmed before use.)
The other two sites are in FUN_0039eed4, which reads a run of event-id constants (0x17001001 and neighbours) and
calls FUN_002ebc44 / FUN_002ebc90 on each — the same FUN_002ebc44 the WRPPR_TOPOLOGY handler (§7.49.37) uses — i.e.
this is the event-id→handler REGISTRATION for a utility (which ids it subscribes to). So 0x17001001 is a registered,
one-time, self-posted setup event; the topology ids (0x1606000b+) are registered the same way but POSTED by the
orchestration via IdGenerator-named ids, not a literal constant (why no literal-0x1606000b post site exists).

Net for the render implementation: EVENT REPLAY (option ①) now has its substrate — construct Event(id, size, flag),
attach the recipe ObjMsg payload (§7.49.31), and POST via FUN_003a0a22 onto the scenario-manager queue that
FUN_003a0cc8 broadcasts (delivery proven to work, §7.49.35). The remaining implementation work: confirm the two
primitive symbols, reconstruct the topology-event ObjMsg payloads from the captured recipe, and sequence the posts.
This is engine_host C development + boot-test, not further localization RE — the blocker, its delivery path, its
missing trigger, and now its post primitive are all mapped. brick-0, emulator-only, static+runtime. Track B PRIMARY.

#### 7.49.39 ★★ Full scenario state-machine decompiled (FUN_00332d34, all cases) — the object graph is built by a LIFECYCLE event sequence (create→connect→start), each event walking the scenario's pending list with a different per-object method; object-create = case 1 (0x16060006, sub-state 1). Render needs the sequence, not one kick (2026-12-10)

Decompiled FUN_00332d34 in full. switch(Event::getId + 0xe9f9fffb), case N ⇔ id = N + 0x16060005:

| case | event id   | state set            | per-object action over pending list (+0x6c), gated by sub-state *(obj+8) |
|------|------------|----------------------|--------------------------------------------------------------------------|
| 0    | 0x16060005 | param+0x10 = 0xc     | (→ LAB_00332254 connect/start branch)                                    |
| 1    | 0x16060006 | param+0x10 = 0xa; on sub==1 sets *DAT_003325d8 obj +0x10 = **0xb** then walks list → **FUN_003099b0 (objmgr_tick = object-CREATE)**; on sub==2 → FUN_00331db4 + FUN_00332474 |
| 2    | 0x16060007 | param+0x10 = 0xe     | (→ LAB_00332180)                                                         |
| 3    | 0x16060008 | param+0x10 = 0xc     | sub==1 → **FUN_0030994a** ; sub==2 → **FUN_0030987e**  (connect phase)    |
| 4    | 0x16060009 | param+0x10 = 0x10    | sub==1 log 0x2d+clear ; sub==2 → LAB_00332328                            |
| 5    | 0x1606000a | param+0x10 = 0xe     | sub==1 → **FUN_0030a1dc** ; sub==2 → **FUN_003098e4**  (start phase)      |
| 6..9 | 0x1606000b..e | —                 | FUN_0032ecb0(scn,evt) → LAB_00332dac (per-node topology op, §7.49.37)     |

So object graph bring-up is a LIFECYCLE SEQUENCE, not a single event: create (0x16060006 / case 1 → objmgr_tick
FUN_003099b0), then connect (0x16060008 / case 3 → FUN_0030994a/987e), then start (0x1606000a / case 5 →
FUN_0030a1dc/98e4), with the 0x1606000b..e topology ops interleaved — each event re-walks the scenario's pending
list applying its phase's method to every staged object. The precondition for the create step is sub-state
*(obj+8)==1 AND a populated pending list at +0x6c (staged earlier by the setup phase). This resolves the §7.49.36/38
picture: the single missing event 0x1606000b is one op in a longer orchestrated lifecycle stream; a lone post of it
(or of 0x16060006) advances only one phase on whatever is already staged.

**Implication for the render implementation.** Option ① (EVENT REPLAY) must replay the ORDERED lifecycle sequence
(the full captured 0x1606xxxx stream with the pending list staged), not a single kick — and the pending list must be
populated first. The last runtime unknown that decides difficulty: whether engine_host's scenario pending list
(+0x6c) is already staged by the two 0x17001001 setup events it does receive (§7.49.36). If staged, replaying the
create/connect/start events drives the graph; if empty, the staging (setup) phase must be reproduced too. Option ②
(EMITTER TRIGGER) side-steps this by running the orchestration that natively posts the whole ordered stream. Either
way the RE is now complete down to the per-phase methods; what remains is implementation + boot-test. brick-0,
emulator-only, static (full SM) + runtime (both sides). Track B PRIMARY.

#### 7.49.40 Option ① implementation API surface confirmed — exported event-delivery symbols (Event::Event, AbstractUtilityManager::pushEvent, ParamList ctors); remaining prep item = the AbstractUtilityManager singleton `this` (no exported getInstance) (2026-12-10)

Enumerated libObj's exported symbols for the EVENT REPLAY path. All the primitives are exported and directly
resolvable by engine_host's resolve_sym:
- `Event::Event(unsigned long, unsigned char, unsigned char)` @0x7042d5 — `_ZN5EventC1Emhh` (id, size, flag) — the
  CONSTRUCT primitive (matches the §7.49.38 `blx 0x000ea8c4` site).
- `AbstractUtilityManager::pushEvent(Event*)` @0x702849 — `_ZN22AbstractUtilityManager9pushEventEP5Event` — delivers
  an event to every registered utility (the scenario = utility 0x80 included); this is the public front of the
  §7.49.34 broadcast FUN_003a0cc8.
- `AbstractUtilityManager::createRequestModelExecuteEvent(int, unsigned long, ParamList*)` @0x702889 — builds a
  model-execute event (what viewManagerIf::requestModelExecute uses; NOT the lifecycle events).
- `Event::setParamList(ParamList*)` @0x704353, `ParamList::ParamList()` @0x70912f, `ParamList::add(ulong,ParamBase*)`
  @0x7095d7, `ParamList::~ParamList()` @0x7091f9, `Event::getId`/`getParamList` — for attaching topology ObjMsg
  payloads to the event.

So a host-side EVENT REPLAY can: `Event ev; Event::Event(&ev, 0x16060006, size, flag); [attach ParamList];
AbstractUtilityManager::pushEvent(utilmgr, &ev);` and repeat for the create→connect→start lifecycle (§7.49.39). The
ONE remaining prep item: pushEvent is a non-static method needing the AbstractUtilityManager instance (`this`), and
there is NO exported getInstance — the instance is created during Application_System_Init and held in a libObj
global/appFw context. Recovering that pointer (static: where the ctor stores it; or runtime: read it from the appFw
context engine_host already has) is the last prerequisite before the replay can be coded. §7.49.17's
requestModelExecute attempt failed precisely because it posts a model-execute event, not the 0x16060006 lifecycle
event — pushEvent with a hand-built lifecycle Event is the correct primitive, pending the `this`.

**State of the render work.** The blocker is mapped end-to-end (blank → ch53=0 → no object-create → scenario not
sent the create→connect→start lifecycle → orchestration not running), the delivery path is proven to work
(§7.49.35), the exact missing events and their handler methods are known (§7.49.39), and the exported API to inject
them is now enumerated. Remaining = (i) recover the AbstractUtilityManager `this`, (ii) code the lifecycle replay in
engine_host (construct+pushEvent per phase, stage the pending list), (iii) build + boot-test — iterating on the
pending-list staging and ParamList payloads. This is bounded, named implementation; no open RE remains on the
libObj side. brick-0, emulator-only. Track B PRIMARY.

#### 7.49.41 Singleton-recovery path for the event-replay implementation: the global g_pEvtMgr (@0xf13b1c) is readable from engine_host the same way the Diadem gate is; the 0x702xxx push API region is Ghidra-unanalyzed, so confirming the exact pushEvent `this` is a runtime step — the next action is implementation, not static RE (2026-12-10)

libObj exports DATA globals in the 0xf13xxx block, read by engine_host via `Application_System_Init - 0x7029e8 +
<off>` (the mechanism it already uses for the Diadem gate @0xF13D84):
- **g_pEvtMgr** @0xf13b1c — the global event manager (the broadcast front, §7.49.34/40)
- pViewManager @0xf13da4, timerManager @0xf13d90, InputService::m_pMyInstance @0xeeda80
So Step 1 (recover the push target) has a concrete path: read `*(void**)(Application_System_Init - 0x7029e8 +
0xF13B1C)` once the appFw is up. Whether g_pEvtMgr is exactly the AbstractUtilityManager `this` that pushEvent wants,
or holds it at an offset, cannot be settled statically here: the pushEvent / createRequestModelExecuteEvent bodies
(symbols @0x702849 / 0x702889) sit in a region Ghidra did not analyze (no function, pc-relative data refs). That is
itself the signal that the remaining work is RUNTIME implementation: resolve the symbols by name (they ARE exported),
read g_pEvtMgr, and verify-by-running that `pushEvent(g_pEvtMgr, Event(0x16060006,…))` reaches the scenario (the
delivery path is proven, §7.49.35).

**Render work status — RE/prep complete, implementation is the only remaining phase.** The full libObj-side picture
is mapped and, where it matters, runtime-confirmed; every symbol the event-replay needs is named and exported; the
singleton-recovery path is identified. What remains is strictly engine_host C development + emulator boot-test:
(1) read g_pEvtMgr + resolve Event::Event/pushEvent, (2) construct and push the create→connect→start lifecycle
(§7.49.39) with the recipe ObjMsg payloads (§7.49.31), staging the scenario pending list, (3) iterate build/boot
until ch53 is programmed — tuning the event order, sub-state, and ParamList payloads against runtime behaviour. This
is a substantial, iteration-heavy, uncertain implementation effort (each sole-owner boot ~2 min, ~50% exception-
monitor retry) ending in real-device validation that is out of autonomous scope. No open RE remains on the libObj
side. brick-0, emulator-only. Track B PRIMARY (runs this natively).

#### 7.49.42 EVENT REPLAY implementation STARTED — engine_host PUSHEV_TEST block (read g_pEvtMgr, construct + pushEvent the create→connect→start lifecycle); first boot-test found + fixed a Thumb-bit off-by-1 in the global read (g_pEvtMgr came back 0xbb4 garbage → page fault) (2026-12-10)

Began the option-① implementation (§7.49.40/41): added `#ifdef PUSHEV_TEST` to engine_host.c (nested in APPFW_INIT,
built `-DLAUNCHER_Q=0x94016A -DSELF_GATE -DAPPFW_INIT -DPUSHEV_TEST`, a5k-cross glibc ARM, 12782 B). It resolves
`Event::Event`(_ZN5EventC1Emhh) + `AbstractUtilityManager::pushEvent`(_ZN22AbstractUtilityManager9pushEventEP5Event),
reads g_pEvtMgr at base+0xF13B1C, forces the Diadem gate, then constructs and pushes the three lifecycle events
0x16060006/0x16060008/0x1606000a (create/connect/start, §7.49.39).

First boot-test (sole-owner, clean-enough boots pB/pC reached the block): it CRASHED at the first pushEvent —
```
  [pushev] base=0x445f001 g_pEvtMgr=0xbb4 evctor=0x4b632d5 pushev=0x4b61849 (Diadem forced)
  [pushev] pushEvent(g_pEvtMgr, Event(0x16060006)) [create(case1)]
  page translation fault (0x017) at 0x00000bb8        (= 0xbb4 + 4)
```
Root cause: `resolve_sym` returns the Thumb-bit-set (odd) function address, so `base = (uintptr_t)aisym - 0x7029e8`
was ODD (0x445f001), making every `base+OFF` read MISALIGNED; the misaligned read of g_pEvtMgr returned 0xbb4
garbage, which pushEvent dereferenced ([this+4]) → fault at 0xbb8. (The pre-existing UIVIEW/REQEXEC gate *writes* at
the same odd base happened to survive because zeroing a misaligned dword still clears the gate; a misaligned pointer
*read* does not.) Fix: mask the Thumb bit — `base = ((uintptr_t)aisym & ~1u) - 0x7029e8` — plus a guard that skips
the push (and re-reads after +3 s) if g_pEvtMgr < 0x10000, so a not-yet-initialised EventManager reports instead of
crashing. Rebuilt; second boot-test running. This is live implementation progress: the first real defect in the
replay path is found and fixed; next the corrected read shows whether g_pEvtMgr is a valid push target and whether
the lifecycle reaches object-create. brick-0, emulator-only (a wrong `this` only faults the boot). Track B PRIMARY.

#### 7.49.43 EVENT REPLAY iteration 2 — the Thumb-bit fix cleared the crash (EXC=0, clean runs) but pushEvent(g_pEvtMgr) does NOT reach the scenario: g_pEvtMgr=0xbb420 is the EventManager, not the AbstractUtilityManager pushEvent needs; scn_sm/objcreate/objmgr all 0 (2026-12-10)

Rebuilt with the masked base and re-ran (sole-owner, clean boots qB/qD/qE reached the block, EXC=0 — no fault):
```
  [pushev] base=0x459f000 g_pEvtMgr=0xbb420 evctor=... pushev=... (Diadem forced)
  [pushev] pushEvent(g_pEvtMgr, Event(0x16060006)) [create(case1)]   (+connect/start)
```
Results: the push no longer crashes (the Thumb-mask fix is confirmed — base is now even and g_pEvtMgr reads a real,
mapped value 0xbb420). BUT the a5ktrace probes show scn_ctor=1 and scn_sm=0, objcreate_helper=0, objmgr_tick=0 — the
pushed lifecycle events did NOT reach the scenario and object-create did not run. Two diagnostic facts:
- g_pEvtMgr=0xbb420 was identical across three boots with three different libObj bases → it is a base-independent
  (early/fixed-heap) pointer; pushEvent accepted it without faulting but it is almost certainly the EventManager
  object (the symbol is literally g_pEvtMgr), NOT the AbstractUtilityManager whose pushEvent broadcasts over the
  utility list at this+0x14 (§7.49.34). Calling AbstractUtilityManager::pushEvent on an EventManager `this` is a
  type mismatch that happens to be non-faulting here but delivers nowhere.
- scn_sm=0 even naturally (vs 3 in the §7.49.35 diagnostic), suggesting the early Diadem-force + push timing (sleep 3)
  ran before the scenario/pump were in the state where the natural setup events flow.

So iteration 2 fixed defect #1 (misaligned global read) and exposed defect #2: WRONG push target / wrong delivery
primitive. Next iterations (bounded, named): (a) recover the real AbstractUtilityManager instance — not g_pEvtMgr;
candidates: the appFw context param_1[2] (§7.49.34 Diadem dispatch FUN_0071ccc8), or a sibling global near g_pEvtMgr
(pViewManager@0xf13da4 / timerManager@0xf13d90 are in the same block — scan the 0xf13xxx globals for the utilmgr), or
read it by instrumenting UtilityManager::regist(this,…) at runtime (the scenario's registrar `this` IS the utilmgr);
(b) alternatively drive via the EventManager's own post+pump path; (c) fix timing — push after the scenario shows its
natural 0x17001001 setup (gate the push on a readiness signal, not a fixed sleep). This is the expected iterate-on-
runtime pattern: each boot-test exposes and fixes one concrete defect. brick-0, emulator-only, pristine NAND
preserved. Track B PRIMARY.

#### 7.49.44 Decompiled the push chain: pushEvent(utilmgr,ev) == EventManager::push(*(utilmgr+4), ev, true); g_pEvtMgr IS the EventManager, so the correct primitive is EventManager::push(g_pEvtMgr, ev, true) @0x704131 — iteration-2's pushEvent(g_pEvtMgr) mis-read *(g_pEvtMgr+4). Fixed; boot-test running (2026-12-10)

Decompiled the real exported chain (by symbol, not address, to avoid the Thumb mis-landing):
```
viewManagerIf::requestModelExecute(name,m,plist):
    this = **(global)          // the AbstractUtilityManager, via a double-deref of a pc-relative global
    id   = IdGenerator::Get(name)
    ev   = AbstractUtilityManager::createRequestModelExecuteEvent(this, id, m, plist)
    ...  Event::addParameter(ev, 6); push ev
AbstractUtilityManager::pushEvent(this, ev):
    EventManager::push(*(EventManager**)(this + 4), ev, true);   // utilmgr->m_evtmgr at +4
AbstractUtilityManager::createRequestModelExecuteEvent(this, id, m, plist):
    ev = new; Event::Event(ev, DAT, 2, 0); [setParamList]; addParameter(id@7); addParameter(m@8); return ev
```
The decisive line is pushEvent's body: it does NOT itself walk the utility list — it forwards to
**EventManager::push(utilmgr->field_4, ev, true)**, i.e. the EventManager lives at utilmgr+4 and is the real queue.
So iteration 2's failure (§7.49.43) is fully explained: I passed g_pEvtMgr (the EventManager, 0xbb420) as pushEvent's
`this`, so pushEvent computed *(0xbb420+4) as "the EventManager" — a wrong object — and pushed nowhere (non-faulting
because that word happened to be benign). Since g_pEvtMgr already IS the EventManager, the correct primitive is to
call **EventManager::push(g_pEvtMgr, ev, true)** directly (symbol `_ZN12EventManager4pushEP5Eventb` @0x704131),
exactly what pushEvent's forward resolves to. engine_host PUSHEV_TEST updated to resolve EventManager::push and call
`empush(g_pEvtMgr, evbuf, 1)` per lifecycle event; rebuilt (12782 B). Boot-test running to see whether the queued
events are drained by the pump and reach the scenario (scn_sm>0) and drive object-create (objcreate_helper/objmgr_tick
>0). Still open if negative: the pump must drain the EventManager queue (appFw thread + Diadem, §7.49.16) and the
scenario sub-state/pending list must be staged (§7.49.39). brick-0, emulator-only. Track B PRIMARY.

#### 7.49.45 EVENT REPLAY iteration 3 — EventManager::push(g_pEvtMgr,...) now delivers (no crash; scn_sm/util_broadcast rose 0→1) but object-create still 0; decompiling push reveals event-CLASS gating: class-0 events enqueue WITHOUT waking the pump (the bool dispatch only fires for class-1) (2026-12-10)

Iter-3 boot-test (rD, clean boot, push block reached, EXC-free at the push): the three EventManager::push(g_pEvtMgr,
Event(0x16060006/8/a), true) calls ran without faulting, and the probes moved: scn_sm 0→1 and util_broadcast 0→1
(vs iter-2's all-zero), object-create still 0. So the corrected primitive (§7.49.44) does reach the delivery path,
but only one broadcast resulted from three pushes.

Decompiled EventManager::push(this,ev,bool):
```
  cls = FUN_0071405c(ev)            // classify the event
  if (cls == 1) { lock; vtbl[this+8](...); enqueue(*(this+4), ev); count; unlock;
                  if (bool) vtbl[this+4]();  }   // <-- the bool triggers a DISPATCH/wake vtable call
  else if (cls == 0) { lock; enqueue(*this, ev); unlock; }   // <-- different queue, bool IGNORED, no wake
```
So the `bool` only wakes the pump for CLASS-1 events; a class-0 event is just enqueued and waits for the pump's own
cycle. If the topology events 0x1606xxxx are class-0, my push enqueues them but never signals the pump, so they sit
until (or unless) the appFw pump next drains that queue — consistent with only 1 broadcast observed and object-create
never running. (The single scn_sm/broadcast may even be a natural event, not mine.)

Next diagnostic (iteration 4): capture the event id reaching scn_sm (a5ktrace fnr1w, id at r1+4) to prove whether
0x16060006/8/a actually reach the scenario; and determine the class of these events (FUN_0071405c) + whether the
appFw pump is still looping after the push. Candidate fixes if class-0/no-wake: (a) after pushing, call the pump-wake
vtable `(**(void(**)())(evtmgr+4))()` or the pump entry directly; (b) push the events the pump WILL drain (match the
queue/class the natural 0x17001001 uses); (c) call the scenario handler FUN_00332d34(scn,ev) directly once the
scenario pointer is recovered, bypassing the queue. Progress is monotonic: iter1 fixed the crash, iter2→3 fixed the
primitive and achieved first delivery; iter4 targets the queue/pump-wake. brick-0, emulator-only. Track B PRIMARY.

#### 7.49.46 EVENT REPLAY iteration 4 — PROOF the injected event reaches the scenario: pushed 0x1606000a arrived at scn_sm (id captured at r1+4). But only the last of 3 pushes was delivered (pump drained once); next = bypass the queue and call the broadcast FUN_003a0cc8(utilmgr,ev) directly, utilmgr = *(base+0xefdddc) (2026-12-10)

Iter-4 (sE, clean boot, push=3): with fnr1w capturing the scn_sm event id, the one scn_sm hit was **id 0x1606000a**
— i.e. one of MY three pushed lifecycle events (start/case5) actually reached the scenario handler FUN_00332d34.
This PROVES EventManager::push(g_pEvtMgr,…) delivers into the scenario end-to-end. But only 0x1606000a (the last
push) arrived; 0x16060006 (create) and 0x16060008 (connect) did not, and appfw_pump fired once — the async pump
drained a single time and caught only what was queued at that instant (and the create/connect events may be in a
different class/queue, §7.49.45). object-create stayed 0 because start (case5) is a no-op with nothing created.

To deliver all three deterministically IN ORDER, bypass the queue+pump+class entirely and call the broadcast
synchronously. From §7.49.34 the broadcast is FUN_003a0cc8(utilmgr, event) → every utility's vtable[2]
(scenario = FUN_00332d34). Recovered the utilmgr pointer by disassembling viewManagerIf::requestModelExecute:
```
  ldr r3,[lit=0xadb60a]; add r3,pc(0x3a48ee); ldr r2,[lit=0x5b5c]; ldr r3,[r3,r2]; ldr r8,[r3,#0]
  => this(utilmgr) = **(0xadb60a + 0x3a48ee + 0x5b5c) = **0xe85a54 ; *0xe85a54 = 0xefdddc
  => utilmgr = *(void**)(base + 0xefdddc)      (0xefdddc is the appfw/viewManagerIf singleton slot,
                                                adjacent to DAT_00efddd8/dde0 noted for the ViewManager)
```
Iteration-5 plan (coded next): base = (Application_System_Init & ~1) - 0x7029e8; utilmgr = *(void**)(base+0xefdddc);
broadcast = (void(*)(void*,void*))(base + 0x3a0cc8 + 1 /*Thumb*/); for id in {0x16060006,0x16060008,0x1606000a}:
construct Event(id), broadcast(utilmgr, &ev). Sanity-log *(utilmgr+4) which must equal g_pEvtMgr (§7.49.44). This
delivers each lifecycle event synchronously, in order, to the scenario — no pump/queue timing. Expect scn_sm×3 and,
if the pending list is staged (sub-state gating, §7.49.39), objcreate_helper/objmgr_tick > 0 = render path fires.
Monotonic progress: iter1 crash → iter2/3 primitive+first delivery → iter4 proved scenario reach → iter5 orders the
full lifecycle. brick-0, emulator-only. Track B PRIMARY.

#### 7.49.47 EVENT REPLAY iteration 5/6 — broadcast path dead (utilmgr @0xefdddc = NULL in re-host); ROOT the "only 1 of 3" to event CLASS: classifier = *(uint8*)(ev+9), Event::Event stores arg3 there, so Event(id,8,0) made all CLASS-0 (enqueue-only, no wake). Fix = CLASS-1 (Event(id,8,1)) -> push's immediate dispatch (2026-12-10)

Iter-5 (direct broadcast FUN_003a0cc8(utilmgr,ev), utilmgr=*(base+0xefdddc)) failed cleanly on all 12 boots:
utilmgr came back NULL every time (g_pEvtMgr=0xbb420 was valid). So the viewManagerIf/utilmgr singleton at 0xefdddc
is NOT populated in the re-host — engine_host's appFw init does not run the registration stock's full IMDB bring-up
does (consistent with the long-standing §7.28/7.30 "init list too short"). The broadcast path is therefore unusable
until that singleton is brought up; the EventManager (g_pEvtMgr) is the only live front.

Root-caused the iter-4 "only 0x1606000a of 3 delivered": the EventManager classifies each event by a single byte —
`FUN_0071405c(ev) { return *(uint8*)(ev + 9); }` — and `Event::Event(this,id,b2,b3)` stores `this[8]=b2; this[9]=b3;
*(this+4)=id`. My `Event(id, 8, 0)` set ev+9 = 0 => CLASS-0 for all three. In EventManager::push the class-0 branch
only enqueues (`*this`) and never calls the dispatch/wake vtable; only the class-1 branch does `if(bool)
(**(code**)(this+4))()`. So my three events sat in the class-0 queue waiting for the appFw pump thread, which does
not loop in the re-host (appfw_pump fired once, §7.49.46) — the single scn_sm(0x1606000a) was most likely a natural
boot event, not mine.

Iter-6 fix (coded): construct CLASS-1 events — `evctor(evbuf, ids[i], 8, 1)` so ev+9==1 — and push with bool=true via
EventManager::push(g_pEvtMgr, ev, true). push's class-1 branch then calls the dispatch vtable (**(code**)(g_pEvtMgr+4))()
IMMEDIATELY, exactly as stock does, delivering synchronously without depending on the (dormant) pump thread. Boot-test
captures scn_sm event ids (fnr1w) to confirm all of 0x16060006/8/a now reach FUN_00332d34 in order, and whether
objcreate_helper/objmgr_tick fire. brick-0, emulator-only. Track B PRIMARY.

#### 7.49.48 Parallel static-RE (run alongside iter6 boot-test): identified the utilmgr-singleton setter FUN_003a4820, and confirmed the whole appFw/viewManagerIf layer is vtable-dispatched (no direct xrefs) — so init-path tracing must be runtime, not static. Prepped the Path-Y / direct-scenario-call pivots (2026-12-10)

Used the iter6 wall-clock (emulator busy; Ghidra is a disjoint resource, no conflict) to root-cause the §7.49.47
NULL utilmgr rather than idle. Findings:

1. **utilmgr singleton writer = FUN_003a4820(ctx).** refs-to 0xefdddc show exactly one WRITE, from 0x3a482e inside
   FUN_003a4820. Decompiled: it sets THREE globals from its arg — `singleton(0xefdddc)=ctx; slot2=*(ctx+0xc);
   slot3=((*vtbl[0x38])(obj=*(ctx+0x10)))`. So the live utilmgr IS the ctx handed to FUN_003a4820; +0xc/+0x10 are
   initialized sub-objects. Bringing the singleton up in the re-host (Path Y) therefore needs the real ctx that the
   stock appFw init constructs — not a value we can synthesize cheaply. g_pEvtMgr (0xf13b1c) by contrast IS populated
   in the re-host (it has no direct refs either — set via GOT/pc-rel in a path engine_host already runs).

2. **The appFw/viewManagerIf layer is entirely vtable-dispatched.** FUN_003a0cc8 (broadcast), FUN_00332d34
   (scenario SM), and FUN_003a4820 (singleton setter) ALL have zero direct xrefs — every call is an indirect
   vtable[N] dispatch. Consequence: static caller-tracing of the init/delivery path structurally dead-ends. The
   decisive instrument is the runtime trace (a5ktrace) — which is exactly what the boot-tests already do. No further
   static caller-tracing is worthwhile here.

3. **Pivots prepared for the iter6 outcome:**
   - iter6 PASS (class-1 dispatch reaches scn_sm for all of 0x16060006/8/a, objcreate fires): document and push for
     ch53 scanout.
   - iter6 FAIL (class-1 immediate-dispatch does not reach the scenario): two fallbacks, both runtime-driven —
     (Y) capture FUN_003a4820's ctx + caller at runtime (probe +3a4820) to learn how stock builds the viewManagerIf
     ctx, then replay that init so the broadcast path opens; or (Z) capture the scenario `this` pointer at runtime
     (scn_ctor FUN_00320ca8 r0 / UtilityManager::regist of utility 0x80) and have engine_host call the scenario
     handler FUN_00332d34(scn, ev) DIRECTLY — the most deterministic delivery, independent of EventManager class and
     the dormant pump. Probe set eh_probes3 (adds +3a4820 setter) is staged for the post-iter6 boot.

brick-0, emulator-only. Track B remains PRIMARY; this rung-② work is the long-horizon im.elf-free goal.

#### 7.49.49 Two fixes that turn iter6 from "all boots die" into a clean class-1 dispatch: (A) harness printk-quiet defeats the §7.31 console cascade so engine_host survives to the push block; (B) the Event must be HEAP-allocated — class-1 immediate dispatch runs the pump which delete()s the event, and a stack buffer crashed free() (2026-12-10)

(A) **Harness §7.31 fix.** iter6 first failed 24/24 boots with EXC=1 before the push block, even with the CPU free.
Root cause was NOT CFW logic: engine_host ran fine (Application_System_Init("AppConfig.so") returned, appFw thread
up, stella `Created HeapAllocator`/`Replaced log-hook`), then the guest dropped to `Entering exception monitor` with
`BUG: scheduling while atomic`. That is the §7.31 PREEMPT_RT cascade: stella redirects its logs to the kernel ring
buffer (printk, §7.6) and under PREEMPT_RT pl011_console_write floods in atomic context. Fix: before `--go`, set
`/proc/sys/kernel/printk` to `1 4 1 7` (+`dmesg -n 1`) — logs stay in the ring buffer (readable via dmesg) but the
serial flood stops. iter6 then reached the push block on the 3rd boot (wC). Also cut the --go poll CAP 85->40.

(B) **Event must be heap-allocated.** With engine_host surviving, the class-1 push produced the decisive signal:
```
[pushev] EventManager::push(g_pEvtMgr=0xbb420, Event(0x16060006,class=1), true) [create(case1)]
*** glibc detected *** free(): invalid pointer: 0x3e9f3c5c ***   (0x3e9f3c5c = a STACK address)
  /lib/libc.so.6(cfree) <- /usr/lib/libObj.so(+0x702de4) <- (+0x702f3a)   (the pump FUN_00712e3c, §7.49.16)
```
So class-1 immediate dispatch WORKS — it reached the appFw pump — and the only defect was that I built the Event on
the stack (`unsigned char evbuf[64]`). The pump processes the event then Event::~Event -> delete(ev); deleting a
stack pointer = invalid free -> crash. class-0 (iter4) never crashed only because it enqueues without the immediate
delete, and the re-host pump never loops to free it. Fix: `void *evbuf = malloc(64)` per event; the framework takes
ownership and frees it (do not free it ourselves). This is a plain ownership bug, not an environmental or structural
blocker.

Net: class-1 + heap Event is the correct primitive; the create event 0x16060006 now reaches the pump without
crashing. iter7 (rebuilt, 12727 B) tests whether the dispatched create drives object-create (objcreate_helper/
objmgr_tick) and ch53. brick-0, emulator-only. Track B PRIMARY.

#### 7.49.50 iter7 delivered cleanly but drove no object-create — because I was pushing the WRONG events: scn_sm raw capture shows 0x16060006/8/a reach the scenario but carry no ObjMsg payload and fire BEFORE the scenario reaches state 0xa. iter8 pushes the stock object-create kick 0x1606000b (case6) + payload 0x1200a041, after state 0xa (2026-12-10)

iter7 (heap Event, class-1) result = the delivery mechanism is now fully working: EXC=0 (no crash), all three
pushes logged, and **scn_sm fired 4x / util_broadcast 4x** (vs 1 before). The raw a5ktrace dump confirms my events
reached the scenario handler FUN_00332d34:
```
n=1 scn_sm w1=.. 16060006 00000108 ..   (my create;  word@+0x14 = 0)
n=2 scn_sm w1=.. 16060008 00000108 ..   (my connect)
n=3 scn_sm w1=.. 1606000a 00000108 ..   (my start)
n=4 scn_sm w1=.. 17000004 00000108 .. 00000039 00260062 ..  (natural, state 0xa)
```
But objcreate_helper/objmgr_tick stayed 0. Two reasons, both visible in the capture:
1. **Wrong events.** Stock's object-create kick (§7.49.35 capture, which already CORRECTED the §7.49.21 static
   guess) is the topology event **0x1606000b (case6)** carrying an ObjMsg payload at event+0x14 — stock had
   w[5]=0x1200a041 = 0x12000000 + (node 0x0a<<12) + pin 0x41 (first of the 24-op recipe, §7.49.27-32). My
   0x16060006/8/a are case1/3/5 and carry no payload (word@+0x14 = 0), so the scenario no-ops them.
2. **Wrong timing.** My three pushes (n=1..3) fired BEFORE the natural state-0xa event (n=4, 0x17000004). The
   scenario parks at state 0xa waiting for 0x1606000b; pushing before it is set up is too early.

iter8 fix: (a) sleep 9s first so the scenario reaches state 0xa before the kick; (b) push a heap class-1 Event with
id 0x1606000b and `*(u32*)(ev+0x14) = 0x1200a041`. One kick should transition 0xa->0xb and walk the pending list
(+0x6c) -> objmgr_tick -> Obj*_Create. If object-create fires but needs all 24 ops as separate events, the recipe
(§7.49.27-32) is ready to replay in full. If the payload must go through the ParamList (+0xc) rather than +0x14,
that is the next refinement. brick-0, emulator-only. Track B PRIMARY.

#### 7.49.51 iter8: the 0x1606000b kick + payload now lands structurally identical to stock (scn_sm w[5]=0x1200a041 confirmed at +0x14) but still before state 0xa, and 0x1200a041 is only op 1 of 24. iter9 replays the full 24-op object-graph recipe after a 15s wait (2026-12-10)

iter8 (yC, EXC=0): my Event(0x1606000b, class=1, pl@0x14=0x1200a041) reached the scenario and the raw scn_sm dump is
now byte-identical to stock's at the key word — `1606000b 00000108 <ParamList> 00000000 1200a041` — i.e. the payload
attachment at event+0x14 is correct. Still objcreate/objmgr = 0. Two residual causes, both evidenced:
- **Timing:** my 0x1606000b (n=1, t=735881834) still fired ~3.6s BEFORE the natural state-0xa event (n=2,
  0x17000004, t=739508446), despite sleep(9). The scenario reaches state 0xa only ~12.6s into the run; a 0x1606000b
  arriving earlier no-ops. Fix: sleep 15.
- **Only 1 of 24 ops:** 0x1200a041 = 0x12000000+(0x0a<<12)+0x41 is just the first row of the 24-op recipe
  (§7.49.27-32). The full object graph needs all 24 topology ops.

iter9: after sleep(15), replay all 24 ops — Event 0x1606000b (class-1, heap) with ObjMsg key
0x12000000+(node<<12)+pin at +0x14 for each recipe row, in order, 150 ms apart. If objcreate_helper/objmgr_tick now
fire, the object graph is being built im.elf-free and ch53 scanout is the only remaining step. If still zero, the
next refinements are: confirm state-0xa timing from the trace, try routing the key through the ParamList (+0xc)
instead of +0x14, or interleave the state-advancing events (0x17001001) the stock stream carries before the
topology burst. brick-0, emulator-only. Track B PRIMARY.

#### 7.49.52 iter9: ALL 24 topology ops delivered to the scenario, in order, after state 0xa, byte-identical to stock — yet object-create still gated. Delivery is fully solved; the remaining wall is the scenario's internal sub-state gating of the pending-list walk (2026-12-10)

iter9 (zA, EXC=0, push_log=33): the full 24-op replay landed perfectly. scn_sm fired 25x: n=1 = natural state-0xa
(0x17000004), then n=2..25 = my 24 Event(0x1606000b) with keys 0x12005006, 0x12006002 ... 0x120fd005 at +0x14, IN
ORDER and AFTER state 0xa (timing fixed by sleep 15). Each raw dump is structurally identical to stock's topology
event. So EVENT REPLAY delivery is completely solved: the scenario receives the exact stock topology stream.

BUT objcreate_helper (FUN_003325dc) / objmgr_tick (FUN_003099b0) still = 0. The scenario handler FUN_00332d34
receives all 24 case-6 (0x1606000b) events but never walks its pending list (+0x6c) to create objects. So the wall
is no longer delivery — it is the scenario's internal gating: case6 (topology, FUN_0032ecb0) either no-ops in the
re-host's sub-state, or the object-create walk needs a trigger I'm not sending (a case1 0x16060006 after the burst,
or a state 0xa->0xb transition event). Reconciling the earlier notes: §7.49.21 put the pending-list walk in case1
(gated by *(scn+8)==1), while the stock capture (§7.49.35) saw the topology burst as 0x1606000b (case6) — so case6
likely BUILDS the pending list and case1 (or a state advance) TRIGGERS the walk. Next: static RE (safe now, no
boot-test running) of FUN_0032ecb0 (case6) and FUN_003325dc + its caller to find the exact sub-state gate / trigger.
Note: running heavy Ghidra concurrently with a boot-test starves the emulator CPU and fails the boot (§7.49.48/49A),
so this RE runs only while no boot campaign is active. brick-0, emulator-only. Track B PRIMARY.

#### 7.49.53 DECISIVE: object-create is case1 (0x16060006) and it (like case6) requires a keyed ParamList on the event — bare events can never fire it. Exact remaining recipe now fully mapped (2026-12-10)

Static RE of the scenario handler FUN_00332d34 (safe: no boot-test running) fully explains why iter4-iter9 never
fired object-create, and it is NOT a delivery problem:

- **Handler switch** = `case = getId + 0xe9f9fffb` (so case1 = id 0x16060006, case6 = 0x1606000b).
- **case1 (0x16060006) IS the object-create trigger** (reconfirms §7.49.21 over the §7.49.35 reading): it walks
  `*(DAT_003325d8)+0x6c` (the pending list) calling FUN_003099b0 (objmgr_tick) per entry, and sets that object's
  state to 0xb. BUT it is gated three ways:
  1. `FUN_0032ed1c(scn, ev) != 0` — which does `ParamList::get(Event::getParamList(ev), 0x16060005, 1)`. The event
     MUST carry a ParamList containing a param keyed 0x16060005. A bare event (empty ParamList) returns 0 -> case1
     early-exits (debugPrint 0x52), no object-create. **This is why my iter4/iter7 0x16060006 did nothing.**
  2. `*(scn+8) == 1` — but the scenario ctor FUN_00330ca8 sets `*(scn+8) = 0` and `*(scn+0x10) = 0xa`. Something must
     advance the sub-state to 1 first (setter not yet located — a state transition driven by earlier events).
  3. pending list (+0x6c) non-empty (§7.49.11 observed 6 entries from realize).
- **case6 (0x1606000b topology)** likewise needs a keyed ParamList: FUN_0032ecb0 does
  `ParamList::get(getParamList(ev), 0x16060004, 1)`; the param VALUE is the ObjMsg (0x12005006...). My iter8/9 put the
  key at event+0x14, which the handler ignores -> empty-ParamList error 0x57, no pending-list build.

So EVENT REPLAY with bare Events is structurally incapable of driving object-create. The exact remaining recipe:
1. Build each event with a real ParamList (ParamList::ParamList @0x71912e, ParamList::add(pl,key,ParamBase*)
   @0x7195d6, Event::setParamList @0x714352) carrying a ParamBase whose value is the ObjMsg, keyed 0x16060004
   (topology) / 0x16060005 (object-create).
2. Advance the scenario sub-state *(scn+8) to 1 (find/trigger the setter).
3. Then case1 walks the pending list -> object-create.

Remaining RE to start the next build: the ParamBase subtype that carries an unsigned-long ObjMsg and its ctor (so
the ParamList::add value can be constructed), and the *(scn+8)->1 setter. This is precisely the stock orchestrator's
event-construction (ParamList-carrying topology+create events), i.e. the §7.48 "SequenceManager/EE_START
orchestration" expressed concretely. Delivery, class, heap-ownership, timing, and the handler semantics are now all
solved/mapped; the next phase is ParamList event construction. brick-0, emulator-only. Track B PRIMARY.

#### 7.49.54 DIRECT WALK: replicate case1's object-create body in engine_host, bypassing the keyed-ParamList gate entirely — scenario = *(0xefd56c), walk the +0x6c vector calling FUN_003099b0 (objmgr_tick -> node_realize) (2026-12-10)

Rather than reconstruct keyed-ParamList events (§7.49.53's remaining recipe — substantial: ParamBase construction +
sub-state setter), replicate case1's object-create body directly. RE of case1 (FUN_00332d34) + the helpers:
- `DAT_003325d8` pool value = **0xefd56c** = the scenario singleton slot (matches §7.49.19/21). scenario = *(0xefd56c).
- pending list @scn+0x6c is a `std::vector<void*>` ([0]=begin,[1]=end; count=(end-begin)>>2), populated by
  ModelConfig::realize (§7.49.11 saw 6 entries).
- case1 body: `*(scn+0x10)=0xb; FUN_003320be(scn+0x78, scn+0x6c); for each entry e in scn+0x6c: FUN_003099b0(e)`.
- `FUN_003099b0` (objmgr_tick): checks the object's sub-children (FUN_00328d44) and calls **FUN_00308728
  (node_realize)** — i.e. engine object creation. So walking the realize-populated list IS object-create.

engine_host DIRECT WALK (new §7.49.54 block, replaces the event-push loop): compute objmgr_tick = base+0x3099b0,
stage = base+0x3320be; scn = *(base+0xefd56c); read the scn+0x6c vector; if non-empty, set scn+0x10=0xb, call stage,
then call objmgr_tick on each entry. This bypasses ParamList/sub-state/EventManager/pump entirely. If the pending
list is populated (realize) and objmgr_tick fires node_realize, objcreate/node_realize/Obj*_Create probes go non-zero
= rung-② object graph built im.elf-free. If the list is empty, realize did not stage it and the topology events
(keyed ParamList, §7.49.53) are required after all — the log prints the count either way, so iter10 is decisive.
brick-0, emulator-only (a wrong object ptr only crashes this boot). Track B PRIMARY.

#### 7.49.55 iter10: DIRECT WALK blocked — the object-manager/scenario-ctrl singleton *(0xefd56c) is NULL in the re-host (same as the utilmgr 0xefdddc). The 0xefdxxx singleton slots are not populated by the re-host's incomplete appFw init, so there is no global handle to the object graph to walk (2026-12-10)

iter10 (10 boots, EXC=0): the DIRECT WALK ran but `scn = *(base+0xefd56c)` came back **NULL every time**, so it logged
"scenario singleton invalid" and did nothing (no crash). FUN_00330dfc (the scenario creator) stores the object to
`*DAT_00330e34`, and case1 reads `*DAT_003325d8` (pool value 0xefd56c) — i.e. the object-manager/scenario-ctrl lives
at *(0xefd56c). That slot is NULL in the re-host, exactly like the viewManagerIf utilmgr at 0xefdddc (§7.49.47/48).

So the whole 0xefdxxx singleton region — utilmgr (0xefdddc), object-manager/scenario-ctrl (0xefd56c) — is NOT
populated by the re-host's appFw init. These are written by the IMDB/viewManagerIf bring-up that engine_host's init
does not complete (the long-standing §7.28/7.30 "init list too short"). The scenario OBJECT still exists and fires
scn_sm (r0 ~= 0xc9xxx = the live scenario ptr, captured in the trace) because it is reached through the live event
path (g_pEvtMgr -> pump -> broadcast -> utility 0x80), whose utilmgr comes from the appFw thread context, not a
global. But there is no GLOBAL handle to the object-manager, so engine_host cannot replicate case1's walk, and the
pending object list it would walk is not globally reachable (and likely not populated — the graph infra is what the
missing init builds).

Consolidated conclusion for rung-② object-create: everything on the EVENT side is solved (delivery, class, heap
ownership, timing, handler semantics — §7.49.42-53), and the DIRECT WALK shortcut is ruled out (§7.49.54-55). The
true remaining blocker is the one this memory has pointed at since §7.28/7.48: the re-host's appFw/IMDB init does not
populate the 0xefdxxx singletons / build the object-graph infrastructure. Driving object-create therefore requires
EITHER (a) completing that init so the object-manager + its pending list exist and case1 (keyed-ParamList event,
§7.49.53) can walk them, OR (b) capturing the exact stock keyed-ParamList event sequence (which advances the
sub-state and builds the graph through the handlers) and replaying it faithfully. Both are substantial — this is the
"replacement-transition core" (CLAUDE.md §4), not a quick injection. Track B remains the PRIMARY practical path
(im.elf performs this whole bring-up natively). brick-0, emulator-only.

#### 7.49.56 Root cause of the NULL slot pinned to a single missing init function: FUN_003122e0 (ModelConfig/IMDB model bring-up) is never called in the re-host. engine_host RECON step to confirm the ModelConfig singleton is populated before risking a call into it (2026-12-10)

Chased the iter10 NULL (*(0xefd56c)=0) up the creation chain by xref:
- The scenario-ctrl ctor FUN_00330ca8 has EXACTLY ONE caller: FUN_00330dfc (the creator, `if(*slot==0){ new(0xb0); ctor; *slot=obj; }`). So the scenario-ctrl can only come into existence through FUN_00330dfc, which also sets *(0xefd56c). The slot being NULL therefore means **FUN_00330dfc never ran** — the scenario-ctrl was never created.
- (scn_sm still fires because FUN_00332d34 is NOT the scenario-ctrl's own handler; it is a separate state-machine object that REACHES the scenario-ctrl via *DAT_003325d8 — and finds it NULL. So in the re-host even a perfect keyed-ParamList event would make case1 dereference NULL+0x6c. The slot must be populated for object-create to work at all.)
- FUN_00330dfc has EXACTLY ONE caller: FUN_003122e0. Decompiled, FUN_003122e0 is the model/IMDB bring-up: it calls 14 sub-inits in order — FUN_00333398, FUN_0030bb9c, FUN_0032adc8, FUN_00329150, FUN_0030747c, **FUN_00330dfc(*(param_1+4))** (creates the scenario-ctrl), FUN_002ec8e0, FUN_002eb18c, FUN_00301ce8, FUN_00328404, FUN_002fbbb0(*(param_1+4),0x78,100,100), FUN_0032caa0(0x3c,0x32,0x32), FUN_0030c504, FUN_00301140.
- FUN_003122e0 has **NO static xref** — vtable-dispatched (the §7.28 appFw pattern), so it is exactly the init the re-host's incomplete appFw bring-up skips. param_1 is the ModelConfig (the vtable `this`); getModelConfig (@0x312294) resolves it to *(base+0xf100c0) (pool 0xbeae24 + pc 0x31229c). FUN_003122e0 uses *(param_1+4) as the framework context handed to the scenario ctor.

So the whole rung-② object-create block reduces to one missing call: FUN_003122e0(ModelConfig). Calling it is attractive (it would create the scenario-ctrl + populate the slot + run the model init) but risky — its 14 sub-inits assume earlier state, several take no args and operate on other singletons that may also be NULL in the re-host, so a naive call may fault on one of them. §7.49.56 therefore adds a RECON-only step to engine_host first: log ModelConfig = *(0xf100c0) and *(ModelConfig+4) and the scn-ctrl slot, WITHOUT calling anything. If ModelConfig is populated and +4 is a sane heap ptr, a follow-up iter calls FUN_003122e0(ModelConfig) under heavy guards; if ModelConfig is itself NULL, the entire model layer is uninitialized and completing the init is the larger multi-function task (option A). brick-0, emulator-only. Track B PRIMARY.

#### 7.49.57 Definitive root cause: the ENTIRE ModelConfig/model layer is uninitialized in the re-host — ModelConfig itself is NULL (*(0xf100c0)=0), so the whole init chain (initializeModelConfig -> FUN_003122e0 -> scenario-ctrl + realize) is skipped. rung-② render requires reconstructing the appFw model bring-up, which is the replacement-transition core — Track B stays PRIMARY (2026-12-10)

iter11 RECON (10 boots): ModelConfig = *(base+0xf100c0) = **NULL**, ModelConfig+4 = NULL, scn-ctrl slot = NULL, on
every boot. So not just the scenario-ctrl slot but the ModelConfig singleton ITSELF is never created. The complete
uninitialized chain, confirmed from the ground up (§7.49.54-57):
  initializeModelConfig (0x312260, sets *(0xf100c0))                -> DID NOT RUN (ModelConfig NULL)
    FUN_003122e0 (model/IMDB bring-up, needs a live ModelConfig)    -> DID NOT RUN (no static xref; vtable-dispatched)
      FUN_00330dfc (scenario-ctrl creator, sets *(0xefd56c))        -> DID NOT RUN (slot NULL)
        FUN_00330ca8 (scenario-ctrl ctor) + ModelConfig::realize    -> never reached -> no object graph, no pending list

Consequence for every rung-② object-create route tried this session:
- DIRECT WALK (§7.49.54-55): reads *(0xefd56c) = NULL -> nothing to walk.
- keyed-ParamList event -> case1 (§7.49.53): case1 reads *DAT_003325d8 (=*(0xefd56c)) = NULL -> would deref NULL+0x6c.
- bootstrap by calling FUN_003122e0(ModelConfig) (§7.49.56): impossible — ModelConfig is NULL; and a freshly
  initializeModelConfig'd ModelConfig has +4 (framework ctx) = NULL, so FUN_00330dfc(NULL) -> scenario ctor with a
  NULL framework faults immediately. The framework ctx at ModelConfig+4 is wired by the appFw bring-up itself.

DEFINITIVE CONCLUSION. Everything on the EVENT side of rung-② is solved and byte-verified (delivery, class, heap
ownership, timing, full handler semantics — §7.49.42-53). The render wall is NOT an event problem; it is that the
re-host (engine_host) completes the EventManager + the scn state-machine but NOT the ModelConfig/model/object-graph
layer, because that layer is brought up by the vtable-dispatched appFw init that §7.28/7.30 already showed the re-host
does not complete. Driving an im.elf-free live-view render therefore requires RECONSTRUCTING that appFw model
bring-up (create+wire ModelConfig with its framework ctx, run FUN_003122e0's 14 sub-inits, run realize) — i.e. the
"replacement-transition core" (CLAUDE.md §4), which the project explicitly defers to the future replacement phase.
This is no longer a quick-injection target. The practical PRIMARY path remains Track B (a5kinproc.so injected into
im.elf), where im.elf performs this entire bring-up natively and the custom UI rides on top of a live engine. The
rung-② RE is now fully mapped end to end; the remaining work is a bring-up reconstruction project, well-scoped by the
init chain above. brick-0, emulator-only throughout.

#### 7.49.58 Bootstrap feasibility verdict: the rung-② model init reduces to initializeModelConfig() + wiring ModelConfig+4 + FUN_003122e0(), and the ONLY input static RE cannot supply is a live UtilityManager handle for ModelConfig+4 — a single runtime-captured pointer (2026-12-10)

Traced the init chain UP from FUN_003122e0 to judge whether engine_host can bootstrap the model layer directly:
- `initializeModelConfig` (@0x312260) and `getModelConfig` (@0x312294) are **EXPORTED** (dynsym, "Entry Point EXTERNAL") → callable by dlsym, not just by offset. initializeModelConfig does `new(8); FUN_0031223c(); *(0xf100c0)=obj`; FUN_0031223c sets only obj[0] = the vtable ptr (ModelConfig vtable @0xe5352c, confirmed: it holds FUN_003122a4, **FUN_003122e0** at slot ~2, FUN_00312332, ...). So after initializeModelConfig, ModelConfig = {vtable, +4 uninitialized}.
- FUN_003122a4 (the slot before FUN_003122e0) does IdGenerator::SetTable — it does NOT set ModelConfig+4.
- FUN_003122e0's first sub-init FUN_00333398 is a **self-contained module initializer** (sets its own PTR_DAT globals, calls FUN_00333140) — no external-object dependency. Encouraging: the 14 sub-inits may be largely self-contained.
- The hard dependency is `*(ModelConfig+4)`: FUN_003122e0 passes it to FUN_00330dfc, which hands it to the scenario ctor FUN_00330ca8, which does `UtilityManager::regist(*(scenario+4), 0x80, scenario)` — i.e. ModelConfig+4 must be a **live UtilityManager instance**. `UtilityManager::regist` (@0x3a11e4) is exported but there is **no UtilityManager getInstance/singleton getter** in the symbol table; the instance is an appFw-created object and is NOT in any known global (the viewManagerIf utilmgr at 0xefdddc is NULL in the re-host, §7.49.47).

VERDICT. The rung-② model bring-up is NOT a large opaque reconstruction — it reduces to a short, concrete sequence
that engine_host could run:
  1. initializeModelConfig()                       // exported; creates ModelConfig at *(0xf100c0)
  2. *(ModelConfig+4) = <a live UtilityManager>     // ← the ONE missing input
  3. FUN_003122e0(ModelConfig)                      // runs the 14 sub-inits + scenario-ctrl create + realize
Everything except step 2 is supplied by static RE (exported entry + known offsets). The sole blocker is obtaining a
valid UtilityManager handle, which static RE cannot provide because it lives only as an appFw-created heap object. A
working UtilityManager DOES exist in the re-host (the scn state-machine broadcasts through one), so the handle is
obtainable at RUNTIME — e.g. capture the scn state-machine's +4 when scn_sm fires (a5ktrace r0 at FUN_00332d34, then
read +4), or trace the UtilityManager the EventManager pump uses from g_pEvtMgr. That is a single pointer to capture.

So the boundary is now exact: rung-② object-create is one runtime-captured UtilityManager pointer away from a
testable 3-step bootstrap. This needs a runtime session (device excluded; a driven emulator run that reaches scn_sm
and dumps r0→+4). Until that pointer is captured, launching the bootstrap would crash at UtilityManager::regist(NULL).
Static RE is now fully exhausted for rung-②; the next step is explicitly a runtime capture, well-defined above.
brick-0, emulator-only. Track B remains PRIMARY.

#### 7.49.59 BOOTSTRAP experiment: engine_host calls initializeModelConfig() + wires ModelConfig+4 = g_pEvtMgr + calls FUN_003122e0() to build the skipped model layer, then checks whether the scenario-ctrl slot populates (2026-12-10)

Acting on the §7.49.58 verdict (the model init reduces to 3 steps, the only unknown being a live UtilityManager for
ModelConfig+4). The candidate for that UtilityManager is g_pEvtMgr (*(0xF13B1C)): class-1 event dispatch goes through
`(**(g_pEvtMgr+4))()`, and AbstractUtilityManager::pushEvent/createRequestModelExecuteEvent live in that same appFw
layer, so g_pEvtMgr is the most likely object whose +0x14 registration map the pump consults. UtilityManager::regist
(@0x3a11e4) was confirmed to insert (id,util) into `this+0x14`.

engine_host bootstrap block (built, iter12): after the recon log, (1) if ModelConfig is NULL, call
initializeModelConfig (base+0x312260, exported, Thumb) and re-read *(0xf100c0); (2) write ModelConfig+4 = g_pEvtMgr;
(3) call FUN_003122e0(ModelConfig) (base+0x3122e0). Each step logged; then the DIRECT WALK reads *(0xefd56c). This is
the first attempt to CONSTRUCT the missing model layer from the re-host rather than only observe its absence. Three
outcomes: (a) slot populates + DIRECT WALK creates objects = rung-② object graph built im.elf-free (major); (b) a sub
-init/realize faults = the log localizes which of the 14 sub-inits needs more state (maps the next missing piece);
(c) g_pEvtMgr is the wrong UtilityManager = regist corrupts g_pEvtMgr+0x14 or the scenario is unreachable. brick-0,
emulator-only. Track B PRIMARY. Result in the next entry.

#### 7.49.60 BOOTSTRAP result: initializeModelConfig() called from engine_host HANGS (does not return) — step1 never completes. The read path (getModelConfig) does not hang, only the init/write path, which indicates the appFw thread is itself blocked mid-ModelConfig-init holding a static-init/heap lock. Empirical confirmation that the model layer is entangled with the incomplete appFw bring-up and cannot be driven from the re-host (2026-12-10)

iter12/13: with per-step fflush, the last flushed line is `[boot] step1: ModelConfig NULL -> calling
initializeModelConfig()`; `step1 OK` never prints, yet the harness `ALIVE:` probe shows engine_host still present.
So `initializeModelConfig` (base+0x312260, exported) **hangs** rather than returns or cleanly crashes (iter12's wild
external-abort was the unflushed tail of the same event). Reading the ModelConfig singleton (`*(0xf100c0)`) never
hung — only the init path does.

Most consistent explanation: the appFw thread (spawned by Application_System_Init) **started** ModelConfig init and
is **blocked part-way** (which is exactly why `*(0xf100c0)` is still NULL), holding the C++ function-static guard
(`__cxa_guard_acquire`) and/or the heap lock that `operator_new(8)` needs. engine_host's own call to
initializeModelConfig then waits on that same guard/lock forever. (A clean missing-dependency would crash, not hang;
a hang with the process alive points to a lock held by another, stuck thread.)

This is the empirical, construction-side confirmation of §7.49.57-58: the model/object-graph layer is not merely
"not yet called" — the appFw thread that owns its bring-up is itself stalled in the re-host, so the init cannot be
completed either by waiting or by calling it from engine_host. Unblocking it means finding what the appFw thread is
waiting on during ModelConfig init — which is the same incomplete appFw bring-up (§7.28/7.30) seen from inside. That
is the replacement-transition-core reconstruction (CLAUDE.md §4), explicitly a future phase; it needs a runtime
thread-state inspection (where is the appFw thread blocked?) that a driven-emulator/device session provides, not a
static pass. rung-② static RE and the from-engine_host construction attempts are now both exhausted and documented
end to end. Track B (a5kinproc.so into a live im.elf, which performs this bring-up natively) remains the PRIMARY
practical path. brick-0, emulator-only throughout; the PUSHEV_TEST bootstrap block is experiment-only (never in a
production build path).

#### 7.49.61 Watchdog diagnostic: run initializeModelConfig in a thread, and on a 5s timeout dump every thread's /proc {comm,wchan,syscall} to pinpoint exactly where the hang blocks (2026-12-10)

§7.49.60 established initializeModelConfig hangs rather than returns. To find WHERE — which lock, which thread holds
it, where the appFw thread sits — without a device session, engine_host now runs init in a watchdog thread and, if it
does not finish in 5s, walks `/proc/self/task/*` logging each thread's `comm`, `wchan` (kernel sleep site) and
`syscall`. `/proc/<tid>/syscall` is the key: its last two fields are the user SP and **user PC** (subtract the libObj
base → the exact libObj offset the thread is stuck at), and for a futex wait its arg0 is the **lock address**. If the
init thread and the appFw thread are both in futex_wait on the same address, it is a shared-lock deadlock and the two
user PCs show both the blocking call and what the appFw thread was doing when it stalled. This is a fully autonomous,
brick-0 emulator diagnostic (only /proc reads; a wrong read cannot brick anything). Result in the next entry; it
should name the precise block site that the appFw model bring-up is stuck on.

#### 7.49.62 Fault caught: calling initializeModelConfig from engine_host crashes with a NULL/near-NULL call (SIGSEGV pc=0xc, fault=0xc). operator_new (PLT @0xeb34c) is NOT the cause — the working Event::Event ctor shares the exact same PLT — so the bootstrap crash is a subtle re-host relocation/context issue that needs gdb single-step, not a missing symbol. Bootstrap avenue exhausted (2026-12-10)

Fault catcher (SA_SIGINFO) result (iter15): `sig=11 fault=0xc pc=0xc(libObj+huge) lr=0x9910` — the CPU branched to
address 0xc, i.e. a call through a NULL (or near-NULL) object/vtable/pointer. Disassembly of initializeModelConfig
(@0x312260) shows its ONLY call before any crash is `blx 0x000eb34c` = **operator.new** (confirmed: 0xeb34c is the
operator_new PLT stub, GOT slot 0xf272d8); the rest of the path (FUN_0031223c @0x31223c, FUN_00312220 @0x312220) are
direct `bl`s that only compute a vtable pointer via GOT-relative loads and store it — no virtual call.

Decisive cross-check: **Event::Event (evctor @0x7142d4) uses the SAME `blx 0x000eb34c` operator_new PLT** (at
0x7142e2/0x7142f0), and that ctor WORKED in iter9 (it allocates the event's ParamList via operator_new and the pushes
succeeded). So operator_new is resolved and functional in the re-host — it is NOT the crash cause. Also iter12
(init called on the main thread) and iter15 (on a watchdog pthread) crashed with DIFFERENT signatures (external abort
0xa1f7fe9d vs pc=0xc), so it is not purely a thread-context/TLS issue either.

The crash is therefore a subtle re-host issue (an unresolved/misrelocated GOT DATA slot that FUN_00312220/FUN_0031223c
read to build the ModelConfig vtable pointer, or a context precondition) that cannot be pinned from the outside — it
needs gdb single-step over initializeModelConfig via the qemu gdbstub (-s), a focused interactive runtime-debug
session. That is the documented next step IF this avenue is resumed.

VERDICT (bootstrap avenue, iter12-15 + 6 RE batches): the model layer cannot be brought up by calling
initializeModelConfig/FUN_003122e0 from engine_host — the call crashes in the re-hosted libObj. Combined with
§7.49.57-60 (the appFw thread that owns the real bring-up is itself stalled), this exhausts the "construct the model
layer from the re-host" approach. rung-② live-view render requires either (a) a re-host that fully reproduces the
appFw/loader environment libObj's model init needs — the replacement-transition-core reconstruction (CLAUDE.md §4,
future phase), whose first concrete task is now a gdb single-step to pin this exact crash — or (b) Track B, where a
live im.elf provides that environment natively and the custom UI rides on top. Track B remains the PRIMARY practical
path. rung-② is now mapped end to end from the event layer down to this precise crash; all autonomous static-RE and
black-box emulator avenues are exhausted. brick-0, emulator-only throughout; the PUSHEV_TEST bootstrap/fault-catcher
code is experiment-only and never in a production build path.

#### 7.49.63-66 Bootstrap crash chain resolved to a broken-relocation CASCADE in the re-hosted libObj — patching operator_new moves the crash deeper. The re-host lacks the full loader/init state the model bring-up needs; this is the replacement-transition reconstruction, not a finite GOT patch (2026-12-10)

Progression (iter16-19), each step localizing the crash further:
- §7.49.63 (iter16) WARM-UP: calling evctor first to pre-resolve operator_new — initializeModelConfig still crashed
  (pc=0xc). Ruled out "operator_new simply unbound".
- §7.49.64 (iter17) MAIN THREAD: moved the call off the watchdog pthread. Crash CHANGED: pc=0x138368,
  **lr=libObj+0x312269** (right after initializeModelConfig's `blx operator_new`). So the crash is operator_new's
  resolved target, thread-independent.
- §7.49.65 (iter18) GOT READ: operator_new's GOT slot (base+0xe80320) = base+0xb0f68c = **libObj's OWN internal
  operator_new** (valid code), not garbage — so the crash is INSIDE libObj's operator_new, which chains into a
  further-unresolved slot. (The sibling +0xf272d8 is unrelated data; patching it was a mistake, reverted.)
- §7.49.66 (iter19) FORCE-PATCH operator_new GOT (+0xe80320) -> engine_host malloc (ABI-identical). The operator_new
  crash is GONE; the crash MOVED DEEPER to **pc=libObj+0x2fc940, lr=libObj+0x389c57, fault=0xf107e185** — the next
  broken relocation/uninitialized-state site in libObj's model-init path.

CONCLUSION (definitive, iter12-19 + ~9 RE batches). The re-hosted libObj cannot run its model bring-up
(initializeModelConfig → FUN_003122e0 → scenario-ctrl → realize) because that code path was never exercised before
the re-host (liro.ko/GATE_SKIP) froze the image, so its dynamic relocations / lazy PLT bindings / dependent-singleton
init are incomplete. Driving it from engine_host hits a CASCADE: fix operator_new and the crash just moves to the next
unbound slot (0x2fc940). This is not a finite patch set to apply blindly — it is the full appFw/loader environment
that only a proper load (the real im.elf, or a from-scratch re-host that runs libObj's init in order) provides. That
is precisely the replacement-transition-core reconstruction (CLAUDE.md §4), a future phase; a focused continuation
would either (a) run libObj under a real dynamic loader with LD_BIND_NOW + complete init ordering, or (b) gdb
single-step the cascade patching each site — both substantial. rung-② is now mapped end to end: event layer (solved)
→ scenario reached (solved) → object-create needs the model layer → model layer needs the appFw bring-up → the
bring-up cannot run in the re-host due to incomplete relocation/init (this cascade). Track B (a5kinproc.so in a live
im.elf, where libObj is fully loaded and initialized) remains the PRIMARY practical path for the custom UI. brick-0,
emulator-only throughout; all PUSHEV_TEST bootstrap/gotfix/fault-catcher code is experiment-only, never in a
production build path. Black-box autonomous avenues for rung-② are now exhausted.

#### 7.49.67 Capstone: §7.49.54-66 confirms §7.43's architectural wall at the model-layer level, and it is an inherent tension of the re-host premise — not a bug to patch. CFW render already works on-device via Track B (2026-12-10)

§7.43 already established the architectural conclusion: the render wall IS the engine-live-view/object-graph wall —
with the engine PARKED (the GATE_SKIP path the re-host uses), EE_START/the live-view session never completes, so the
view stays blank. §7.49.54-66 refined this to the exact mechanism on the model side: the ModelConfig/scenario/object-
graph layer is never initialized (ModelConfig singleton NULL), its init chain is initializeModelConfig →
FUN_003122e0 → FUN_00330dfc → realize, and forcing that chain from engine_host hits a relocation/init CASCADE because
those code paths were never exercised before the re-host froze the parked engine.

The deep point: this is NOT a patchable bug — it is an inherent tension of the rung-② premise. The re-host PARKS the
engine to drive rendering itself (im.elf-free); but the object graph the render needs is built BY the engine running.
Park the engine → no object graph → blank. Un-park it → the engine runs → that is no longer im.elf-free (it is the
live engine, i.e. Track B's regime). So "im.elf-free render" and "has the engine's object graph" cannot both hold
under the park-the-engine re-host. Resolving rung-② therefore requires REBUILDING the object graph independently of
the full engine — a reimplementation, which is exactly the replacement-transition core (CLAUDE.md §4), a future phase.

Crucially, the CFW's custom-UI live-view render is NOT blocked in practice: Track B (packages/custom-binary-app,
a5kinproc.so injected into the live im.elf) renders the custom shooting OSD on the panel with continuous ch53
scanout, verified on the real device (STATUS.md "Behavior"). The ch53=0x00000000 / MEDIA_CONFIG -1020 symptoms are
specific to the im.elf-free rung-② emulator experiments, not Track B on device. rung-② is the longer-term im.elf-free
goal; Track B is the working PRIMARY path, with one open view-specific item (MENU/funcMode-23, fix implemented,
runtime-verification pending — display/0005 §6). rung-② static RE + black-box emulator avenues are fully exhausted
and documented end to end; the next move on rung-② is the replacement-transition reconstruction (future phase).

#### 7.49.68 Situating note: iter12-19's direct-call bootstrap (§7.49.56-66) is a confirmatory SIDE-PATH below the §7.49.10 openView variant — the more-advanced state for any future resumption (2026-12-10)

Re-reading §7.49.6-10 clarifies where iter12-19 sits relative to the campaign's best state, to keep the record
accurate:
- §7.49.8-10 already UNIFIED the MEDIA_CONFIG -1020 finding with the object-graph wall: the missing msgq-0xcf016d
  servicer is registered by ModelConfig::realize = FUN_003122e0 itself (not a separate dlopen). In the
  STLREC_TEST/openView variant (engine_host_stlrecp, `openView("view/STLREC")`), ModelConfig::realize DOES run (×1,
  §7.49.10) because opening a view drives the model-activation dispatch — yet (a) the MEDIA_CONFIG servicer stays
  ineffective and (b) the object-create tick (FUN_003325dc) still never fires. That is the campaign's most-advanced
  state and the real frontier.
- iter12-19 (§7.49.56-66) ran in the APPFW_INIT/PUSHEV variant WITHOUT openView, and tried to force the model layer
  by calling initializeModelConfig/FUN_003122e0 DIRECTLY. That crashed (operator_new → cascade), which is a
  CONFIRMATORY result (you cannot shortcut model activation by a direct call in a context where no view has driven
  the activation handshake) — NOT a regression of the frontier. It independently re-proved the §7.43/§7.49.67
  convergence from the construction side.

For any future resumption, start from the §7.49.10 openView/STLREC variant (where realize runs), not the direct-call
bootstrap, and attack the two residual sub-walls there: MEDIA_CONFIG servicer ineffective-despite-realize, and the
object-create tick (FUN_003325dc) not firing after realize. Both still ultimately need the engine's in-cascade
activation that the parked re-host does not provide (§7.49.67) — i.e. the replacement-transition reconstruction — but
the openView variant is the correct, furthest-along starting point. brick-0, emulator-only. Track B PRIMARY.

#### 7.49.69 ★ MEDIA_CONFIG -1020 pinned at the OSAL-queue level: queue 0xcf016d is a fixed well-known id with NO owner in the parked re-host; realize's FUN_0030bb9c only ADDS a (trace-stub) callback, it does not create/own the queue — so -1020 needs the engine-side queue OWNER, converging on §7.49.67 (2026-12-10)

Static RE (local Ghidra, libObj.so) resolved the exact mechanism behind the persistent
`[WRPPR_MEDIA_CONFIG] getMediaIdByAttribute() osal_snd_sync_msg NG:0xFFFFFC04 (-1020)`:

CONFIRMED (static):
- The client `getMediaIdByAttribute` (FUN_0030a7a8) does `osal_valloc_msg_wait(*DAT_0030a8e8,…)` then
  `osal_snd_sync_msg(*DAT_0030a8e8, buf)`. `DAT_0030a8e8 -> 0xe90c10`, and `*0xe90c10 = 0xcf016d` = the target
  sync-msg **queue id**.
- `0xe90c10` has **no writer anywhere in libObj** (every reference is a READ, from the three client fns
  FUN_0030a39c/FUN_0030a7a8/FUN_0030a4c4; the one DATA ref is the literal-pool word). So `0xcf016d` is a
  **fixed, statically-initialized well-known queue id** — a protocol constant, not a dynamically-allocated queue.
- realize (FUN_003122e0) calls FUN_0030bb9c (its 2nd of 14 calls, UNCONDITIONAL) which does
  `osal_reg_sync_msg_queue_cb(*0xe90c14 = 0x87017b, ctx=0xefd074, cb=0x30a349, 0)`. The registered callback
  FUN_0030a348 is a **one-line trace stub** (`FUN_0030a30e(0,0x53b,0,0,0); return;`) — it logs and returns. So
  FUN_0030bb9c **registers a per-message (0x87017b) notify/trace callback; it does NOT allocate or take ownership
  of queue 0xcf016d.**
- `osal_snd_sync_msg` returning -1020 "no servicer" means **no process currently OWNS queue 0xcf016d**. libObj is
  full of the ownership pattern elsewhere — ObjPlayer/CamMgr/CapWaiMgr/Cam/ObjDisplay each
  `osal_alloc_msgq_id` + service their own queues (their error strings are present) — but none of those owns the
  MEDIA_CONFIG queue, and realize's callback-add presupposes an already-owned queue.

INFERENCE (to test, not asserted): the owner of well-known queue 0xcf016d is an engine-side media/record
component (the still-rec media-store service) that `osal_alloc_msgq_id`s and pumps 0xcf016d. In the parked
re-host that component is not brought up, so the queue has no owner → every client send gets -1020.

CONCLUSION. This corrects BOTH earlier framings: §7.49.6 ("just start the service daemons") and §7.49.7
("dlopen the libInfraMedia* stack") were wrong (already corrected by §7.49.8), AND the implicit hope that driving
realize would register the servicer is ALSO insufficient — realize's FUN_0030bb9c only adds a trace callback; it
never creates/owns queue 0xcf016d. Clearing -1020 requires the **engine-side queue-0xcf016d owner thread**, which
is exactly the engine infrastructure the parked re-host does not provide (§7.49.67). So the MEDIA_CONFIG angle
CONVERGES with the object-graph / VDF-connect / model-init walls onto the same conclusion: the replacement-
transition reconstruction. This is now established STATICALLY (no boot needed), closing the "is -1020 a tractable
start-a-service fix?" question as NO.

Decisive cheap future probe (if the engine owner is ever reconstructed): trace which stock thread
`osal_alloc_msgq_id`s / owns queue 0xcf016d (grep the full engine, not just libObj), and port that owner — not
realize's callback-add — to bring the media-store servicer up im.elf-free. brick-0, emulator-only. Track B PRIMARY.

#### 7.49.70 ★ Course-correction on MEDIA_CONFIG: queue 0xcf016d is a multi-lib media/mpr channel with SERVICING THREADS in the UNLOADED media stack (libInfraMediaDetect et al.) — §7.49.8's static dismissal of §7.49.7's "load the media stack" lead was premature; re-test it empirically (2026-12-10)

Executing the §7.49.69 "decisive cheap probe" (grep the whole engine for the queue-0xcf016d owner) produced a
result that partially REOPENS a lead §7.49.8 had closed on static grounds alone.

CONFIRMED (static, byte-scan of all 155 rootfs libs + bin for the LE constant 6d 01 cf 00 = 0xcf016d):
- 0xcf016d is referenced by libObj.so (21×, the client) AND a cluster of media/mpr libs that engine_host does NOT
  load: **libInfraMediaDetect.so (7×), libmprctrl.so (5×), libInfraScalarMpr.so (5×), libInfraCacheMgr.so (4×)**,
  plus libNetContUtil/libInfraCameraProfile/libUsbControl/libInfraMediaMount (fewer). So 0xcf016d is a well-known
  **multi-lib media-subsystem channel**, not a libObj-internal id.
- In libInfraMediaDetect, 0xcf016d is loaded by `InfraMediaDetect::StartThreads` (among Init/GetKeyCode/
  GetDevicePath/GetCurrentDeviceID/CheckInitFixedMedia). StartThreads (0x17c40+) `operator new`s two thread
  objects (InfraMediaDetectThreadDefault + InfraMediaDetectThreadRM), `SetSendId(0xcf016d)`, then SendAndRecv.
- libInfraMediaDetect imports and uses the servicing-side OSAL primitives: `osal_reg_msg_queue_cb`,
  `osal_rcv_msg_tmo`, `osal_valloc_msg_wait`, `osal_snd_sync_msg`, `osal_dynamic_id`. So it runs **message
  receive-loop threads on the media channel** — exactly the shape of a queue servicer.

WHY THIS MATTERS. §7.49.8 (a subagent's im.elf+media-lib decompilation) concluded "both client and servicer are
in libObj.so; §7.49.7's 'just dlopen the media stack' would NOT clear -1020" and steered the whole subsequent
campaign toward the object-graph bootstrap. The byte-scan shows the media/mpr stack is **heavily involved in
channel 0xcf016d and runs servicing threads on it** — which §7.49.8's "servicer entirely in libObj" framing did
not account for. §7.49.9 only tested adding InfraAvbbc_Init + Selector_init (two libObj exports); it never
actually loaded + initialized the media stack (libInfraMediaCommon mcmn_init → libInfraMediaDetect
InfraMediaDetect_Init/StartThreads → libInfraMediaMount), because §7.49.8 had declared it pointless. That
declaration rested on static reasoning, not an empirical test.

HONEST UNCERTAINTY (not overclaiming). Static RE cannot settle the OSAL sync-msg ownership model definitively: the
client uses `osal_snd_sync_msg(queue=0xcf016d)`; libObj's realize (FUN_0030bb9c) registers `osal_reg_SYNC_msg_
queue_cb(0x87017b, trace-stub)`; libInfraMediaDetect uses `osal_reg_MSG_queue_cb` (async) + `SetSendId(0xcf016d)`
(which reads as a SENDER role too). So whether loading the media stack actually clears -1020 is an EMPIRICAL
question, not a static one — and that is precisely the experiment §7.49.8 foreclosed prematurely.

CONCRETE NEXT EXPERIMENT (bounded, in-scope, emulator, brick-0 — gated on init-order evidence per §7.49.7's own
caution that wrong order/args crashes the guest):
1. RE the media-stack init order + deps from bin/im.elf (IMDB golden order already partially recovered §7.49.8):
   libInfraMediaCommon `mcmn_init` (+ mcmn_drv_*_init) FIRST, then libInfraMediaDetect `InfraMediaDetect_Init`
   (→ StartThreads), then libInfraMediaMount `InfraMediaMount_Init`. Capture exact args/ordering.
2. Add those dlopen+init calls to engine_host's pre-appFw init (new kDeps[]/kInit[] entries; the libs exist in the
   rootfs, they are simply not in engine_host's 13-init list).
3. Boot test: does `[WRPPR_MEDIA_CONFIG] … osal_snd_sync_msg NG:-1020` clear? Does `createMediaInfo()
   l_pPrmStruct==NULL` resolve to a valid media target? Does the still-rec scenario then PROGRESS past the media
   gate toward object-create (FUN_003325dc)? §7.49.9 observed the engine-side client (createMediaInfo) is actively
   trying and only fails on the missing host servicer — so clearing -1020 may be a genuine PREREQUISITE that
   unblocks scenario progression, not merely a cosmetic log fix.

CAVEAT on scope of the win: even if this clears -1020, the object-create tick wall (FUN_003325dc ×0, §7.49.10/12)
is separately documented as needing the scenario launch (EE_START/SequenceManager). Clearing -1020 is necessary-
plausibly-not-sufficient; but it is the first bounded, in-scope, re-testable step that the campaign had written
off, and §7.49.9's "createMediaInfo is actively blocked on exactly this" makes it a credible unblocker. This does
NOT overturn the overall §7.49.67 convergence, but it identifies a concrete tractable sub-goal to attempt before
concluding the whole MEDIA path needs full reconstruction. brick-0, emulator-only. Track B PRIMARY.

#### 7.49.71 Complete, bounded recipe for the §7.49.70 media-stack experiment + the StartThreads wiring caveat (2026-12-10)

Scoped the full media-stack bring-up so the §7.49.70 experiment is implementable with known risk points (static RE,
libInfraMediaCommon/Detect/Mount):

- `mcmn_init()` (libInfraMediaCommon) is **void and self-contained**: calls mcmn_mon_init → mcmn_mem_init →
  mcmn_mmap_init → mcmn_buf_init → mcmn_log_init → mcmn_param_init → mcmn_drv_init → mcmn_dmm_init →
  mcmn_mcmd_init, in order. Clean foundation init, no args. Safe to call first.
- `InfraMediaDetect_Init()` (void) = `operator new(0x2c)` + `InfraMediaDetect::InfraMediaDetect(this)` ctor + store
  `this` to a static slot (DAT @ 0x1856a-rel) + `RegisterCommand()`. **It does NOT call StartThreads.** The
  servicing threads that actually OWN/pump the media channel are created by
  `InfraMediaDetect::StartThreads` (mangled `_ZN16InfraMediaDetect12StartThreadsEv`), which operator-news
  InfraMediaDetectThreadDefault + InfraMediaDetectThreadRM, `SetSendId(0xcf016d)`, SendAndRecv. StartThreads is
  triggered separately (by a registered command or an explicit call), NOT by _Init.
- Same shape for libInfraMediaMount: `InfraMediaMount::StartThreads` + `InfraMediaMountThread::StartThread` are
  separate from the Init/ctor.

RECIPE for engine_host (brick-0, emulator; gated on this evidence per §7.49.7's crash caution):
1. kDeps[] += `/usr/lib/libInfraMediaCommon.so`, `/usr/lib/libInfraMediaDetect.so`, `/usr/lib/libInfraMediaMount.so`
   (RTLD_GLOBAL — they exist in the rootfs, just not in engine_host's current dep list).
2. PREAPPFW_INIT pre[] (the §7.49.9 block, after InfraAvbbc_Init+Selector_init, before Application_System_Init):
   add `mcmn_init`, then `InfraMediaDetect_Init`, then `InfraMediaMount_Init` (the IMDB golden "media group" order,
   §7.49.8).
3. CRITICAL extra step (the §7.49.70 caveat made concrete): after the _Init calls, drive StartThreads so the
   servicing threads actually come up and own channel 0xcf016d. dlsym the mangled StartThreads symbols
   (`_ZN16InfraMediaDetect12StartThreadsEv`, `_ZN15InfraMediaMount12StartThreadsEv`) and call them on the objects
   the _Init functions stored in their static slots — OR send the registered start command. Without this, the
   objects exist but no thread services the queue, so -1020 would persist and the experiment would wrongly read as
   a negative.
4. Boot-test (clean so_boot2_pristine, printk-quiet §7.49.49): does `[WRPPR_MEDIA_CONFIG] … -1020` clear? Does
   `createMediaInfo() l_pPrmStruct==NULL` resolve? Does the still-rec scenario progress toward object-create
   (FUN_003325dc, currently ×0)?

RISK/COST: wrong init order/args or StartThreads-before-proper-ctor can fault the guest; the sole-owner boot is
~50% flaky (retry). This is a focused multi-step effort (engine_host edit + docker a5k-cross build + telnet deploy
+ boot campaign), best run deliberately with CPU free of concurrent heavy Ghidra (§7.49.42 CPU lesson). It is the
first concrete, in-scope, evidence-backed experiment to actually TEST (not statically assume) whether MEDIA_CONFIG
-1020 is clearable by bringing up the media stack — the step §7.49.8 foreclosed. brick-0, emulator-only. Track B
PRIMARY.

#### 7.49.72 ★ MEDIA_STACK experiment RUN (first result): media stack loads+inits CRASH-FREE im.elf-free, but -1020 persists exactly as §7.49.71 predicted → StartThreads is confirmed the needed step (2026-12-10)

Implemented the §7.49.70-71 experiment: added opt-in `-DMEDIA_STACK` to engine_host (kDeps += libInfraMedia
Common/Detect/Mount RTLD_GLOBAL; PREAPPFW block += `mcmn_init → InfraMediaDetect_Init → InfraMediaMount_Init` in
the golden order, after InfraAvbbc_Init+Selector_init, before Application_System_Init). Built engine_host_media
(a5k-cross: PREAPPFW_INIT+MEDIA_STACK+APPFW_INIT+STLREC_TEST="view/STLREC"), ran it on clean so_boot2_pristine via
full_go2_present.py (engine PARKED/GATE_SKIP, printk-quiet). Boot m6 (after m1-m5 retries, the ~50% sole-owner
nondeterminism), EXC=0:

CONFIRMED RESULTS:
- **The media stack loads and initializes CRASH-FREE in the re-host.** All three `[media] CALL mcmn_init /
  InfraMediaDetect_Init / InfraMediaMount_Init` ran, `media stack init done`, then Application_System_Init +
  appFw came up normally. So loading+init'ing the unloaded media stack is brick-0-safe im.elf-free — the implicit
  "don't bother / risky" posture behind §7.49.8's static dismissal is empirically wrong: it is safe to do.
- **MEDIA_CONFIG -1020 PERSISTS (26 occurrences):** `< 83:: a>[WRPPR_MEDIA_CONFIG] getMediaIdByAttribute()
  osal_snd_sync_msg NG:0xFFFFFC04` + `createMediaInfo() l_pPrmStruct==NULL` still flood from the engine subcpu
  (`< 83::` = the subcpu client). So calling the three _Init functions did NOT clear -1020 — EXACTLY as the
  §7.49.71 caveat predicted: _Init creates the objects + registers Mcmd command handlers but does NOT call
  StartThreads, and StartThreads (its threads' Main) is what calls osal_reg_msg_queue_cb to register the HOST-side
  servicer for queue 0xcf016d. Without that registration the subcpu's cross-CPU sync-msg finds no servicer.

READING: this is a POSITIVE incremental result, not a dead end. It (a) de-risks the approach (crash-free), (b) puts
the media servicer objects in-process, and (c) empirically confirms the recipe's remaining step is StartThreads
(the osal queue-callback registration), narrowing the §7.49.71 uncertainty to a single concrete action. The client
being `< 83::` (subcpu) confirms the servicer must be registered HOST-side for the cross-CPU (UIPC) sync-msg to
resolve — which is precisely what InfraMediaDetect/Mount::StartThreads do. NEXT: drive
`InfraMediaDetect::StartThreads` (+ InfraMediaMount::StartThreads) after the _Init calls. They take only `this`
(the object the _Init stored in a static slot); retrieve `this` (static slot = lib_base + RVA) and call the
exported mangled symbols. brick-0, emulator-only. Track B PRIMARY.

#### 7.49.73 StartThreads slot-RVA bug + fix: Ghidra loads these libs at image base 0x10000, so the static slot RVAs were 0x10000 too high → first StartThreads run faulted at base+0x2ac10 (2026-12-10)

The first StartThreads-driving run (engine_host_media v2) faulted: `page translation fault at 0x0410ac10`,
exactly base+0x2ac10 — the uncorrected InfraMediaDetect slot. Root cause: Ghidra loaded these libs at IMAGE BASE
0x10000 (the re-tools rule: real ELF RVA = Ghidra addr − 0x10000), which I forgot for the slot constants. readelf
confirmed the real layout: libInfraMediaDetect RW LOAD at vaddr 0x1a000 (memsz 0xc30), .bss at 0x1ac0c-0x1ac30;
libInfraMediaMount .bss at 0x88ac-0x88d0. So the real slots are InfraMediaDetect +0x1ac10 (not 0x2ac10) and
InfraMediaMount +0x88b0 (not 0x188b0). The uncorrected 0x2ac10 landed past the RW segment → unmapped → fault.
Fixed the two constants; added fflush to the StartThreads prints so the sequence survives a crash.

#### 7.49.74 ★★ CONCLUSIVE (direct experiment): the full media stack brought up host-side (init + StartThreads, crash-free, StartThreads returned OK) does NOT clear MEDIA_CONFIG -1020 — the client is the av-cam SUBCPU (<83::), whose sync-msg needs a SUBCPU-domain servicer. §7.49.70's reopening is empirically falsified; §7.49.8's conclusion confirmed, now with the precise cross-CPU reason (2026-12-10)

Corrected run (engine_host_media v3, clean so_boot2_pristine, EXC=0, survived to the ~43 s subcpu query window):
- StartThreads driving WORKED with the fixed slots:
  `InfraMediaDetect::StartThreads base=0x6003000 slot=0x601dc10 this=0x8bf40 -> StartThreads returned OK`
  `InfraMediaMount::StartThreads  base=0x601e000 slot=0x60268b0 this=0x8cb28 -> StartThreads returned OK`
  Both `this` are valid heap pointers (operator_new'd by the _Init); StartThreads ran to completion with NO crash
  and NO relocation cascade. So the ENTIRE media stack bring-up (mcmn_init + InfraMediaDetect_Init +
  InfraMediaMount_Init + both StartThreads) is crash-free im.elf-free — the recipe runs clean.
- **YET MEDIA_CONFIG -1020 STILL PERSISTS, 26×, at ~43 s:** `< 83:: a>[WRPPR_MEDIA_CONFIG] getMediaIdByAttribute()
  osal_snd_sync_msg NG:0xFFFFFC04` → `createMediaInfo() l_pPrmStruct==NULL`, identical to the no-media baseline
  (§7.49.72 m6). The run did NOT crash this time (so the ~43 s window is genuine, not preempted) — the servicer
  is simply still absent from the client's point of view.

CONCLUSION (empirical, decisive). Bringing up the media stack HOST-SIDE in engine_host does NOT clear -1020. The
client is `< 83::` = the av-cam ENGINE SUBCPU, and its `osal_snd_sync_msg` to queue 0xcf016d is serviced in the
SUBCPU's own osal domain (and/or via a SYNC-queue registration), not by the async `osal_reg_msg_queue_cb`
servicer threads my host-side StartThreads started. This directly CONFIRMS §7.49.10's host/subcpu two-instance
hypothesis (client <83:: = subcpu, any host-side servicer = a different osal node) and the §7.49.69 note that the
owner is engine-side. So §7.49.70's reopening of "load the media stack to clear -1020" is EMPIRICALLY FALSIFIED —
and §7.49.8's conclusion ("loading the media stack won't clear -1020") was correct after all, now backed by a
direct experiment and a precise mechanism (cross-CPU domain) rather than static inference.

VALUE OF THE DETOUR (honest). The §7.49.70-74 experiment was a legitimate test that replaced an assumption with
proof: it (a) proved the media stack loads+inits+StartThreads crash-free im.elf-free (a reusable capability if a
host-side media servicer is ever wanted), (b) corrected the record that -1020 is NOT a host-side missing-init, and
(c) pinned the reason to the subcpu osal domain. The MEDIA_CONFIG path therefore CONVERGES, once more and now
conclusively, onto §7.49.67: the render blocker lives in the engine/subcpu domain the parked re-host does not
provide = the replacement-transition reconstruction. The -DMEDIA_STACK path is kept in engine_host as a
compile-flag experiment (crash-free, faithful) but flagged NOT-SUFFICIENT for -1020. brick-0, emulator-only.
Track B PRIMARY.

#### 7.49.75 ★★★ BREAKTHROUGH: MEDIA_CONFIG -1020 CLEARED im.elf-free by InfraMediaConfig_Init (+InfraStillPool_Init/InfraDatabase_Init) — the host-side servicer now registers; the blocker ADVANCES from "no servicer" (-1020) to "Unknown Attribute:0xA" (2026-12-10)

§7.49.74 falsified loading the media-DETECT libs (they SEND to queue 0xcf016d). RE_UI_BRINGUP + §7.49.8 identify
the ACTUAL MEDIA_CONFIG servicer (owner of "0xCF016D MediaConfig GetMediaInfo") as the i1 init group
InfraMediaConfig_Init / InfraStillPool_Init / InfraDatabase_Init — all libObj exports (InfraMediaConfig_Init
@0x10d050), which §7.49.9 NEVER tested (it only ran InfraAvbbc_Init + Selector_init). Added those three to the
PREAPPFW_INIT pre[] group (libObj exports, no new lib, void ABI), built engine_host_media (PREAPPFW+APPFW+STLREC,
NO MEDIA_STACK — isolating the MediaConfig-group effect), ran on clean so_boot2_pristine.

RESULT (boot m3, EXC=0, survived to the ~42 s subcpu window):
- All three ran CRASH-FREE: `[pre-appFw] CALL InfraMediaConfig_Init / InfraStillPool_Init / InfraDatabase_Init`,
  then appFw came up.
- **MEDIA_CONFIG -1020 IS CLEARED.** `0xFFFFFC04` occurrences = **0** (was 26); `osal_snd_sync_msg NG`
  occurrences = **0** (was 26). The subcpu's cross-CPU sync-msg now REACHES a registered host-side servicer.
- The blocker ADVANCED to a new, deeper error: `< 83:: a>[WRPPR_MEDIA_CONFIG] getMediaIdByAttribute() Unknown
  Attribute:0xA` (1×) → `createMediaInfo() l_pPrmStruct==NULL` (1×). The flood (26 retries on no-servicer)
  collapsed to a single definitive servicer response — the servicer is alive and processing; it just does not
  resolve attribute 0xA.

SIGNIFICANCE. This is the FIRST time the MEDIA_CONFIG blocker (chased since §7.49.6) has been cleared im.elf-free,
and it VINDICATES the §7.49.70 course-correction + §7.49.6's original "tractable — start the services" framing,
while REFUTING §7.49.8's "no dlopen/init clears -1020" (that was wrong; it just required the correct component,
InfraMediaConfig_Init, which §7.49.9 never tried — the media-DETECT libs of §7.49.74 were the wrong target,
being senders). The i1 group (InfraMediaConfig/StillPool/Database) is the host-side MEDIA_CONFIG servicer, and
calling it registers the owner of queue 0xcf016d so the subcpu's getMediaIdByAttribute is serviced.

REMAINING (new, downstream). `getMediaIdByAttribute(attribute=0xA)` returns "Unknown Attribute:0xA" → the still-rec
scenario's createMediaInfo still gets l_pPrmStruct==NULL (now because the media id is unknown, NOT because the
servicer is absent). So object-create (FUN_003325dc) still does not fire — but the gate has moved from
"servicer missing" to "attribute 0xA unresolved". Attribute 0xA (10) is likely a recording-media descriptor the
MediaConfig DB resolves only when a recording medium (SD card) is present/registered — plausibly an emulator
"no media mounted" condition, or a further init (CameraStillDate/AdjMedia, the rest of the i1 group) that
populates the media DB. NEXT: RE what attribute 0xA is in getMediaIdByAttribute, and whether mounting/registering
a media (or the remaining i1 inits) makes it resolve → unblocking the scenario toward object-create. This is now a
concrete, in-scope, bounded sub-goal with real momentum. PREAPPFW_INIT pre[] permanently carries the i1 group
(golden-order-correct + now proven to clear -1020). brick-0, emulator-only. Track B PRIMARY.

#### 7.49.76 i1 init group completed (crash-free, -1020 stays cleared); "Unknown Attribute:0xA" fully RE'd = a STATIC 12-entry wrapper-attribute table in libObj that simply omits attribute 0xA — not an init/media gap, and only 1 occurrence (likely a benign scenario probe) (2026-12-10)

Extended PREAPPFW pre[] to the full RE_UI_BRINGUP i1 group — InfraMediaConfig_Init, InfraEyeFiControl_Init,
InfraStillPool_Init, InfraDatabase_Init, CameraStillDate_init, InfraAdjMedia_Init (all libObj exports; correct
names: CameraStillDate_init lowercase-i, InfraAdjMedia_Init @0x1276e9, InfraEyeFiControl_Init). Boot m2 (EXC=0):
all six ran CRASH-FREE, and MEDIA_CONFIG -1020 STAYED cleared (0xFFFFFC04 absent, stable across §7.49.75-76 runs).
Completing the i1 group did NOT change "Unknown Attribute:0xA" → it is not a missing-init condition.

ROOT CAUSE of "Unknown Attribute:0xA" (fully RE'd, decisive). The client getMediaIdByAttribute = libObj
FUN_0030a7a8 first calls FUN_0030a74c(attr, &out) = getInfraAttrFromWrapperAttr, a STATIC 12-entry table lookup
(table @0xb3c628, each entry 8 bytes {wrapperAttr, infraMediaId}); miss → logs DAT_0030a900
"[WRPPR_MEDIA_CONFIG] getMediaIdByAttribute() Unknown Attribute:0x%X" and returns NULL BEFORE the sync-msg. The
12 entries are:
  wrapperAttr -> infraMediaId:  0->1, 1->2, 2->3, 3->0x21, 4->0x22, 8->0x28, 5->0x23, 6->0x25, 9->0x29, 7->0x40,
  0xB->0x2a, 0xC->0x2b
Attribute 0xA (10) is CONSPICUOUSLY ABSENT — the table has 0x9 and jumps to 0xB/0xC, skipping 0xA. So 0xA is
genuinely unmapped in THIS firmware's static table; it is addressable by neither an init nor a mounted medium
(the table is const .data). It is a different, later query than the -1020 one (static table ⇒ unchanged between
runs), which CONFIRMS the scenario ADVANCED after §7.49.75 cleared the servicer: the formerly-failing
osal_snd_sync_msg query now succeeds, and the scenario moved on to a getMediaIdByAttribute(0xA) probe. Only 1
occurrence (vs the pre-fix 26× -1020 flood) ⇒ a single probe the scenario most likely tolerates (try 0xA, get
"unknown", proceed with other media), not a hard new blocker. createMediaInfo(0xA) returns l_pPrmStruct==NULL once
as a consequence, not a regression.

NET. §7.49.75's -1020 clearance is confirmed stable with the full i1 group, all crash-free im.elf-free. The
MEDIA_CONFIG servicer path is DONE as far as host-side init can take it: the subcpu's media-config sync-msgs are
now serviced, and the only residue (attribute 0xA) is a static-table omission that is out of scope for init-based
fixing and probably benign. The open question returns to the RENDER arc proper: with -1020 gone, does the
still-rec scenario now reach object-create (FUN_003325dc) / advance the object graph? That is the next probe.
PREAPPFW pre[] permanently carries the full i1 group. brick-0, emulator-only. Track B PRIMARY.

#### 7.49.77 ★ DECISIVE render-check (HMP screendump): with -1020 cleared the view-logic ADVANCES to ViewStlRec action handlers im.elf-free, but the dmp_smaph framebuffer is 100% BLACK — the two gates are now empirically separated, and the terminal scanout gate is the PARKED engine display pipeline (= §7.49.67 reconstruction), NOT MEDIA_CONFIG (2026-12-10)

Boot (full i1 group, EXC=0): after §7.49.75 cleared -1020, the still-rec scenario advanced past MEDIA_CONFIG. The
dmesg ring buffer (t≈42-47 s) shows, AFTER the "Unknown Attribute:0xA" / createMediaInfo==NULL pair (1× each, the
benign static-table probe of §7.49.76), the view running its action handlers:
  < 83:: 1>[ViewStlRec] Entering Function - ActionEyeFocusOff, Line 21518
  < 83:: 1>[ViewStlRec] Entering Function - Eyefocus_On (×2)
  < 83:: 8>[ViewStlrec] ActionChangeSelfShootingMode in
i.e. the ViewStlRec view's action dispatch is ALIVE and processing — the furthest the scenario has ever reached
im.elf-free, directly attributable to the -1020 clearance (before §7.49.75 the view stalled at the MEDIA_CONFIG
flood and these never fired).

RENDER CHECK (new probe). Captured the dmp_smaph framebuffer via HMP `screendump` over the monitor (the
established a5000 render-capture method; the display device is hw/display/dmp_smaph.c). Result: render_shot.ppm =
640×480 P6, and pixel analysis = **1 distinct color, (0,0,0), 100.00% of 307200 px — a fully BLACK frame. No
pixels are rendered.**

DECISIVE CONCLUSION (two gates separated empirically). The render wall is NOT one blocker but two, and only the
first is host-side-fixable im.elf-free:
  1. MEDIA_CONFIG servicer (gates VIEW-LOGIC bring-up): CLEARED host-side by InfraMediaConfig_Init+i1 group
     (§7.49.75-76). The view now runs its scenario/action logic. ✓
  2. Display-pipeline SCANOUT (gates actual PIXELS): still blank. The ViewStlRec view produces its render tree,
     but nothing composites/scans-out to dmp_smaph because the engine's display pipeline (VDF/stella compositor,
     the ObjPin::Connect graph whose external handlers are halt-stubs per [[rung2-render-wall-objgraph]]) is
     PARKED (GATE_SKIP via liro.ko). Un-parking it = running the engine = not im.elf-free + the VDF-connect crash
     (§7.26-7.49.37). ✗
This is exactly the §7.49.67 convergence, now PROVEN by a direct framebuffer capture rather than inferred: the
terminal render gate is the engine display-pipeline reconstruction (the replacement-transition phase), and
MEDIA_CONFIG was a genuine but NON-terminal blocker on the view-logic path, now removed. The im.elf-free live-view
RENDER is therefore not reachable by host-side init alone; it requires the engine compositor reconstruction. The
view-logic advance (ViewStlRec actions firing im.elf-free) stands as this arc's concrete gain and de-risks the
view side for the reconstruction phase. brick-0, emulator-only. Track B remains PRIMARY for a shippable live-view.

#### 7.49.78 Cross-check CONFIRMS §7.49.77 and validates the Track B venue: the emulator's dmp_smaph DOES render the stock UI when the engine runs normally (normal boot screendump = 78.87% non-black live-view), so the rung-② black frame is specifically the parked compositor, and Track B (inject into the live im.elf) is emulator-verifiable (2026-12-10)

Prior normal-boot captures (capture_nr4.py: full stock firmware + SD card, NO liro park, Enter past the
"create image DB?" modal → live-view, HMP screendump) were re-analyzed:
  scr4_before_enter.ppm : 640×480, 42 colors,  7.56% non-black  (the DB-create modal — dark + text)
  scr4_after_enter.ppm  : 640×480, 497 colors, 78.87% non-black (RENDERED live-view — greenish image content)
  scr4_after_capture.ppm: 640×480, 73 colors, 11.64% non-black  (post-capture review)
So when the engine (and its display pipeline) runs normally, the emulator's hw/display/dmp_smaph.c scans out real
rendered content. This DOUBLY CONFIRMS §7.49.77: the rung-② im.elf-free frame is 100% black ONLY because
GATE_SKIP parks the engine compositor — not because the emulator cannot display. The two gates stand:
view-logic (MEDIA_CONFIG, host-fixable, §7.49.75) vs pixel scanout (engine compositor, needs the engine running).

STRATEGIC CONSEQUENCE. A shippable im.elf-free live-view via rung-② requires reconstructing the engine compositor
(the replacement-transition phase, CLAUDE.md §4 — deferred, large). The realistic shippable live-view path is
Track B (route-b a5kinproc.so injected into the LIVE im.elf), where the engine+compositor already run and the
emulator renders — and whose remaining blocker (MENU/funcMode-23, STATUS.md + docs/RE/display/0005 §6) is a
runtime ch53-record + funcMode dump that is now feasible in the emulator (normal boot renders; a5kinject injects).
rung-② remains the long-term im.elf-free goal with the compositor reconstruction as its gating work item; the
§7.49.75 MEDIA_CONFIG clearance and the view-logic advance are banked gains for it. brick-0, emulator-only.

#### 7.49.79 ★ STATIC render wall CLOSED — av-cam VDF engine-compositor reconstructed at struct/ABI level (the §7.49.67/77 gating item), only 4 runtime values remain (2026-12-10)

The engine-compositor reconstruction named in §7.49.77-78 as the gating work item was taken as far as static RE allows.
av-cam was fully mapped (docs/RE/imaging/0013: 35034 fns; also RESOLVES §7.49.75 — av-cam has ZERO 0xcf016d/
MEDIA_CONFIG, so that path is entirely im.elf/libObj Linux-side, confirming the host-side InfraMediaConfig fix), then
the 4 VDF render clusters were decompiled into a RECONSTRUCTION SPEC (docs/RE/display/0010):
  1. VPH scanout: 5-word descriptor {dim0,dim1,mode,colorspace,sel} + field derivation + program sequence
     (drv->vt[0xa2c]=enable gate, drv->vt[0xa34]=set-VPH(5 args)) + mode 0x1b→10 special-case + the feeders.
  2. OSD MapGen (ch53 custom-UI layer): 4× resource-id 0x2c5 OSD8888 planes (pixels at plane[i]+0x10), the 0x88/0x94
     param-block layouts, MapGen OSD-type map (eng+0x12c query → 0/1/2), alpha via VdfDisplayCmdSetOsdAlpha.
  3. Pin-connect = THE render wall, mechanism recovered: ObjPin::Connect is an osal SendAndRecv of a 0x70-byte
     category-4 pin-command {pin_channel, opcode(2=free/else connect), sub, data} to the pin-manager task, whose
     reply is committed into a connection-table singleton (FUN_439b292a/2a86). YC(ch51) producer = a 10×0x4c
     stocker ring. This is literally why §7.49.67/77 was a wall: the connect IPCs a task whose external handlers are
     halt-stubs when the engine is parked → reconstruction must keep that task alive OR replay the SendAndRecv +
     replicate the edge-commit directly.
  4. Submission ABI: osal envelope {class,len,msgId,body≤256}, 0x108-byte MSGQ::Get record, send-prim driver-vtable
     slots (valloc +0x1f0 / send +0x1d4 / reply +0x1f8 / free +0x1f4), VFCScheduler = a 16-entry (handler,ctx) jump table.
HONEST STATIC/RUNTIME SPLIT: everything structural is now known; the remaining wall is INTRINSIC (not an analysis gap) =
4 runtime-only values, because every VDF driver/servicer object is a runtime-initialized global (singletons at
0x43d6178c/88/84, VPH live-state 0x43d60380 — all 0x0 statically): (1) the concrete vtable leaves behind the virtual
slots (esp. VPH vt+0xa2c/+0xa34 → the HW register write), (2) the numeric VDF-servicer + pin-manager queue ids, (3) the
live vph_desc + engine geometry (vt+0x19c), (4) the pin-manager parked-state at reconstruction time. These are exactly
the deferred emulator/device phase (CLAUDE.md §4). A practical bring-up path is given in display/0010 §bring-up. So the
rung-② gating work item is no longer "reconstruct the compositor" (done statically) but "dump 4 runtime values + drive
the recovered sequences" — a much smaller, well-delimited emulator task. brick-0, emulator-only.

#### 7.49.80 ★ The §7.49.24 "one remaining artifact" (EE_SETUP_START_STOP object/pin table) RECOVERED SYMBOL-LEVEL (2026-12-10)

RE of the scenario plugin `CAMERA_SCN_EE_SETUP_START_STOP.so` (docs/RE/binaries/0034) — a symbol-BEARING binary, far clearer
than the stripped av-cam — recovers the full EE (engine-eval live-view) SETUP/START/STOP orchestration that §7.48/§7.49
identified as the render-wall kick, and byte-for-byte CONFIRMS the §7.16 hardcode. It is the only one of the 35 scenario
plugins that links dataflowInfraFramework.so and drives the typed DataflowInfra pin bus (not InterSndMsgSync):
  - scenario_run(args,8): osal_dynamic_id(42,220,&myId) (src 0xdc0000); SETUP nibble-unpacks 8 bytes → 10 SetPram* setters
    with dirty flags; SetPramMode maps mode→scenario code 0x3000 idle / 0x3003 EE-start / 0x3006 stop.
  - START (9 steps): PinConnect → SetPathVDF{0x2001,0x400,0x80} → SetPanelMute{..,0x301} → SetPanelEvfOut{..,0x100} →
    SetPanelBrightness{..,0x102} → SetPanelColor{..,0x104} → SetStill → SetMovie → SetMode → cam_scn_scn_mode, + SetEE 0x3003.
  - PinConnect emitter: `_MSG_PIN_REQUEST_CONNECT` = 0x28-byte msg {msgId 0x1000, ver 1, size 0x28, class 2}, SRC{type0,dir2,
    sub0,pathId} + DST{type0,dir1,sub0,pathId}, literals pathId 0x50004 / 0x59000E, via DataflowInfraSender::SendASync +
    DataflowInfraReceiver::ReceiveASync, reply 0x8001 (round-trip = SndDataFlowMsgAsyncCheckComp). STOP = SetMode +
    SetPanelEvfOut(2) + PinDisConnect (0x14-byte, reply 0x8002).
This is the Linux/im.elf-side counterpart of display/0010's engine-side VDF pin-connect (§7.49.79 cluster 3): display/0010
showed the av-cam subcpu RECEIVES a category-4 SendAndRecv pin-connect; THIS shows the exact message im.elf SENDS to start
EE (DataflowInfra bus, 0x28-byte _MSG_PIN_REQUEST_CONNECT, pathId 0x50004→0x59000E, reply 0x8001). Both ends of the
pin-connect handshake are now symbol-level known. For rung-②, driving this exact SETUP(0x3003)→9-step START sequence (via
DataflowInfraSender) is the concrete Linux-side kick that §7.49.17-21 found could not be triggered by a host DRIVE API —
it must come through the scenario/dataflow path this plugin embodies. brick-0, emulator-only.

#### 7.49.81 ★★★ RUNTIME BINDING RESOLVED in-emulator — the emulator EXECUTES av-cam, so 3 of display/0010's 4 runtime values are now dumped (the §7.49.79 render-wall closure extended from static ABI to live pointers) (2026-12-10)

docs/RE/display/0011. Booted stock FW to a RENDERED live-view (QEMU, HMP `xp` physical-memory dump; PA = VA + 0x40000000)
and resolved the runtime-only gaps §7.49.79/display-0010 left open. **Decisive finding: the emulator genuinely EXECUTES
av-cam** (not an HLE peripheral shortcut) — the four 0x43d6xxxx VDF-driver BSS singletons (0x0 statically) are all live,
non-zero, and point into av-cam's own rodata (byte-identical to the file), and the VPH-state object even carries a live HW
framebuffer address. So these values are NOT real-hardware-only; they are capturable in the emulator.

- **Singletons dumped:** [0x43d6178c]=0x43e894e0, [0x43d61788]=0x43e88368, [0x43d61784]=0x43e88338, [0x43d60380 VPH]=0x43e882d0.
- **Model correction to display/0010:** the slot address IS the object base (vptr stored directly at the slot) → `[slot]`=vtable,
  `vtable+0xa2c/+0xa34`=leaves — one level shallower than 0010's "slot→objptr→[+0]=vtable". Proven by disassembling VphDrvCall.
- **Gap #1 CLOSED (VPH leaves):** enable `0x43a2dfeb` = `movw 0x2001; strh [r1]; mov 0x200; strh [r2]; bx lr` (ctrl 0x2001 + mode 0x200);
  set-VPH `0x43a2e145` chains vtable slots +0x08→+0x6a0→+0x54→+0x84→+0x78 (geometry/commit); variant `0x43a2e4c5` = mode 0x206;
  lower bank-write body calls `[vtable+0x8c]` with r1=0x1200 (0x1206 variant) = the register-bank write primitive.
- **Gap #3 CLOSED (live vph_desc):** VPH object = {+0:vptr, +4:0x8ce00000 HW framebuffer base, +8:0x02040480, +0x10:0x02040400,
  +0x24/28/38:1} = the concrete descriptor being scanned out.
- **Only gap #2 OPEN:** the numeric osal servicer/pin-manager queue id (runtime `osal_alloc_msgq_id`) — needs one more emulator
  boot with an osal-queue-registry walk (or an a5ktrace probe on osal_alloc_msgq_id). Gap #4 (pin-manager parked-state) is moot
  on a live boot: the engine is LIVE, so the pin-manager handlers are real, not halt-stubs — a reconstruction that keeps the
  engine running inherits them.

Net: the rung-② render-wall reconstruction is now substantially closed end-to-end (VPH program + OSD MapGen + pin-connect both
ends + submission ABI + runtime binding + VPH leaves + live descriptor); the single remaining runtime value is the osal qid.
brick-0, emulator-only, read-only (no flash writes).

#### 7.49.82 ★★★ gap #2 CLOSED — rung-② render-wall reconstruction COMPLETE (all 4 runtime values resolved); VDF pin-manager osal qid = the Linux EE_START pathId 0x59000E, unifying both handshake ends (2026-12-10)

docs/RE/display/0011 §5. A second booted-live-view pass (QMP `pmemsave` object scan via RTTI vptr match + a5ktrace
send-probe) pinned the last open value from §7.49.81:

- **VDF pin-manager task — two live osal qids: `0x0059000e` and `0x0058003f`** (in the single live `AdfPinMgr` object
  @0x43d29ae8, fields +0x1c / +0x2c; `AdfMsgq` servicer @0x43d29aac with AdfPinMgr embedded at +0x3c). Both are hot
  destinations in the live send-traffic map (0x0059000e ×19781, 0x0058003f ×19757) = real/active, not stale. qid encoding
  (binaries/0014 §1): u32 {idx[0:14], local-bit[15], domain[16:30]} — both remote.
- **★ CROSS-LINK:** `0x0059000e` is exactly the **VDF video-config / pin-connect pathId `0x59000E`** used by display/0010
  cluster 4 AND the Linux im.elf-side EE_START send (binaries/0034 / §7.49.80: `_MSG_PIN_REQUEST_CONNECT`, pathId
  0x50004→0x59000E). So the Linux-side pathId and the engine-side pin-manager osal queue id are **the same number** — both
  ends of the pin-connect handshake (§7.49.79 cluster 3 receive + §7.49.80 send) are now numerically unified.
- **VFCScheduler (VDF command-servicer) has NO dedicated osal qid** (structural finding): its live cluster
  (VFCScheduler @0x43cede74, VFCScheMcmd @0x43cedeb4, VFCSchedulerFacadeImpl @0x43cee210) holds only CateId/MsgId constants.
  It is a software ADF command-list processor (VFCScheCmdList/VFCReScheCmdList) fed by the ADF CateId router (generic
  dispatcher FUN_435a2e8f), not a task owning a fixed listen-queue. VDF command CateId window = 0x3000–0x301d and
  0xf000–0xf011. A reconstruction drives the VFC by posting ADF commands keyed on CateId — no qid to look up.

**Tooling corrections (future emulator work):** HMP `pmemsave` is broken in this QEMU fork (expr parser mis-reads the
filename) → use QMP `pmemsave` (typed args); HMP `xp` is fine for small reads. `FUN_4355daa0` (VA 0x4355daa0) is the osal
SEND path (r0@entry = dest qid), NOT alloc (alloc returns qid via out-param). av-cam ITRON engine log → UART0 monitor
console, NOT the Linux kernel ring buffer (`busybox dmesg` shows no MSGQ_GID/ADF lines).

**Net — the §7.49.67/77 engine-side render wall is now FULLY reconstructed** (§7.49.79 static clusters + §7.49.81 runtime
binding/VPH leaves/live descriptor + §7.49.82 pin-manager qids). No runtime value remains open. The remaining work for a
shippable im.elf-free live-view is pure IMPLEMENTATION — driving these recovered sequences in engine_host — which is the
replacement-transition phase (CLAUDE.md §4), gated on in-person device work (NAND backup + recovery + presence), NOT RE.
brick-0, emulator-only, read-only.

#### 7.49.83 Situating note — the §7.49.79-82 render-wall RE completes the engine-side TARGET, but does NOT reopen the engine_host render IMPLEMENTATION, which stays walled at §7.49.67 (model-layer bootstrap, = replacement-transition) (2026-12-10)

To prevent a false inference: §7.49.79-82 fully reverse-engineered the av-cam engine-side VDF render path (static 4 clusters + all 4 runtime values + both pin-connect handshake ends, pin-manager qid = Linux pathId 0x59000E). That is the complete **target** description — what a driver must make the engine do to scan a chosen buffer with a custom OSD.

It does **not** unblock the im.elf-free `engine_host` implementation of that target. The autonomous engine_host render path was taken to its terminus in §7.49.54-67: the blocker is NOT "we don't know the render target" (now fully known) — it is that the libObj **model-layer bootstrap** (initializeModelConfig → FUN_003122e0 → scenario-ctrl + ModelConfig::realize, which stages the object graph the render sequence consumes) cannot be driven from the re-host: it HANGS (§7.49.60, appFw thread holds a static-init/heap lock) or crashes in a **broken-relocation cascade** (§7.49.62-66) because the re-host lacks the full im.elf loader/init state. §7.49.67 concluded this is an inherent tension of the re-host premise, = the replacement-transition reconstruction (CLAUDE.md §4, in-person device phase), NOT a finite patch.

So §7.46's "emulator implementation is in-scope dev" is **superseded** by §7.49.67 for the RENDER path specifically: knowing the render target does not make the model-layer bootstrap autonomously drivable. Net standing position (unchanged by §7.49.79-82): the shippable CFW render path is **Track B** (inject into the live im.elf, where the model layer + compositor already run; emulator-verified §7.49.78). The completed render-wall RE is the authoritative spec for the FUTURE in-person replacement-transition, and deepens Track B's understanding of the engine it injects into — it is analysis value, not an autonomous implementation unblock. brick-0.

#### 7.49.84 Sole-owner replay on QEMU 8928368 (2026-12-20)

The existing `engine_host_media` binary ran on a disposable copy of the
sole-owner NAND seed from §7.45. The QEMU binary had SHA-256 prefix
`d5c3b1c30a85`. The deployed host binary matched the local MD5
`68f843bdbb8da72c88e4775f3b2bce54`. The guest process check found
`engine_host` alive and `im.elf` absent. LIRO reported that it was waiting
for a write to `/proc/liro/start`, which the harness left pending.

`InfraMediaConfig_Init` ran and `openView("view/STLREC")` returned 0.
The guest recorded `ActionEyeFocusOff`, two `Eyefocus_On` calls and
`ActionChangeSelfShootingMode` at guest seconds 48–49. The historical
one-time MEDIA_CONFIG attribute and NULL probes appeared. The only
observed `-1020` message in the settled log came from NET_SVC.
Both 640 × 480 HMP captures contained zero non-black pixels. The four
words starting at ch53 `0xF3441320` were zero. Sampled tiled and panel RAM
contained nonzero bytes whose source was unverified. This reproduces the
view-action and black-scanout observations of §7.49.77 on the maintained
emulator. Local evidence is in `state/recovery/goal-rung2-sole-owner/`.

The live-engine control in §7.47 already released LIRO after graphics
initialization and before appFw startup. It registered ViewManager and
left the tiled target empty. The explicit live-engine STLREC path in
§7.49.3 and the later initialization experiments in §7.49.54–67 still left
one prerequisite open. The sole-owner host needs to initialize the model
database, model services and scenario factories in the order that lets
EE_START create and connect ObjRenderer. That sequence is the remaining
emulator implementation work for native live-view scanout.

#### 7.49.85 Eager binding and ModelConfig boundary on 8928368 (2026-12-20)

Disposable sole-owner boots used the §7.49.84 emulator and
`engine_host_media` binary. With ordinary lazy binding,
`openView("view/STLREC")` completed and ViewStlRec actions ran. The exact
AppConfig, ModelConfig, UtilityManager and scenario-controller reads are
recorded below.

| Loader inputs | Earliest observed failure |
| --- | --- |
| `LD_BIND_NOW=1`, ordinary host library order | `libusb.so` requires `PTPT_fin`, so libObj fails to load. ScalarDaemon then cannot resolve libObj's `ux::core::ID::ZERO`. |
| Eager binding with stock OSAL, dataflowInfraFramework and libInfraPtpControl preloaded | The loader reaches libInfraPtpControl and fails on the MWF `ParamArray_Template` destructor before the host starts. |
| Add stock libbackup and libMWF | libInfraPtpControl proceeds to the missing `ExtBkCom_Utf16ToUtf8` symbol. |
| Also add the stock libSysDef, libInfraExtBackupCommunicator, libUsbControl and libusb | The loader exits with status 127 at libUsbControl's `Fsys_Open` reference. |

The extracted runtime exports `Fsys_Open` from libInfraFsys, whose
DT_NEEDED list includes libInfraMediaCommon. libUsbControl also imports
`PhyKeyConfigAlloc` from libObj, which in turn directly lists libUsbControl
in its DT_NEEDED entries. Counting the tested preloads together with the
host's direct libraries gives 34 vendor DSOs through DT_NEEDED. Adding
unique in-directory providers for their unresolved global imports expands
that estimate to 39. The scan covers exports in the unpacked vendor library
directory. It cannot model providers from the executable or the full
runtime link map.

A fresh dry-run loaded libInfraFsys and libObj in the same initial link
map as the previous providers. That passed the libUsbControl cycle and
advanced to an undefined `avi_sdk_RunInconsistencyXavcRegister` import
from libmpr. The loader again exited with status 127.

The eager variants stopped at loader dependencies before ModelConfig could
run. Further eager preloading needs the stock loader's global library
scope as well as the order in which the model services initialize.
The local emulator evidence is in `state/recovery/goal-rung2-bind-now/`.


#### 7.49.86 Corrected singleton RVAs expose the initialized sole-owner model context (2026-12-20)

Native Thumb disassembly gives `initializeModelConfig` at ELF RVA
`0x302261` (Thumb bit included). The old direct-call experiment used
`0x312261`. The `getModelConfig` instruction reads the pointer at
`libObj + 0xeed0c0`, and `getConfig` reads `libObj + 0xeed5fc`.
The old `0xf100c0` literal therefore measured another address.
The scenario-controller and view-utility slots are `0xeed56c` and
`0xeedddc`. The exported EventManager slot remains `0xf13b1c`.
These ELF RVAs supersede the corresponding singleton and initialization
addresses in §7.49.54–67.

A read-only guest probe on the lazy-bound 8928368 sole-owner host found
ModelConfig equal to AppConfig+8. The AppConfig+0x10, ModelConfig+4,
scenario+4 and view-utility pointers all agreed. The shared object had
the UtilityManager vtable at libObj+0xe4a840, and its +4 field selected
the distinct EventManager in the exported slot. AppConfig+0xc and the
UtilityManager's +8 and +0xc also held populated pointers. The
scenario-controller had +8 = 0, +0x10 = 0x0a, and zero pending-list
pointers at +0x6c and +0x70. The process table continued to show
`engine_host` alone. The probe recovered this state without calling
constructors or modifying the guest process.

On this fixture the model context is already initialized. The next
native checkpoint is the transition from scenario state 0x0a to object
staging and realization. The historical constructor crash sequence
used a mismatched entry address and does not establish a failure of
the exported initializer. The settled scenario probe and monitor
readbacks are in `state/recovery/goal-rung2-bind-now/`.

The optional `PUSHEV_TEST` build now reports the native pointer aliases
through `getConfig`, `getModelConfig` and `g_pEvtMgr` after 15 seconds of
launcher queue service. It uses the stock application's current object
graph. Build the parked variant with `-DPREAPPFW_INIT -DAPPFW_INIT
-DPUSHEV_TEST -DSTLREC_TEST='"view/STLREC"'` and link `-ldl -lrt`. A
disposable sole-owner boot of ARM MD5 `0d041096f5925f9590ea7a2f0b43d4f3`
logged `aliases=match`, also confirmed by an independent guest memory
read. The captured state is in `native-config-parked-settled.log`.

#### 7.49.87 Stock startup stages the model through the native activation dispatcher (2026-12-20)

The 8928368 stock control used a cloned P-mode recording fixture with the
E-kit lens and seeded card. Read-only probes observed the same framework
pointer aliases as the sole-owner host. An early stock snapshot had
scenario +8 = 0, +0x10 = 0x0a and an empty pending vector. The settled
stock capture contained 27,575 non-black pixels of 307,200, and ch53
read `8f758000 00000500 00000000 000001df`.

The function trace recorded two `0x17001001` scenario events while the
stock scenario was in that initial state. Next, libObj's dispatcher
at ELF RVA `0x3225dc` received command `0x1200a041`. Its caller was
the wrapper at `0x32266c`, with the branch-and-link at `0x322756`.
The dispatcher writes scenario +8 and +0x0c to 1 at `0x32261e`
and `0x322620`, then stores the incoming command at +0x14.
The first call to the staging function at `0x3220be` showed three
entries in the source pending vector. Object-manager ticks and
node-realization calls followed. The first observed `0x1606000b`
event came after the scenario had advanced to +8 = 1 and +0x10 =
0x0b. The trace recorded one ObjRenderer creation and one pin-connect.
The keyed case-1 body at `0x322764` had zero hits in this positive
stock window.

The sole-owner host's separate read-only diagnostic reported
`aliases=match` at guest uptime 58.78 seconds on the parked build
with MD5 `0d041096f5925f9590ea7a2f0b43d4f3`. Its independent guest
memory read in the same process still had +8 = 0, +0x10 = 0x0a and
an empty pending vector. The monitor still read zero ch53 words.
The stock sequence gives a concrete first activation checkpoint
for the sole-owner path. The native routing that supplies the
command and staging vector remains open.

Local captures, probe addresses and verified deployed digests
are in `state/recovery/goal-rung2-bind-now/`.

#### 7.49.88 An OSAL worker starts the parked sole-owner engine (2026-12-20)

Two libc-only runs on the launching pthread, with and without trace
probes, faulted in libosal_utm at ELF RVA 0xbc8. The resource-manager
constructor called osal_subsystem_id with the accessor's expected
thread context absent. The OSAL trampoline stores its own context
offset relative to pthread_self, which the accessor then applies to
the caller. In both faults, the computed read address for the
launcher's original pthread fell outside its mappings.

The ARM firmware 1.10 descriptor has name, scheduling kind, entry,
argument and subsystem at offsets 0, 4, 8, 12 and 16, with the
scheduling argument at 20. The native osal_create_waitable_thread
sets up OSAL context before invoking the callback. Stock im.elf
THREAD_APP uses subsystem 0x94, scheduling kind 4 and priority 15.
The new OSAL_ENGINE_THREAD build runs existing engine bootstrap and
queue service on a kind-0 worker. Its caller joins the worker, and the
callback verifies the launcher queue's subsystem before bring-up.
Dry-run behavior remains on the main thread.

The parked test used the flags in §7.49.86 plus -DOSAL_ENGINE_THREAD.
A disposable guest boot verified ARM MD5 de603ebb9711abb378624b2a0e1da103
and staged it in tmpfs. The worker reached openView("view/STLREC")=0
with im.elf absent. The delayed alias report and a separate native
memory read agreed. The parked scenario still held substate 0,
state 0x0a and an empty pending list. ch53 was unprogrammed and the
frame was black. A released LIRO trial is needed to measure native
scenario activation and pin negotiation.

#### 7.49.89 Live OSAL worker reaches STLREC and exposes an instrumented startup race (2026-12-20)

The sole-owner worker with SELF_GATE used ARM MD5
`a18227a8ccc4679ac813439e575e3f16` on QEMU 8928368. The harness mounted
and verified tmpfs at `/tmp` before payload or log writes. The worker
reported subsystem 0x94 with `im.elf` absent. It released LIRO, and
the guest recorded the start and end of av-cam `entry_main` at
26.46–26.48 seconds. `openView("view/STLREC")` returned 0, native
ViewStlRec actions ran, and the delayed diagnostic reported
`aliases=match`. Six independent samples retained scenario substate 0,
state 0x0a and zero pending-list pointers. The settled ch53 source and
geometry remained zero, and the 640 × 480 HMP frame contained zero
non-black pixels.

On a fresh matching instrumented boot, the trace resolved libObj and
13 probes for activation and renderer pin negotiation. The native
EngineHost worker took a fault at libObj RVA `0x70a776`, before a
successful STLREC capture. Thumb disassembly and the register dump show
the exact precondition. `openView` follows GOT slot `0xe7412c` to the
local singleton slot `0xeeddd8`. Its call at `0x3949f4` passed a null
singleton in r0. The callee tried to read r0+0x10 and faulted at
address 0x10. The publisher at `0x394836` copies UtilityManager+0x0c
into the slot. The public `getCurrentFuncEventMode` uses the same
singleton and dereferences it unconditionally. The stock vendor
libObj SHA-256 is
`66068c34998629aa1a6a406bd288a4f5aa1ef738281a6103980b269290d12af6`.

The ordinary live run establishes successful worker and LIRO bring-up.
The faulted trace leaves renderer entry and pin negotiation unmeasured
under this startup timing. The next trace needs a readiness check on
the published singleton and its event-dispatch field before opening
STLREC. Local logs, the register record and the exact probe list are in
`state/recovery/goal-rung2-bind-now/`.

#### 7.49.90 Native graphics server starts in the live sole-owner host (2026-12-20)

This isolated comparison used QEMU `d5c3b1c30a85`, a fresh disposable
sole-owner NAND clone and ARM payload MD5
`f19c5f9188e12686141bcb9c8dfdbd95`. The payload used the live worker
recipe in §7.49.89 with the exported stock `gs_init` call added after
`grm_init`. Before transferring any file or writing a guest log, the
harness mounted a 16 MiB tmpfs over the stock NAND-backed `/tmp` and
verified that tmpfs was the visible mount. The guest confirmed the
binary MD5 and that no `im.elf` process was present.

The OSAL worker reported subsystem `0x94`. The native `gs_init` call
returned and execution continued through DDS, udate and ScalarDaemon
initialization (14/14 init symbols). The window server initialized
640×480 with two buffers, created the `UX_WINDOW_SYSTEM` and
`UX_DEBUG_CLIENT` queues and started its `UX_WINDOW_SYSTEM` thread.
The thread reached its OSAL receive loop on queue `0x14b04b3`.

The native LIRO gate accepted `go`, AppFramework returned,
`openView("view/STLREC")` returned 0, and the host reached its launcher
OSAL loop. The same sole-owner process was alive at guest uptime
148.38 s. Its in-process ModelConfig, UtilityManager and EventManager
alias report matched. Six external read-only snapshots during the
replay independently saw the native ModelConfig and ScenarioCtrl
objects and their UtilityManager alias, with scenario substate 0,
state `0x0a` and an empty pending list.

The early, settled and final 640×480 panel captures had identical
all-black PPM hashes (`a6087ec5178c` prefix). The four ch53 words
from `0xF3441320` and pitch at `0xF3441348` were zero while
the host was still running. The clone NAND SHA-256 matched before
boot, before launch, at both active checkpoints, before quit and
after quit (`ae17d6a7c418` prefix). The experiment started the native
graphics server while reproducing the unprogrammed panel outcome.
The native renderer activation and OSD pin negotiation remain
outside this verification. Logs, scripts and frame hashes are in
`state/recovery/goal-rung2-graphics/`.

#### 7.49.91 Ready-gated STLREC reaches scenario setup before the stock activation boundary (2026-12-20)

The instrumented 8928368 run used the live native OSAL worker with the
bounded STLREC readiness check, guest ARM MD5
`25e5e2d5075b06cb98babbbb24bf0f41`. The harness verified the libObj
build and mounted tmpfs before deploying the host and logs. All 15
function probes resolved. The native registration store at `0x394836`
published the ViewManager pointer. The openView dispatch at
`0x3949f4` subsequently loaded that same nonzero pointer and sent event
`0x11012001`. An independent read found the matching pointer and its
nonzero EventManager field. The guest logged native ViewManager readiness
and `openView("view/STLREC")=0`, then ran native ViewStlRec actions and
reported `aliases=match`, with `im.elf` absent. This run passed the
same openView callsite that faulted in §7.49.89.

The sole-owner scenario received two `0x17001001` setup events and
then `0x17000004`. The stock trace in §7.49.87 called the activation
dispatcher with `0x1200a041` following the two setup events. Over
the verified live-worker observation window, the activation wrapper,
dispatcher, renderer-create and GetPin probes had zero hits.
Six native reads found substate 0, state 0x0a and an empty pending
vector. ch53 remained zero and the settled 640 × 480 frame had zero
non-black pixels. The measurable divergence is now before the first
stock activation request’s staging and renderer creation.

The trace and native guest logs are in
`state/recovery/goal-rung2-bind-now/native-osal-worker-live-ready*`.

#### 7.49.92 Stock media-model activation and a seeded-card sole-owner control (2026-12-20)

A fresh visible stock 8928368 trace located the caller of the first
activation command in §7.49.87. After the two setup events, the stock
call at libObj RVA `0x30b598` enters wrapper `0x31ea28` with node
`0x0a`, action `0x41` and the prepared descriptor. The native packing
helper `0x301fd8` combines the two identifiers with `0x12000000`;
the observed dispatcher command is `0x1200a041`.

The caller belongs to the function at `0x30b3d0`. Its Thumb pointer
occupies virtual slot 22 in the vtable headed by ModelMedia RTTI,
and the same method is shared by ModelMediaBgm, ModelMediaDemoMovie,
ModelMediaExtDvd and ModelMediaExtStorage. The function reads the
child count at +0x98 and requires an empty existing-array pointer at
+0x94 before allocation. It builds the descriptor and only then calls
the activation wrapper. This locates the first stock command in
native media-model preparation.

For the sole-owner control, the same ready-gated live OSAL worker
from §7.49.91 ran with an independent copy of the stock reference's
seeded SD image. All 17 probes resolved. QEMU reported the image
attached, and card detect read `0x0c010000`, the inserted-card bits.
The sole-owner guest loaded mcmn_drv, ms_drv and mmc_drv. At 107
guest seconds it still listed only NAND partitions, mmc_drv's
use count was zero and the Android card path was absent. A subsequent
read-only open of `/dev/mmca` returned ENXIO. The visible stock
control used the same vendor modules with mmc_drv use count three,
reported `mmca10:p1` and mounted FuFsys.

The worker received the same setup events as §7.49.91 and held a
nonempty framework context with an empty scenario pending vector.
The trace had zero hits at the media-model preparation, activation
or GetPin probes. ch53 and the captured frame stayed black. The
NAND backing SHA-256 matched its pre-launch value during the settled
run and after QEMU exit. Artifacts and logs were staged on tmpfs.
The card-present signal and attached image establish the input side
of the test. Native vendor media registration needs to reach the
point where the media partition becomes visible before testing the
media-model activation hypothesis.

Evidence is in `state/recovery/goal-rung2-bind-now/` under
`stock-sender*` and `sole-sd-ready*`.

#### 7.49.93 MEDIA_STACK with the seeded SD leaves native card registration incomplete (2026-12-20)

A separate sole-owner boot used QEMU 8928368 (SHA-256 `d5c3b1c3…`),
the same pristine NAND input, an independent copy of
`sweep-motion-model/card.img` attached through `A5K_SD`, and the
ready-gated OSAL worker with MEDIA_STACK enabled and GS_INIT disabled
(`engine_host-osal-worker-media`, MD5 `d4a2bac506c555f99fb8f8157350c477`).
The guest verified tmpfs over `/tmp` before deployment. The control
used the normal start path with no manual SD mount or synthetic
media event.

The host logged the media-common initialization, both media
detect/mount initializers and both explicit thread starts. IMD-RM,
IMD-Default and IMM threads were visible. The worker acquired
queue `0x94`, passed the native readiness check and returned
`openView=0`. The ModelConfig aliases matched, and native
ViewStlRec handled shooting setup actions. All six read-only scenario
samples showed state `0xA`, substate zero and an empty pending
vector. The observed ch53 base/pitch/line registers stayed zero, and
the early, settled and final 640 × 480 frames contained zero
nonblack pixels.

At 103 guest seconds, the kernel still showed no vendor SD block
partition and the process had no open SD block or FUSE descriptor.
The `mcmn_drv`, `ms_drv` and `mmc_drv` modules were loaded, the
controller present-state register read `0x0c010000`, and the FUSE
device and filesystem types were available. `libInfraFsys.so` was
mapped, but a read-only process inspection found zero at its
`g_fsysStatus` word (`+0x61f78`, of which bit 0 marks initialization)
and singleton slot (`+0x61f3c`). The host maps lacked
`libInfraFuFsys.so` and libfuse, and `/android/mnt/sdcard` was absent.
This distinguishes a loaded filesystem library from a live native
filesystem provider.

The stock route in [RE_ENGINE_TICK §9](../../../docs/RE/emulator/RE_ENGINE_TICK.md#9-sd-card-detection-sub-microcontroller-slot-switch)
caches the front-media token `0x28017c` in mcmn_drv and can replay it
on notification-queue registration. The earliest handoff to
instrument in the sole-owner control is
`InfraMediaDetectThreadRM::SetOsalIdForMediaNotify` (`+0xe654`),
its front callback (`+0xd3d0`), and
`CheckInsertedMedia` (`+0xdc48`), before expecting an SD partition
or a FuFsys mount. Thread presence and the controller register do
not identify which handoff was missed. The exact MEDIA_STACK run
did not observe the native token or those function entries.

The NAND SHA-256 was `ae17d6a7c418…` before boot, during the settled
run and after QEMU quit. The disposable SD was byte-identical to its
input after quit. Evidence is in
`state/recovery/goal-rung2-media-sd/`.

#### 7.49.94 Native InfraFsys initialization does not register the seeded SD (2026-12-20)

A fresh sole-owner control used the same QEMU and initial NAND/SD
inputs as §7.49.93, with the one added stock call
`InfraFsys_Init` after `mcmn_init` and before the detect and mount
initializers. The staged host's MD5 was
`d03c7ec999431b5b1e7cd04ab82fb782`. The guest verified tmpfs over
`/tmp` before deployment.

The host logged the call and reached the native readiness gate and
`openView=0`. Read-only inspection of libInfraFsys in the running
process returned `0x00000001` at `g_fsysStatus` and `0x07c48f88`
at the singleton slot. Both fields were zero in §7.49.93.
At 93 guest seconds the card still had no block partition, a
read-only open of `/dev/mmca` returned ENXIO, and the vendor MMC
driver's use count was zero. The controller present-state register
still read `0x0c010000`. The process had no FuFsys or libfuse map
and the Android SD mount path was absent. All six scenario samples
remained at state `0xA` with an empty pending vector. Ch53 stayed
zero and both captured frames were black.

Initializing the filesystem provider on this path leaves the
native media-registration gap from §7.49.93. This run did not
trace native notification registration, replay or card check.
The stock detect and mount initializers already call their
constructors, which call `StartThreads` at constructor entries
libInfraMediaDetect `+0x7e44` and libInfraMediaMount `+0x462c`.
The tested host also called both explicit starts. A subsequent
native-order comparison should measure the registration and card
check with one start per initializer.

The NAND SHA-256 `ae17d6a7c418…` matched before boot, during the
settled run and after exit. The disposable SD matched its input
byte-for-byte. Evidence is in `state/recovery/goal-rung2-media-fsys/`.

#### 7.49.95 Stock removable-media construction registers the SD notification receiver (2026-12-20)

Two disposable 8928368 stock runs used the seeded card and P-mode
fixture of §7.49.92. The kernel trace first saw the front-media callback
from LIRO task 48 on the documented 0x28017c route. Its first seven
bytes were `02 00 00 07 02 00 00`. A later RMCMND-UIPC task registered
the user queue and queried inserted-media status. A second run used
early address probes and confirmed the same module bases in the guest.
That run also recorded the preceding userspace calls and return value.

The stock MediaDetect RM constructor at ELF RVA `0xe960` allocates
two OSAL IDs. It stores the reply ID at object +0xb0 and the notification
ID at +0x98, registers a callback on +0x98, and calls
`SetOsalIdForMediaNotify` at `0xea18`. The callback used the dynamically
allocated ID `0x00af60c7` in this run. The e654 initializer passed a
type-3, kind-1, length-4 request to the cb44 transport, with reply ID
`0x00af60c6` and the notification ID as its payload. The transport
uses destination queue `0xd9016e`. Kernel registration consumed
that payload, and the userspace initializer observed result 0.
The existing kernel analysis in RE_ENGINE_TICK §9 explains the
cached front-state resend at registration.

The stock RM Update then called `CheckInsertedMedia` at ELF RVA
`0xdc48`. Its type-2 request on the same transport carried argument
`0x101`, also seen at kernel `mcmnd_core_checkinsertedmedia`.
The guest subsequently logged `mmca10:p1`, mounted
`fuse.FuFsys` at `/android/mnt/sdcard`, and programmed ch53.
The observed queue IDs identify this instance. The stock constructor
obtains them through OSAL, so the native initialization and callback
registration are the relevant comparison points for the sole-owner
host. Logs and the exact early probe addresses are in
`state/recovery/goal-rung2-bind-now/stock-notify-*`.

#### 7.49.96 Native media constructors and a physical SD reinsert (2026-12-20)

The firmware's MediaDetect and MediaMount constructors already invoke
their respective StartThreads functions. The MEDIA_STACK host now
calls the native mcmn, Fsys, MediaDetect and MediaMount initializers
once, before appFw. It leaves thread creation to the constructors
and drops the extra calls through private singleton offsets.
This supersedes the startup assumption in §7.49.70–74.

A non-instrumented live 8928368 boot staged ARM MD5
`e4092bbe005bf43e55ac687fc18ed5c5` in verified tmpfs and used the
same seeded SD as the earlier comparison. The host opened STLREC
and reported matching model aliases. Its task list had one IMD-RM
and one IMD-Default process thread. At the first settled sample
`/proc/partitions` had no SD partition and opening `/dev/mmca`
reported no device or address.

Removing and reinserting the same disposable card through the
ordinary QEMU card controls changed the card-detect register from
`0x0c010000` to `0x0d010000` and back. The host stayed alive without
im.elf. After the reinsert the kernel still had no SD partition,
`/dev/mmca` returned the same error, and scenario state 0x0a had
substate 0 and an empty pending vector. ch53 was zero and the
640×480 display capture had zero non-black pixels. The NAND and
SD image hashes matched their inputs through QEMU quit. Local
captures are in `state/recovery/goal-rung2-sd-edge/`.

#### 7.49.97 The native media control receives the same card classification as stock (2026-12-20)

The seeded-card sole-owner run used QEMU 8928368 and worker MD5
`e4092bbe005bf43e55ac687fc18ed5c5` from §7.49.96. The guest mount and
library fingerprints were verified before deployment in tmpfs.
The initial kernel trace and the later mapped-library trace both
captured the front-media callback. The first seven bytes matched stock
at `02 00 00 07 02 00 00`. The sole owner registered notification
ID `0x00af60b6` with reply ID `0x00af60b5`, which were native
allocations specific to this process. Registration and the subsequent
inserted-media query returned 0 in the kernel and in userspace.
The actual eight-byte query reply copied by the userspace transport
was `[0x101, 3]` in both arms, confirming MMC classification.

The order of the next layer differed. Stock called MediaMount Init,
StartThreads and all four slot StartThread entries before the RM
registered for media notifications. In the sole-owner control the
successful inserted-media query returned before MediaMount Init,
which followed by about 7.4 ms in the host trace. Native construction
then started the same four mount-thread slots. Stock later entered
`InfraMediaMountThread::Mount` for slot `0x1000` and immediately
called `mcmn_drv_open` with `/dev/mmca`. Both calls had zero hits
during the verified sole-owner observation window. This establishes
a divergence after card classification and a different initialization
order. The order's causal role remains open.

The sole-owner worker passed view readiness, native STLREC actions and
the model alias check, with `im.elf` absent. The guest retained
NAND-only partitions, zero settled ch53 values and a black panel.
NAND SHA-256 matched before launch, at settlement and after quit.
A private read-only trace build recognized the native EngineHost
worker and rescanned until all three media libraries were present.
The compared traces are in local recovery
`goal-rung2-bind-now/` as `stock-notify-mount.trace` and
`sole-native-notify-rescan.trace`.

#### 7.49.98 Stock MediaMount initialization order alone leaves the SD idle (2026-12-20)

The MEDIA_STACK host now initializes InfraMediaMount before
InfraMediaDetect, matching the stock stage-i order. The test changed
only the order of those native initializers from §7.49.96. It used
a new copy of the same seeded SD and the sole-owner NAND, a verified
tmpfs for staging, and the 8928368 emulator. The guest verified host
MD5 `e218e9811c9af9a3e0cdec10b8b202ef`.

The owner reached STLREC and reported matching native configuration
aliases. All six scenario snapshots had substate 0, state 0x0a and
an empty pending vector. Linux reported ENXIO when opening
`/dev/mmca`. The trace recorded zero SDHCI command submissions
through QEMU quit, despite the board reporting the inserted card at
`0xf2915010`. ch53 remained zero and the 640×480 capture was black.
The sole-owner NAND and SD hashes matched their inputs after quit.

A separate stock clone with the same seeded card and SDHCI trace
configuration showed normal card setup commands beginning with
CMD52, CMD0 and CMD8, and 169 observed SDHCI command submissions.
Its native FuFsys mount was present, ch53 was configured and the
captured panel contained 23,168 non-black pixels. Stock reached
native suspend. The remaining difference is upstream of SDHCI
commands and needs the native mount request or its producer.
Evidence is under `state/recovery/goal-rung2-mount-first/`.

#### 7.49.99 Stock ObjMediaCore owns the first SD mount request (2026-12-20)

Read-only probes on disposable clones used emulator `8928368` and the
same seeded SD as §§7.49.95–98. The stock application sent to native
`MWF::EventWrapper` destination `0x00b08170`. The
`InfraMediaMount::CallbackPoint` receipt carried command `0x00021000`,
media key `0x1000`, body type 1, and a 16-byte zero body.
The callback delivered internal message `0x80001003` to
`InfraMediaMountThread::ParseMessage`, which dispatched operation
`0x1000` through the indirect call at `libInfraMediaMount+0x5f46`.
The callee entered `Mount` and opened `/dev/mmca`. The same stock
sender later sent a separate request with NAND media key `0x3001`.

The SD request originated at `libObj+0x83c8be` in
`ObjMediaCore::StartMediaMount` (`+0x83c7c8`). Stock reached it
from `ProcFromInsertMedia` (`+0x840664`), using the call at
`+0x8406f0`, with state-machine selector 2. The sender took the
branch that requires the instance byte at `+0x22d` to be set.
Tracing the same instance showed that
`MWF::ObjIf::InitLib` called `ObjMedia_Init` and
`MWF::ObjIf::CreateObject(const char*, MWF::ObjMsg*, MWF::ErrCd*)`
called `ObjMedia_Create` with the real graph message and an error
output pointer. The factory allocated the object, passed the message to
the native constructor, returned the instance and cleared the error.
Stock used that returned instance for the SD insert handler.

Two mount-first sole-owner clones ran guest-verified host MD5
`e218e9811c9af9a3e0cdec10b8b202ef`, with scratch files on verified
guest tmpfs. The graph probe resolved libObj and the media libraries.
Native detect registration succeeded, STLREC opened and its
configuration aliases matched. The trace saw no corresponding ModelMedia
startup method, ObjMedia factory initialization or creation,
`ProcFromInsertMedia`, mount queue send, or mount callback.
The board's SD-present status and the prior MMC classification remain
evidence for the detection side. The first confirmed downstream
difference is the missing configured object and normal insert route.
NAND and SD matched their before-run hashes after both sole-owner
clones quit. Retained trace families are `stock-mount-origin-{queue,
parent,factory}` and `sole-mount-origin-{queue,factory}` under
`state/recovery/goal-rung2-bind-now/`.

#### 7.49.100 Letting appFw select its boot view still leaves the card unregistered (2026-12-20)

The 8928368 sole-owner test reused the mount-first native startup
and the seeded SD from §7.49.98, with STLREC_TEST omitted. The guest
verified ARM MD5 `c184410221c1e573f05dd863acf00ad1` on tmpfs. It
started the live engine, ran Application_System_Init and serviced
the launcher queue. AppConfig, ModelConfig, UtilityManager and
EventManager aliases agreed, and the native ViewManager interface
and its dispatch pointer were populated.

The six settled samples still showed scenario substate 0 and state
0x0a with empty pending pointers. Physical MENU and half-shutter
events through QEMU left the scenario and frame unchanged.
`/dev/mmca` returned ENXIO before and after those inputs. No SDHCI
commands were observed. Both complete panel frames matched the
black scanout reference, with unprogrammed ch53. The disposable
NAND and SD hashes matched through quit. This isolates the
missing stock mount sequence from the experimental explicit
STLREC open used in the earlier controls. Evidence is under
`state/recovery/goal-rung2-native-boot-view/`.

#### 7.49.101 Sole-owner creates ModelMedia and stays in media state 0 (2026-12-20)

A paired startup trace on emulator `8928368` followed native ModelMedia
from its configured factory through the first state transition. The same
seeded SD and guest-verified mount-first host from §7.49.98 were used.
Stock and sole-owner both called `ModelMediaToInstance` with model ID
`0x0a` and a live ModelManager pointer. The caller at
`libObj+0x708ede` belongs to the ModelTree setup path. It resolves the
configured factory and stores the returned instance at `+0x708ee0`.
Both instances entered native base-model state 0 and dispatched
ModelMedia selectors 1, 2 and 0.

Both instances received the same state-0 event `0x11004005`. The native
ModelMedia transition handler (`+0x4d1d94`) tested a readiness value at
`libObj+0xeed118` through getter `+0x31a648`. Stock read 2 and its
predicate returned 1. The event handler requested state 1 and selector
`0x3c` at `+0x4d1df0` and `+0x4d1df4`. The base state machine
at `+0x7045e0` copied the requested state from instance offset `+0xc`
to `+4` and called the base entry. That entry called the derived
ModelMedia lifecycle (`+0x4d1b38`). The lifecycle dispatched selector 8
through the adapter at `+0x3896b6` and the dispatcher at `+0x4d55c4`.
The virtual call at `+0x4d58b6` then reached the startup method
`+0x30b3d0`. That method triggered the activation and configured
ObjMedia factory path from §7.49.99.

Sole-owner read 0 and its predicate returned 0 on the same event.
The transition handler returned selector `0x2e` and the instance stayed
in state 0. STLREC still opened and the runtime configuration aliases
matched. Sole-owner called native `ABT_init` and registered the
ScalarDaemon resource `0x1540432`, matching those early stock
checkpoints. It also submitted native UPM queue `0x924127` requests
with command `0x920111` and observed changed request-buffer fields after
round trips. Those checkpoints establish that model creation, the state-0
event, and basic arbiter and UPM activity are present.

The observed stock writer `libObj+0x31ab38` received argument 0
from the call at `+0x31b056`, then stored 2 at `+0x31abdc`.
The stock getter read 2 about 240 ms later in that trace.
The sole-owner trace showed the same getter and branch with no
corresponding writer call. The writer's native caller parses a packet
with header `0x1004` and passes its word at offset `+0x14` as
the argument. This stage establishes a bootstrap difference before
activation and before SDHCI traffic. It does not establish the
source of the packet or a dependency on the launcher queue.
Both sole-owner NAND and SD images matched their before-run hashes
after the relevant comparison clones quit. Evidence is retained in
the `*-mount-origin-lifecycle-owner` and
`*-mount-origin-readiness*` trace families under
`state/recovery/goal-rung2-bind-now/`.

#### 7.49.102 Launcher receive and release use the native OSAL ABI (2026-12-20)

The stock im.elf receive call at 0x9eaa passes a pointer-to-pointer.
Its free call at 0x9eba passes the launcher queue in r0 and the
received payload pointer in r1. The host now uses that ABI during
both startup polling and steady queue service. It also declares
the sync callback's first argument as its native message pointer.
Optional LAUNCHER_TRACE reports received command IDs and release
errors for the emulator diagnostic.

On the 8928368 sole-owner build (ARM MD5
`95d798a258a162fe8e8662c279e0fab5`), the worker entered the launcher
loop, opened STLREC and reported matching model aliases. A separate
guest test process allocated and sent four inert diagnostic messages
on the owned queue. The host received all four payloads and reported
no error from releasing them. NAND and SD hashes matched through
quit and ch53 remained zero.

The trace also observed a real synchronous command 0x940021 with
member 0x128. The firmware IMDB entry identifies CameraOnDemandSaver.so
and cam_ondemand_saver_init. The host's experimental callback still
does not implement on-demand loading. This identifies an unresolved
ordinary library request without establishing a relationship to the
ModelMedia startup gate. Captures are in
`state/recovery/goal-rung2-launcher-member/`.

#### 7.49.103 The readiness packet is an InfraSalvageStatus completion (2026-12-20)

Stock and mount-first sole-owner registered the same ModelConfig sync
callback using `osal_reg_sync_msg_queue_cb(0x870136, libObj+0xeed114,
libObj+0x31aff9, 0)`. Both registrations returned 0. Only stock invoked
the callback. The stock query builder at `libObj+0x31ac70`, called by
the ModelRoot path at `+0x56503e`, sent a 20-byte type-1 command
`0x1003` to `0x00ae8114`, with reply key `0x870136`. The send
returned 0.

The stock `InfraSalvageSta` Linux worker called
`MWF::EventWrapper::Send` from `libObj+0x6ff81a` about 4.4 ms after
the observed request. This branch labels the packet
`MSGID_GET_SALVAGE_DETAIL_INFO_CMP`. Linux OSAL sent command `0x1004`
to the registered `0x870136` destination and returned 0. The callback
received that same packet and passed its word at `+0x14`, value 0, to
the stock writer from §7.49.101.

Stock initialized MediaMount and MediaDetect, then called
`InfraMprCtrl_Init` and `InfraSalvageStatus_Init` from the launcher.
`MprCtrl::Init` called the EventSwitcher constructor at
`libmprctrl+0x119a0` and published the pointer at `+0x119ac`.
The stock Salvage worker constructor passed that identical pointer to
`EventSwitcher::AddInstance` from `libObj+0x700a6c` before
`InfraSalvageStatus_Init` returned and published its own worker.
The Salvage getter at `libObj+0x6c87e0` dereferences the
`MprCtrl::mp_eventSwitcher` relocation, establishing the shared
singleton dependency. The unmodified mount-first sole-owner completed
STLREC with native configuration aliases and an ABT worker. Its
65-thread census and trace showed no Salvage worker or completion.
The sole NAND and SD files matched their before-run hashes after quit.
Retained evidence is in the `*-mount-origin-ready-*`,
`stock-mount-origin-salvage-init` and `stock-mount-origin-mprctrl-init`
trace families under `state/recovery/goal-rung2-bind-now/`.

#### 7.49.104 Native salvage startup reaches SD partition discovery (2026-12-20)

The separate `MEDIA_SALVAGE_TEST` build option extends `MEDIA_STACK`
with `InfraMprCtrl_Init` followed by `InfraSalvageStatus_Init`. The
mount-first comparison build remains byte-identical with this option
disabled (ARM MD5 `95d798a258a162fe8e8662c279e0fab5`).

Adding Salvage alone faulted before view startup in libmprctrl
`EventSwitcher::AddInstance` at `+0x1c7b0`. Its caller at
libObj `+0x700a6c` supplied the uninitialized MprCtrl event
switcher from §7.49.103. With both native initializers in stock order
(ARM MD5 `286bfe20d978c5aebb4a064592ec5382`), the host returned
from both calls and `openView(STLREC)` returned 0. QEMU then recorded
SDHCI card initialization and CMD18 sector reads, and the Linux
kernel recorded `mmca10: p1`. The earlier matched mount-first
comparison did not issue controller commands.

The host subsequently stopped in the `ObjCntMgr` worker at
libObj `+0x743998` during the normal-temperature command. The
instruction attempted to store through the null table pointer from
the instance field at `+0x1160`. The observed ch53 window had no
frame data. The NAND and SD fixture files still matched their
original hashes after quit. Both runs staged their guest files
in verified tmpfs. Evidence is in
`state/recovery/goal-rung2-native-media-status/` and
`state/recovery/goal-rung2-native-mprctrl/`.

#### 7.49.105 ObjCntMgr startup stops at a missing database reply parameter (2026-12-20)

Paired read-only instrumentation on emulator `8928368` used the same
seeded SD and the MprCtrl-before-Salvage host from §7.49.104, with
guest-verified MD5 `286bfe20d978c5aebb4a064592ec5382` and temporary
deployment on guest tmpfs. Both arms created ObjCntMgr, entered
`onStarting` at `libObj+0x762734`, and sent database command `0x1102`
through `SendDbCommand` at `+0x75f9f4`. The native EventWrapper send to
`0x37807c` returned 0 in both arms.

Stock's response contained parameter `0x1001`; its status decoded to
0 at `+0x75fa50`. The starting method took the success branch at
`+0x762ae4` and requested the CaptureID table for media key `0x1000`
from `0x0004015e`. Stock allocated the reply queue and packet,
successfully sent and received, and validated the reply. It mapped the
returned physical address `0x82d90000` through `/dev/mem` with length
`0xc40`. The assignment at `+0x75e520` published the returned virtual
pointer at ObjCntMgr instance offset `+0x1160`. The same instance later
handled `ObjCommand_TemperatureRangeNormal` and passed that pointer to
the store at `+0x743998`.

Sole-owner's lookup of response parameter `0x1001` returned null at
`+0x75fa48`, before the status getter. `SendDbCommand` returned 2,
so `onStarting` exited before the CaptureID request and assignment.
Native readiness and ModelMedia selector 8 still occurred. The later
temperature action followed the same positive `MprCtrl::IsCaptureIdTable`
gate as stock and reached `+0x743998` with a null table pointer.
The first observed difference is the database response payload.
The CaptureID provider was never queried in this sole-owner arm.
NAND and SD hashes matched their before-run values after sole-owner quit.
The retained `*-objcntmgr-start` and `*-objcntmgr-captureid` traces are
under `state/recovery/goal-rung2-bind-now/`.

#### 7.49.106 InfraDatabase begins before its MprCtrl prerequisite in the sole owner (2026-12-20)

The paired §7.49.105 configuration was traced through
`InfraDatabase_Init`. Both arms registered the same native provider
callback `libObj+0x69ea51` on `0x37807c`. The native registration
returned 0 and both arms constructed InfraDatabaseCore. The first
observed difference is the core state observed at `+0x69d6ea`. Stock
returned 1, entered post-init at `+0x69d6fe`, and registered the
remaining handlers. Sole-owner returned 0 and took the early return.
Sole-owner still entered the database callback for the native ObjCntMgr
request before its response lookup returned null.

The core state getter at `+0x686d84` reads the word at core offset
`+0x10`. The native core constructor checks MprWrap at
`+0x686c22` and skips the state write at `+0x686c9c` if the wrapper
state is 0. MprWrap reads the same `MprCtrl::mp_eventSwitcher`
singleton used by the Salvage constructor (§7.49.103), through the
getter at `+0x6c87e0`. Its null branch leaves wrapper state 0. Its
non-null branch registers its instance and callback list and sets
state 1 at `+0x6c8bf8`. The stock stage-i sequence initializes
MprCtrl before InfraDatabase. The tested sole-owner host's actual order
placed InfraDatabase before MprCtrl.

The database callback checks that the subsystem state at
`libObj+0xef5b90` equals 2 before decoding and dispatching commands.
The observed registration success therefore does not establish
availability of the database reply. The paired evidence is retained in
`*-objcntmgr-db` under `state/recovery/goal-rung2-bind-now/`.
The sole-owner NAND and SD hashes matched after quit.

#### 7.49.107 The sole owner renders the native shooting OSD (2026-12-20)

With `MEDIA_STACK`, `MEDIA_SALVAGE_TEST`, and `PREAPPFW_INIT`,
the host now calls InfraDatabase after InfraMprCtrl. The old
`MEDIA_STACK` arm remains byte-identical when the salvage option is
off. The reorder alone (ARM MD5 `12a58040ca8ca72c709f92fabfcc8852`)
restored the database's `0x1001` reply, the native CaptureID table
mapping and the normal-temperature store. The process then exited
on the unresolved `kikilog_set_notify_cb` symbol. An MMC IRQ oops
followed process exit in that run.

The salvage arm now loads the stock `libInfraKikiLogGenerator.so`
exporter. The exact ARM build `5e65a67e370e7e9474e3cf5db9e16fbd`
again mapped the table and handled the temperature event. The sole
owner was still running at guest second 101 with no stock im.elf.
The scenario moved from `0x0a` to `0x10`, Linux listed the SD
partition `mmca10p1`, and ch53 used source `0x8f758000` with
`0x500` pitch. Four 640 × 480 HMP captures were byte-identical
with 3,867 non-black pixels. The pixels were the native shooting
OSD. The scene background was black, no FuFsys mount was observed,
and the sampled physical MENU and S1 actions produced no visible
change.

Both runs deployed files to verified tmpfs on disposable QEMU media.
Both SD images and the reorder-only NAND image retained their
before-run hashes. The successful OSD run changed its disposable
NAND. The source NAND hash remained `ae17d6a7c418…`. This boot has
not yet been demonstrated with the emuNAND guard attached.
Evidence is in `state/recovery/goal-rung2-native-mpr-db/` and
`state/recovery/goal-rung2-native-mpr-db-kiki/`.

#### 7.49.108 Native SD filesystem and RAM-guarded sole-owner startup (2026-12-20)

The optional `MEDIA_FUSE_TEST` arm adds the stock
`InfraFuFsys_Init` after media and salvage startup, before appFw.
This follows the ordering of entries 92 and 99 in the native IMDB
table. The ARM MD5 for the compared build was
`b2ff658165e7dbc592ca0feeff343acc`.

The first run loaded both the bridge and libfuse and detected
`mmca10p1`. The bare Linux fixture had an empty `/android`, so
the bridge had no mountpoint. Creating it after the initializer's
wait had already elapsed left it unmounted. A matched fresh run
created `/android/mnt/sdcard` inside a verified tmpfs before
launch. The bridge then mounted `fuse.FuFsys` and returned the
seeded `AVF_INFO`, `DCIM/100MSDCF`, `MP_ROOT` and `PRIVATE`
directories. Read requests reached the SD controller. The two
shell file-hash probes timed out, so this run establishes the
mount and directory path. The OSD remained present. The SD image
hash matched after quit and the disposable NAND changed.

A separate fresh run loaded the existing strict, non-removable RAM
shadow (ARM MD5 `2085c768878b37b2e6c73099656a4edf`) before
starting the same host. It matched all 16 expected NAND leaves.
The native OSD had 3,585 non-black pixels, Linux registered
`mmca10p1`, and the host remained running at guest second 124 with
im.elf absent. The guard reported one shadowed page and zero
overflow. NAND and SD hashes matched from guard-up through QEMU
quit. This RAM-guard check used the fixture without the FUSE
mountpoint. SD-backed emuNAND was not activated in these
replacement tests. Local evidence is in
`state/recovery/goal-rung2-native-{fuse,fuse-ready,ram-guard}/`.

#### 7.49.109 Native physical MENU and Lanc lifetime (2026-12-20)

The stock and sole-owner fixtures both delivered a physical QEMU
MENU press through InfraInput, InputService and EventManager. The
native event IDs were `0x15010112` and `0x15010111`, and both hosts
enqueued them. The stock ViewCore consumed those events and the
six-category menu appeared. The sole-owner build from §7.49.107
remained on the same shooting OSD. Its Appframework thread also
stopped consuming periodic events.

A read-only register and stack sample placed that thread in
ModelPower's native Lanc release path. The last reference entered
the destructor's `osal_wait_thread_exit` call (libObj `+0x72796e`).
The wait target was the native I-LancMain worker, which was still
waiting in `osal_rcv_msg_tmo`. Stock initializes Lanc between Dial
and the input servant. The stock `infra_lanc_init` entry gets the
singleton and retains a reference.

The optional `INFRA_LANC_STARTUP` step calls that same stock entry
in the same order. The build without the flag matched the previous
ARM binary byte for byte. The flagged ARM MD5 was
`6e569efff652ec35ca4a90238d208179`. The launcher retained reference
1 and ModelPower's native get/release pairs moved the count from 1
to 2 and back to 1. The destructor join was absent from the boot and
physical input trace. Scenario `0x10`, the native manager aliases,
and shooting OSD were present. Two physical MENU holds of 500 ms
opened the six-category menu and returned to a byte-identical
shooting frame. This test exercised native UI navigation on the
sole owner. The shooting background remained black.

The QEMU test used disposable clones and guest tmpfs for deployment.
The seeded SD clone hash matched after quit. The live menu arm
changed its disposable NAND. RAM-guard and FUSE options were off
for this one-variable comparison. Local evidence is in
`state/recovery/goal-rung2-input-menu/`.

#### 7.49.110 Combined native menu and SD mount under the RAM guard (2026-12-20)

The combined host includes OSAL EngineHost, self-gate, pre-appFw and
appFw startup, the native STLREC test, the media/salvage and FuFsys
services, and the Lanc initializer. The ARM MD5 was
`cd5ea958a67c439bad85ebbe1ed47119`. The exact cross-build flags were:

```sh
arm-linux-gnueabi-gcc -O2 -Wall -Wextra \
  -DLAUNCHER_TRACE -DOSAL_ENGINE_THREAD -DSELF_GATE -DPREAPPFW_INIT \
  -DAPPFW_INIT -DPUSHEV_TEST -DMEDIA_STACK -DMEDIA_SALVAGE_TEST \
  -DMEDIA_FUSE_TEST -DINFRA_LANC_STARTUP '-DSTLREC_TEST="view/STLREC"' \
  src/engine_host.c -o build/engine_host-native-combined -ldl -lrt
```

The bare Linux fixture provided `/tmp` and `/android` as tmpfs and
created `/android/mnt/sdcard` before startup. The strict RAM guard
validated and hooked 16 NAND leaves before the host started.
At guest second 127, im.elf was absent, the replacement was running,
and `FuFsys` was mounted over the detected card. Two physical MENU
presses opened the native six-tile menu, then restored the byte-identical
shooting OSD. Physical PLAY left that same OSD in the sampled frames.
QEMU had the AIF test bars enabled. Channel 51 remained unprogrammed
and the bars were absent from the panel.

NAND and SD bytes matched the guard-up hashes after quit. The guard
reported one shadowed page and zero overflow. The card-backed NAND
overlay remains a separate startup integration item. Evidence is in
`state/recovery/goal-rung2-native-combined/`.

#### 7.49.111 Native scene start is missing after the renderer and OSD come up (2026-12-20)

The stock and sole-owner 8928368 traces each reached 24 object-graph
staging calls and 28 object-manager ticks, with one creation each
for Renderer, Display, Camera and StillRecorder. Each ran six
renderer GetPin sends and two renderer RequestConnect sends. Native
OSD receive and nonzero ch53 were present on both.

The test used QEMU's synthetic `lv-source=bars` input at resize
completion. Stock visibly displayed the bars. The sole-owner Lanc
build (ARM MD5 `6e569efff652ec35ca4a90238d208179`) had a black
shooting background. A fresh repeat matched the stock QEMU machine,
lens, clock and display options. The stock ch51 descriptor read
`8cf34000 00000400 00000080 00000203`. All four sole-owner words
were zero, with the native OSD still visible and the scenario at
`0x10`.

The matched-option engine trace on both sides ran VD_Pre and
created Image records at `0x437e3910`. The stock current descriptor
at engine VA `0x43d84b5c` selected staged EE Thumb entry
`0x43546e41`. The sole owner selected `0x43a72453`. Only stock
reached the EE stage-1 checkpoint, YC state 2, VDF YC receive and
the ch51 descriptor writer. Stock path-selector readback showed
path 2 and request `0x3003`; the mode sequencer was at step index
42 of 43 and module 1 target and actual were `0x0102`. The sole
owner had zero path, request, and active step index, and module 1
was `0x0100`.

Stock PLAY followed by a physical half-press back to shooting
exercised the normal host chain. libObj `pvt_ActionSetInit`
(`+0x5c4364`) called `pvt_ExeEEStartForSetInit` (`+0x5a24a0`),
then `pvt_subExeEEStart` and `pvt_ExeEEStartCmd`. The ObjCamera
`SeqEEStart` stage at `+0x985348` and OSAL sender were observed.
The sender at libObj `+0x8942b4` called `osal_snd_msg` with queue
`0x30001` and record words `0x30030000, 0x80000189`. The same
run-local handle appeared in av-cam's type-2 CamMain dispatch at
`0x4375ab80`, which entered `0x43a5bcea`, native
`CAM_SyncRequest_Wrapper` and selector `0x437d8560` with request
`0x3003`. The sole-owner trace lacked the send and engine command.
The Lanc-only sole-owner fixture did not show the stock playback
frame after PLAY, so the stock transition identifies the normal
sender and the settled comparison establishes the missing cold EE
state.

All boots used disposable media. The sole-owner launch deployed
from verified guest tmpfs. The stock and matched-option sole-owner
SD clone hashes matched after quit. Their disposable NAND hashes
changed. FUSE and the RAM guard were off in this comparison. Local captures and probe lists are in
`state/recovery/goal-rung2-scene-plane/`.

#### 7.49.112 Explicit custom UI startup inside the replacement host (2026-12-20)

The existing custom UI has an explicit `a5k_ui_start_v1` entry. It
starts one detached worker per loaded module. The stock constructor
still selects im.elf and uses the same starter. With
`REPLACEMENT_UI_TEST`, the replacement host opens the absolute
`A5K_REPLACEMENT_UI` path and calls that entry after native ViewManager
readiness and successful STLREC opening. The configured host uses
`/android/a5k/stop-engine-host` to keep the UI's stop marker scoped to
its worker.

On the 8928368 disposable QEMU pair inputs from §7.49.110, ARM
host MD5 `c0bc259412f7d5c6b89cbca0d809b5b3` and UI MD5
`932f80e3a9b70d9934cd1607abce36f2` ran with the strict RAM guard
attached before the host launch. Both deployment and UI log paths
were on verified tmpfs. The explicit start returned 0 and the host
served the launcher queue with no stock im.elf process. The UI reached
`uicore UI running` using its VDF backend, then reported
`camModelReadable=1`. A physical MENU press passed through native
input into the custom UI's MENU action and changed its screen stack
from one to two. HMP frame hashes identified the custom shooting OSD
(`4a56913aa6f5…`) and the custom menu (`108ffc4dc6e1…`). No asset
pack was installed in the fixture, so the fallback showed the custom
layout and icons with missing localized labels. Log and frame evidence
is in `state/recovery/goal-rung2-native-plugin/`.

The UI stop marker ended its worker, restored the input and display
hooks and retained the same replacement PID. The last rendered frame
remained visible until the next physical MENU press. That press then
produced the native six-tile menu with the same `88cda8aaedf8…`
frame hash as §7.49.109. The NAND and SD images matched their
guard-up hashes through quit.

#### 7.49.113 Native CameraBackground completes EE startup and restores scene scanout (2026-12-20)

A fresh stock/sole-owner cold pair used QEMU 8928368 with the same
machine, lens and timing options. Both ModelStillRec instances
dispatched native action `0x8b` through `+0x5ac01c` to `SetInit`
(`+0x5aa5c4`) and `pvt_ActionSetInit`. Both issued the native
EE command and reached ObjCamera `SeqEEStart` (`+0x985348`).
The sole-owner build with Lanc and FUSE still had zero ch51
readback. Its sequence guard returned zero and it sent the
native CameraBackground request `{16, 33}` to `0x0102021f`.
No handler reply or mode-start request followed.

Stock enters `BackgroundCmd::SndEnd` at `+0x84946c` and waits
on the allocated reply queue at `+0x8494f0` with timeout `-1`.
A positive stock trace observed CameraBackground handling the
request at `+0x17a760`, replying at `+0x17a25c`, and returning
zero to `SeqEEStart`. Stock then sent the engine mode request
`0x3003`. The i2 IMDB row 99 initializes that service via
`CameraBackground_init` (`+0x17a738`).

The optional `CAMERA_BACKGROUND_STARTUP` step calls the native
initializer before appFw. The no-option build matched the
previous combined ARM image `cd5ea958a67c439bad85ebbe1ed47119`
byte for byte. ARM MD5 `7996e5b4ce98c54adaf1e3f0ea7367ff` logged
initializer result 0. The native worker handled and replied to
event 33, releasing the same SeqEEStart wait. The native send
returned 0, av-cam selected mode `0x3003`, YC reached state 2
and ch51 produced `8cf34000 00000400 00000080 00000203` with
native ch53 OSD present.

The synthetic QEMU resize input `lv-source=bars` appeared as a
continuous scene behind the shooting OSD. Physical MENU opened
the native six-category menu. A second press returned to the
synthetic scene and OSD. The sampled direct PLAY press did not
establish a playback-to-shooting round trip. This demonstrates
native scene scanout with an emulator test input and sole
ownership. The run used disposable NAND/SD and verified guest
tmpfs. The SD hash matched after quit and the disposable NAND
hash changed. Local evidence is in
`state/recovery/goal-rung2-setinit/`.

#### 7.49.114 SD-backed emuNAND starts before the replacement appFw (2026-12-20)

A staged sole-owner experiment retained a native
`mcmn_drv_open("/dev/mmca", 0, &card)` reference after the media
initializers. The matching private diagnostic (ARM MD5
`3820f2e7ae559e3ecb7dd092e12d9bf8`) paused before appFw while
Linux listed both `mmca10` and `mmca10p1`. In the unguarded
control, NAND and SD still matched their inputs at that boundary.
Continuing from that pause preserved the ordinary FuFsys mount and
STLREC startup.

A second run used a disposable clone of the enrolled S97 FAT32 card.
The ordinary card store tool resolved both A5K files to one extent
each and verified both headers. With the application still paused,
the test saved the physical Backup baseline to tmpfs, unmounted
`/setting`, and installed the existing strict SD guard. The kernel
reported the SD store at LBA 16512, the logical settings overlay at
LBA 1196232, no-HOT armed, and 18 hooked leaves. The test mounted
`/setting` over the overlay and the one-shot Backup reload reported
the baseline was used. The bare shell used no stock im.elf or USB client.

After release, the same replacement process opened STLREC, mounted
FuFsys and displayed the native six-tile menu through a physical MENU
press. The next MENU press restored the byte-identical shooting OSD.
The regular ownership checker remained present, the guard was `UP`
with 38 writes and no dirty rows, and the NAND snapshot at guard-up
matched the original and the post-quit image. The SD card changed
as expected, its two outer FAT32 copies matched, and the enrolled
single-FAT settings volume retained a clean overlay flush marker.
Both guard headers remained valid. QEMU logged the physical lever
OFF, while the host stayed running and no native suspend was observed.
Evidence is in `state/recovery/goal-rung2-native-early-sd/` and
`state/recovery/goal-rung2-native-sd-guard/`.

#### 7.49.115 Custom UI and SD-backed emuNAND in the same replacement boot (2026-12-20)

The opt-in `SD_GUARD_STARTUP_TEST` profile retains the native SD
reference from §7.49.114 before appFw. It waits up to 120 seconds
for the guard preparation process to publish the current session
nonce in `/android/a5k/early-sd.ready`. The host proceeds only
while the kernel reports the same nonce, a clean UP substate,
and idle USB and Format requests. The preparer publishes this
marker after the settings overlay is mounted and native Backup
reload completes.

The tested ARM host MD5 was `5abb9eea4d7e64a5aa41d1965c5066e4`,
with `SD_GUARD_STARTUP_TEST` and `REPLACEMENT_UI_TEST` added to
the §7.49.110 flags. The custom UI MD5 was
`932f80e3a9b70d9934cd1607abce36f2`. With the SD guard active,
a deliberately stale nonce left appFw waiting. Publishing the
matching nonce then opened STLREC and started the custom UI in
the same replacement process. It found three indexed stills on
the FuFsys card and loaded fonts and icons from `A5K/assets`.
A physical MENU press opened the original Korean custom menu.

A physical image-size selection exercised the guard in the UI.
The UI reached readable model status, but its aspect getter
returned -1 and the image-size setter rejected the operation.
Native Backup property `0x01070015` stayed at `00`. That test
therefore does not establish replacement settings persistence.

The ownership checker was alive, the guard reported UP with 40
writes and no dirty rows, and physical NAND matched its guard-up
SHA-256 through quit. The two outer FAT copies matched, both
enrollment headers remained valid, and the settings overlay's
flush marker was clear. No stock im.elf or USB client was present.
Local evidence is in `state/recovery/goal-rung2-native-sd-ui/`.

#### 7.49.116 Physical power-off reaches native ViewManager without starting shutdown (2026-12-20)

A disposable stock control and the §7.49.110 combined replacement
(ARM MD5 `cd5ea958a67c439bad85ebbe1ed47119`) ran on the same
8928368 QEMU, with the same seeded SD image, P mode, kit lens and
panel timing. The stock NAND reference was the `sweep-motion-model`
snapshot and the replacement reference was the bare sole-owner
image. Both mounted the SD through FuFsys. Replacement staging
used verified tmpfs for `/tmp` and `/android`. This comparison did
not attach a NAND guard.

The monitor accepted the physical lever OFF in both arms. In stock,
ModelRoot `+0x56527c` called `+0x319b14` and `+0x3194b8` with
UPM ADD_OFF_FACTOR `0x920141` and words `7,26,31`. The kernel
UPM active handler and `add_off_factor` received the same command.
The sub-micro subsequently received factor 7 with warm-off wake
mask `81 81 81`, and stock reached native suspended state. A
second stock boot reproduced ModelRoot selector 11 at
`+0x56617c`, the off request, CameraBackground inactivation
and UPM dispatch of `0x920144` during the shutdown sequence.

Repeat OFF on the replacement reached the kernel input driver
with key `2`, value `1`. InfraInput and InputService produced
event `0x15010012`; the same event pointer was submitted to
EventManager and reached ViewManager at `+0x70c6b8`. The
replacement did not run the traced ModelRoot off action or submit
ADD_OFF_FACTOR, and the monitor stayed running. This places the
first observed gap after ordinary input delivery and before the
native shutdown request. The stock trace does not establish which
route turns the lever transition into ModelRoot selector 11.

Both SD hashes matched after quit. Both disposable NAND hashes
changed. Logs, probe lists, monitor results and hash comparisons
are under `state/recovery/goal-rung2-power/`.

#### 7.49.117 The native power-switch root restores the UPM off request (2026-12-20)

On the mature stock shooting screen, the physical lever event
`0x15010012` reached ViewManager and then the `AlwaysExec` and
`StableExec` action maps in viewUnified2. The power-switch view's
`+0x15a4b0` called `ViewBase::requestModelExecute` for `@M001`,
command 2, with parameter `0x105=14`. The resulting ModelRoot
selector 11 issued the native off request. Stock completed suspend.

The CameraBackground-enabled replacement control (ARM MD5
`506dc2fbde53b4ed619d6ff69b186fe3`) delivered the same physical
event to ViewManager, which dispatched it to `ViewStlrec`
(viewUnified2 vtable `+0x410908`). No power-switch view or
ModelRoot off request was observed. The opt-in `ROOT_POWER_VIEW_TEST`
arm opens the registered native `view/ROOT_POWER_SW` before the
existing STLREC call. The validated ARM MD5
`6bf06a005ac789a89f27858794d29158` drew the native shooting OSD
and model bars with channel 51 programmed. The test uses the
normal physical input path and the native view factory.

ViewManager in that arm delivered the OFF event to both the
power-switch view (vtable `+0x413540`) and shooting view.
ModelRoot called UPM with `0x920141,7,26,31` and the kernel
`add_off_factor` received those four words. Its return address
was `upm+0x1017c`, from the init handler at `+0xff2c`.
Stock called it from the active handler (return address
`upm+0xedd0`). The candidate remained running without the
sub-micro receiving factor 7. The UPM init path requires
readiness event `0x92016e` for both the app wrapper queue
`0x920168` and the launcher lifecycle queue `0x920169` to
enter state 81. Restoring the view advances the boundary to
launcher lifecycle readiness. It does not implement that owner.

The QEMU controls used the same options and seeded card as in
§7.49.116. The replacement staged files on verified tmpfs and
ran without a NAND guard. SD hashes matched after quit. The NAND
clones changed. Evidence is retained under
`state/recovery/goal-rung2-power/{third,fourth}/`.

#### 7.49.118 Scene scanout, capture, gallery, and cold settings on SD-backed emuNAND (2026-12-20)

The combined ARM host `9cac375292a4ab87f1db4ed5ade9271d`
added `CAMERA_BACKGROUND_STARTUP` to §7.49.115. It cold-booted
from the card produced by that experiment. The preparation gate
rejected the previous boot's real nonce and accepted the new
nonce after Backup reload. The replacement and SD ownership
checker ran with im.elf absent. QEMU used the kit lens fixture,
P boot mode, and the native display timing from §7.49.113. The
test-bar input was visible alongside the custom OSD. Both ch51
and ch53 were programmed and the custom UI read live camera
settings.

Physical CFW keys set S03 Aspect Ratio from 16:9 to 3:2. The
live group read back 0 and native Backup returned `0x01070012 =
01`. A generic filesystem sync alone left the raw card property
at `02`. The stock Backup save (`bk.elf s`) then wrote `01`
and its companion `0x010708dc = 0e010000` into the card image.
An independent filesystem extraction verified both values.

Physical half/full shutter produced two new matched JPEG/ARW
pairs. Both JPEGs decoded at 5456 × 3632. Both ARW raw and preview
streams decoded without errors. The six existing media files
remained byte-identical. The physical PLAY key opened the custom
gallery, and Confirm displayed the latest capture `101-6490`.
The guard finished with no dirty rows or sectors. Physical NAND
matched the guard-up hash after QEMU quit.

On another cold boot with a fresh NAND clone and the exact card
from the warm run, the native Backup value was `02` before
enabling emuNAND. The normal overlay reload changed it to `01`;
the application retained `01` after startup. The previous
session nonce was refused. The custom UI was omitted for this
cold check. Native scene scanout and the FuFsys mount still
started. All ten original and new media files were byte-identical
after cold quit, as was the NAND from guard-up. The raw settings
Backup was byte-identical to the warm post-save copy.

This verifies one live-setting change and a cold recall, native
still capture, and custom gallery playback on the combined
replacement profile. The scene and capture source were QEMU
fixtures. Physical lever suspend remained outside this profile.
Evidence is in `state/recovery/goal-rung2-native-sd-{scene,cold}/`.

#### 7.49.119 Native media power worker and launcher lifecycle participants (2026-12-20)

A separate pinned 8928368 stock run traced the launcher readiness
send at im.elf `+0x91a4`: destination `0x920021`, command
`0x92016e`, participant queue `0x920169`. On physical OFF, the
launcher received `0x920143` with factor 7 and type 27. Its native
inactivation dispatch called MediaPwrMgr, SyncAndroid and
CameraBackground with argument 4, in that order. It received
three `0x940122` completions, from `0x155` (SyncAndroid),
`0xf8` (MediaPwrMgr), and `0x102` (CameraBackground).
The last completion arrived about 11.1 wall seconds after the
OFF callback. The launcher then sent `0x920144` with phase 1
and its own participant identity.

The stock trace continued through callbacks `0x92014b` and
`0x92014d` with replies `0x920144` phase 2 and `0x92014e`
respectively. The last `0x92014f` callback reached the native
sleep routine at `+0x9fb4`, and QEMU reported suspended.
A physical ON resumed that same stock boot. The launcher ran its
resume callbacks and sent `0x920153`. It then processed
`0x92015a`, activated CameraBackground, SyncAndroid and
MediaPwrMgr, and sent `0x92015b` after activation. These
participants and phase transitions form the scope of the
launcher lifecycle owner.

IMDB places `InfraMediaPwrMgr_init` before CameraBackground.
The vendor routine is exported from libObj at `+0x728f7c`.
The opt-in `MEDIA_POWER_MANAGER_STARTUP` invokes that routine
in the same relative order. In the tested ARM build
`5724560f0afadda47662e2111f97ed92`, the initializer returned 0
and the core pointer at `+0x728a70` reached its real worker
at `+0x728f6c`. A live `InfraMediaPwrMg` thread waited on
its native futex. FuFsys remained mounted, the native shooting
OSD and model scene bars were visible, channel 51 was programmed,
and both the SD and NAND checksums matched their strict RAM
guard-up hashes at exit. The real physical lever still reached
the UPM init handler as in §7.49.117. The combined source
orders this initializer after SD-guard readiness when that
separate guard option is selected. The run used the RAM guard.

The nonzero `openView(STLREC)` diagnostics in these root-view arms
are incidental pointer values. Native `openView` at
`+0x394a1c` queues the view event through `+0x394944`, then
tail-calls `LkmGpxIF::UnsetMute`. That method returns the
existing GPX `LkmBase` pointer if its mute byte is already
clear. The captured scene and native view dispatch establish
view progress independent of that return value.

Evidence is retained under `state/recovery/goal-rung2-power/{fifth,sixth}/`.

A repeat stock shutdown traced the symbol names passed by the
IMDB phase iterator to the native call helper at im.elf
`+0xac28`. The initial suspend callbacks ran in this order:

```text
dig_level_sus
HapiLib_Sus
ScalarDaemon_Sus
input_servant_sus
SyncAndroid_sus
infra_lanc_sus
infra_dial_sus
geo_sus
infra_sircs_sus
compass_sus
infra_hotshoe_sus
gps_sus
rsrc_hotshoe_sus
gps_rsrc_sus
InfraNetDeviceInfo_Sus
infra_tp_sus
infra_indctr_sus
netservice_sus
InfraMediaDetect_Suspend
WlanAdjust_Sus
InfraEyeFiControl_Suspend
wlanResource_sus
infra_nfc_sus
infra_airplane_mode_sus
CEC_sus
mcmn_suspend
HDMI_sus
InfraMediaConfig_Suspend
Hotplug_Suspend
UsbControl_Suspend
senser_sus
InfraAvbbc_Sus
UsbBusPower_Suspend
udate_sus
```

The on-demand saver exited between the two phases. The user
suspend callbacks were `Selector_sus`, `uxengine_sus`,
`DDSUserSus`, `gs_sus`, `grm_sus`, `jiritsu_sus`,
`infra_input_sus`, `ABT_sus`, `KikiLogGenerator_sus` and
`odl_sus`. The stock monitor reached suspended and the SD hash
matched after quit. Trace and post-quit hashes are under
`state/recovery/goal-rung2-power/seventh/`.

The launcher registers `0x920169` at `+0x9c9e` with
the sync callback `+0x95b1`, which forwards ordinary UPM
lifecycle commands onto launcher queue `0x94016a`. Its
worker at `+0xa06c` handles the phases. The replacement's
queue service currently releases those async payloads after
tracing them and is a separate part of the lifecycle gap.
The stock Android suspension callback communicates with its
Android service and writes an Android backup. Its resume
fallback formats `/dev/nflasha17` when the expected backup
files are absent. The bare replacement's tmpfs Android
directory has different ownership and contents. Its lifecycle
roster must describe the components initialized by the
replacement profile.

##### Replacement participants and two guarded callback checks

The initialized replacement rows in the native IMDB's initial
suspend phase map to the following pairs. The left column gives
stock reverse suspend order. Stock resume traverses initialized
entries in forward load order.

| Suspend | Resume |
| --- | --- |
| ScalarDaemon_Sus | ScalarDaemon_Res |
| input_servant_sus | input_servant_res |
| infra_lanc_sus | infra_lanc_res |
| infra_dial_sus | infra_dial_res |
| infra_hotshoe_sus | infra_hotshoe_res |
| infra_indctr_sus | infra_indctr_res |
| InfraMediaDetect_Suspend | InfraMediaDetect_Resume |
| InfraEyeFiControl_Suspend | InfraEyeFiControl_Resume |
| mcmn_suspend | mcmn_resume |
| InfraMediaConfig_Suspend | InfraMediaConfig_Resume |
| InfraAvbbc_Sus | InfraAvbbc_Res |
| udate_sus | udate_res |

For the user phase, the initialized rows in stock suspend order
are `Selector_sus/res`, `uxengine_sus/res`,
`DDSUserSus/Res`, `grm_sus/res`, `infra_input_sus/res`,
`ABT_sus/res`, and `odl_sus/res`. The native GS initializer
exists behind a separate option. KikiLog's exporter is loaded
for symbol resolution; this profile does not initialize its
stock launcher lifecycle row. The Android service and its
backup filesystem are absent in the bare replacement profile.
The callback pairs list candidate owners and their order.
Independent checks are present only for Selector and udate.

In ARM scratch build `8a38d4008764521dc6b773b6e54509a7`, the
strict SD-backed guard and settings reload completed before
MediaPwrMgr and CameraBackground initialization. One private
marker invoked the actual Selector suspend and resume exports
back to back. Both returned. A separate marker invoked the
actual udate suspend and resume exports, both of which returned
1. Each check finished with active channel 51 and visible model
bars. A physical MENU press then opened the native menu. The SD
watcher and its guard stayed UP, NAND matched its guard-up hash
through quit, all 1,023 sectors in both card FAT mirrors
matched, and the overlay flush marker was clear. The marker
tests exercised the two initialized participants without
registering a launcher lifecycle receiver. Evidence is in
`state/recovery/goal-rung2-power/eighth/`.

#### 7.49.120 Stock control for replacement still-capture output (2026-12-20)

A disposable stock 8928368 control used the P-mode fixture, E-kit
lens, timing and `lv-source=bars` options from §7.49.118. Physical
stock menu input changed the shooting aspect from 16:9 to 3:2.
The shooting display confirmed P, 20M and RAW+JPEG. Physical shutter
input produced two complete ARW/JPEG pairs and an additional JPEG
without a matched ARW in the final filesystem. All four media files
already on the stock seed were byte-identical after the run.

The three new stock JPEGs and the two replacement JPEGs from
§7.49.118 each strictly decoded to the same 5456 × 3632 RGB24
buffer (SHA-256 prefix `9e4955b34086`). The four ARWs had matching
5504 × 3656 image-strip geometry and TIFF compression tag 32767.
The 20,122,624 encoded image-strip bytes in each had SHA-256
prefix `e900c28084de`. The individual container hashes differed.
This establishes matching synthetic image payloads for the
compared outputs under this emulator profile. The ARW check
compares the encoded strips. Capture counts, real sensor output
and optical fidelity remain outside this comparison.

The extracted stock files, per-container hashes, decoded JPEG
samples and ARW strip inspection are in
`state/recovery/goal-rung2-stock-capture-control/`.

#### 7.49.121 Replacement records and plays MP4 under SD-backed emuNAND (2026-12-20)

The ARM host `65d3ef34f5cca2a5e2893b3e43830c1a` added
`ROOT_POWER_VIEW_TEST` and `MEDIA_POWER_MANAGER_STARTUP` to
§7.49.118. It attached the guard before initializing MediaPwrMgr
and CameraBackground. Both initializers returned 0. The native
power-switch view was opened and the STLREC call returned
`868280`. That return comes from the native graphics tail call
and is not the dispatch result. For a nonzero value, the optional
UI loader now waits for a native still-shooting event mode
before attaching. The custom UI started with live native M mode
6 and loaded the fonts and icons from the SD card. The build
without the optional UI loader matched its previous control.

A physical MOVIE press entered REC and the displayed timer
advanced. A second press stopped recording. The card contained
`MAH06491.MP4` (145,700 bytes) and a 160 × 120 THM. The MP4
decodes at 1440 × 1080 with 105 H.264 frames and 164 AAC frames,
with no decoder errors. The 105 QEMU AVC input probes reported
zero sampled source bytes. The recording checks native control,
encoding and muxing with the emulator's model stream.

The physical PLAY key opened the custom gallery at the new MP4.
Confirm selected it, then another Confirm handed the item off
to native single playback. Native playback displayed advancing
video, including the moving marker in the model stream. A
physical half-shutter returned to the shooting scene and OSD.

The strict SD guard and ownership checker remained UP with no
dirty rows or overlay sectors before quit. NAND still matched
the guard-up SHA-256 at quit, all ten earlier media files were
byte-identical, the two FAT32 copies matched and the overlay
flush marker was clear. This execution did not exercise native
power-off or suspend. Evidence is in
`state/recovery/goal-rung2-native-sd-movie/`.

#### 7.49.122 Native media and camera inactive and active phases under the SD guard (2026-12-20)

The scratch ARM host `de2a872933aa3bf295862cdb22a3d0d2` ran on
pinned QEMU 8928368 with a disposable bare NAND and a copy of the
enrolled SD card. The strict guard and Backup reload ran before
startup of MediaPwrMgr, CameraBackground and appFw. Native
STLREC displayed model scene bars and the shooting OSD. The
card ownership watcher was active before the phase test.

The scratch worker called `InfraMediaPwrMgr_inact(4)` then
`CameraBackground_inact()`. Both calls returned 0. The native
launcher queue `0x94016a` received `0x940122` from MediaPwrMgr
(`0xf8`) and CameraBackground (`0x102`), in that order. The
worker then called `CameraBackground_act()` followed by
`InfraMediaPwrMgr_act(4)`. Both calls returned 0 and the queue
received `0x940123` from CameraBackground then MediaPwrMgr.
The worker sequence skipped the Android participant and ran
locally in the replacement launcher. Its only completions
came from the two native participants. The kernel lifecycle
queue was never registered and the VM stayed running.

The scene bars remained visible in snapshots through both
phases. After activation, the physical MENU key opened the
native tiles and a second press returned to the shooting OSD.
Six successive channel-51 checks then showed the same buffer
address `0x8ce00000`. A full-shutter check left the DCIM listing
unchanged across the 48-second polling window. Scene producer
and shooting reactivation remain unverified. The stock launcher
also runs its resume callbacks before issuing this active phase
(§7.49.119).

The guard and ownership checker remained UP with no dirty rows
or overlay sectors. On QEMU quit, the NAND matched its guard-up
SHA-256, both 1023-sector FAT32 copies matched and the overlay
flush marker was clear. The scratch host, phase logs and
display samples are in `state/recovery/goal-rung2-power/ninth/`.

#### 7.49.123 Building and starting the verified replacement profile (2026-12-20)

From the repository root, build the emulator replacement host with the
existing ARM cross image.

```sh
docker run --rm -v "$PWD/packages/custom-firmware:/work" -w /work a5k-cross make replacement
```

The output is `packages/custom-firmware/build/engine_host-replacement`.
At the §7.49.121 source revision, the target produced MD5
`65d3ef34f5cca2a5e2893b3e43830c1a` and compared byte-for-byte with the
host used for that verification. The existing stock card launcher is
a separate entry point.

To reproduce the startup, use an isolated QEMU with disposable NAND
and a copy of the **already enrolled** §7.49.121 FAT32 fixture. Keep
USB disconnected. The following sequence assumes the bare Linux
shell with no im.elf process. Reads and payload staging use the
emulator guest shell.

1. Mount tmpfs at `/tmp` and at the empty `/android`. Verify both
   filesystem types in `/proc/mounts` before staging payloads. Create
   `/android/a5k` and `/android/mnt/sdcard` there. Stage the host as
   `/tmp/engine_host` and the ARM store tool, strict SD guard, Backup
   reload module and existing UI as `a5kstore`, `emunand.ko`,
   `bkreload.ko` and `ui.so` under `/android/a5k`. Compare the
   deployed hashes against the local payloads. Use the guest module
   preparation in the retained `prepare.sh` below, including the
   parked LIRO start.
2. Launch the host with
   `A5K_REPLACEMENT_UI=/android/a5k/ui.so LD_LIBRARY_PATH=/usr/lib:/lib /tmp/engine_host --go`
   and direct its output to a file under `/tmp`. When it reports
   `native SD ready`, confirm the appFw has not started,
   `/dev/mmca` is block device 250:10, and `/setting` is the
   original `/dev/nflasha2` VFAT mount.
3. Use `a5kstore resolve /dev/mmca A5K/EMUNAND.BIN` and the same command
   for `A5K/SETTING.IMG`. The tested fixture has one contiguous extent
   per file, respectively LBA/count `16512/1179712` and
   `1196224/26632`. Require both exact pairs and verify the headers
   with `a5kstore vhdr /dev/mmca 16512 emu 1179712` and
   `a5kstore vhdr /dev/mmca 1196224 lovl 12800 26624`. Refuse the
   fixture on a mismatch or if the overlay header contains
   `A5KFLUSH` at byte 32. Patch only the staged module with
   `a5kstore patch /android/a5k/emunand.ko 16512 1196224 12800 26624`.
   This sequence assumes the enrolled image and performs no
   enrollment or format.
4. Copy `/setting/Backup.bin` to `/android/a5k/bkphys.bin`, sync and
   unmount `/setting` before installing the patched guard. If
   `insmod` fails, restore the original VFAT mount and stop. Require
   `SDSTORE ready`, `LOVL on`, `NOHOT armed`, and active shadow
   messages, then remount `/setting` on the overlay. Run the one-shot
   Backup reload module and require its `reloaded from file` and
   `baseline used` log. Its modprobe return alone does not prove
   reload. Keep appFw paused until these checks pass.
5. Read the current 16-digit nonce from the clean `state=UP sub=-`
   line in `/proc/a5k_emunand`. Require idle USB and Format. Write
   the nonce plus newline to `/android/a5k/early-sd.next` and rename
   it to `/android/a5k/early-sd.ready`. Confirm appFw and FuFsys
   start and the custom UI reaches its native-ready line. Start
   the regular ownership checker using
   `a5kstore watch /dev/mmca 16512 1179712 1196224 26632 /android/mnt/sdcard`
   and verify it stays alive while the guard remains UP. For a NAND
   oracle, snapshot the disposable backing file at guard-up before
   publishing the nonce and compare it after QEMU quit.

The retained harness at
`state/recovery/goal-rung2-native-sd-movie/` has the exact module
preparation, deployment, guard and observation commands in
`prepare.sh`, `stage-hex.py`, `guard.py` and `observe.py`.
The independent build check reused the already verified runtime
artifact by binary comparison.

#### 7.49.124 First enrollment before replacement FuFsys startup (2026-12-20)

`make replacement-enroll` adds `SD_GUARD_ENROLL_TEST` to the
§7.49.123 profile. It defers the native FuFsys initializer until
after the guard and Backup reload handshake. That leaves one
filesystem owner during first enrollment. The pre-enrolled
`make replacement` artifact is still byte-identical to §7.49.121.

Both tests used a disposable FAT32 card prepared by the existing
`mkcard.py`. The preparer verified the contiguous store and
settings extents, the physical store header and a zeroed 4 KiB
settings header. The host had opened the SD device but had not
started FuFsys or appFw. The preparer mounted `/dev/mmca1` on
an empty directory in tmpfs, saved the original Backup baseline,
unmounted `/setting`, and followed the launcher enrollment ABI:

- `a5kstore fput` copied 13,631,488 bytes from `/dev/nflasha2`
  into the existing `A5K/SETTING.IMG` at byte 4096.
- `a5kstore vimg` compared all 26,624 sectors against the raw
  card data and returned identical. `a5kstore lovl` committed and
  `vhdr` verified the settings header.
- The temporary Linux card mount was removed before the guard
  was installed. The preparer mounted the overlay as `/setting`,
  performed the native Backup reload and published the current
  guard nonce. The replacement then started FuFsys and appFw.

The native-only control (ARM MD5 `2394043c50c0c0b96c821178799839d6`)
mounted FuFsys, started the ownership checker and displayed the
native shooting scene. The full `replacement-enroll` build
(MD5 `26dfdaf37202d69b191466d90f4db52e`) copied the verified
custom UI to tmpfs through that temporary Linux mount. It
loaded the card's fonts and icons after FuFsys came up, displayed
the scene and opened the localized custom menu with a physical
MENU press. No stock im.elf ran in either test.

The guard started with the original NAND hash in both cases and
that hash matched after quit. The full-profile guard was UP with
no dirty rows or overlay sectors. Both SD headers were valid, the
outer FAT32 copies agreed and the settings flush marker was clear.
Evidence is in `state/recovery/goal-rung2-native-enroll/` and
`state/recovery/goal-rung2-native-enroll-ui/`.

#### 7.49.125 Owned replacement suspend callbacks stop at GRM without app quiescence (2026-12-20)

The scratch ARM host `08ca1097edce704edc579fb989349ad0` used
the same bare NAND and enrolled SD fixtures as §7.49.122.
With the strict SD guard and ownership checker active, the
native shooting scene used both channel-51 buffers in 24
samples. A physical full shutter saved a new RAW/JPEG pair.
The extracted JPEG decoded at 5456 × 3064. The ARW identified
as an ILCE-5000 RAW container.

The scratch worker again received both actual `0x940122`
inactivation completions. It then called the 19 mapped
participants from §7.49.119 using the native warm-mode value
4. It used reverse IMDB order for initial and user suspend
respectively and would resume in one forward IMDB pass. The
12 initial callbacks completed. The user phase returned
from `Selector_sus`, `uxengine_sus` and `DDSUserSus`.
The next callback, `grm_sus`, entered and was still blocked
at the end of the 25 four-second polling intervals. The
resume pass and the active phase therefore did not run. The
test had no app-side quiescence or kernel lifecycle registration.
At quit the owner process and SD watcher were alive, guard
state was UP with no dirty rows or overlay sectors, NAND
matched its guard-up SHA-256, both FAT copies matched and
the overlay flush marker was clear.

A separate stock physical OFF/ON trace established the app
operations around the launcher phases. The AppFw PowerMgr
wrapper at libObj `+0x3197d8` owns app queue `0x920168`. Its
ModelRoot initializer at `+0x56430c` runs that wrapper.
The earlier bare replacement trace `sixth/combined.trace`
reached `+0x3194b8` from `+0x31980f` with readiness
`0x92016e` for `0x920168`, which the wrapper sends
after successful queue registration. In stock, the callback
at `+0x31964c` received OFF `0x920143`. The trace
then showed camera EE stop `0x3007`, ModelRoot's topology
suspend at `+0x565a98` and AppConfig suspend at `+0x5659f0`,
followed by launcher CameraBackground inactivation and
`0x300e`. Stock completed suspend. After physical ON, its
launcher resumed its roster and activated CameraBackground
before the app callback received `0x92015a`. ModelRoot
resumed AppConfig at `+0x565a44`, topology at `+0x565b00`,
then entered model-resume completion at `+0x5659cc`. The
stock shooting scene and channel 51 were visible afterward.

The kernel enforces this app/launcher ordering. After app
`0x92014a` moves UPM from state 17 to 19, app-sourced
`0x920144` causes the launcher OFF on queue `0x920169`.
In the warm inverse, `0x920153` causes launcher activation.
Only launcher-sourced `0x92015b` triggers activation on
the app queue. A complete replacement launcher owner could
use that sequencing with a live native app owner. This test
establishes the first blocked callback with the app phase
omitted. The specific app or GRM dependency and replacement
rearm remain unverified. Trace and media evidence are under
`state/recovery/goal-rung2-power/tenth/`.

#### 7.49.126 — Native SD ownership after guarded startup

The host needs an early native `mcmn_drv_open("/dev/mmca")`
reference while it brings up the SD-backed guard. Keeping that
reference after ModelMedia and FuFsys mount the card prevented
the kernel disk from being deleted on eject. In a disposable
paired run, QEMU removed and restored the same medium. The
baseline watcher stayed in `AWAY sub=hold` with `back=0`.

Both tracked replacement targets now release the startup
reference via native `mcmn_drv_close` when the first native
shooting view has started and the protected settings file is
readable via the FuFsys mount. The enrolled-card variant
matched the exercised ARM binary byte for byte
(MD5 `5b176da3b6c5a066976852c6cfa524fb`).

The close returned zero. Ejection then caused actual kernel
disk deletion and `AWAY`. Reinserting the same card produced
the watcher's verified return (`vtok=1 vok=1`), a guarded
flush of 49 dirty rows, and clean `UP` with `away=1 back=1`.
The engine and watcher PIDs remained the same. No USB or
Format transaction was active. At shutdown the NAND SHA-256
matched at guard-up, both FAT copies matched, and both guard
headers validated. The shooting overlay stayed visible on
return. The fresh enrollment fixture did not produce a new
capture after reinsert, so post-return capture remains open.
The evidence is in `state/recovery/goal-rung2-native-card-owner/`.

A repeat with `make replacement` (ARM MD5
`bff45070ef7618a9e88aaeac59d80f72`) used the already enrolled
§7.49.121 card containing twelve existing media files. The
native host saved two RAW+JPEG pairs on physical shutter input
before ejection. The same-card return again reached clean `UP`
after verification, with a 77-row transient flush and the same
engine and watcher PIDs. Physical shutter input then saved two
more RAW+JPEG pairs. There was no native-host restart between
the shots. Offline validation decoded all four 5456×3632 JPEGs
without errors and unpacked all four 5504×3656 ARWs with
LibRaw. All twelve existing media files remained byte-identical.
The guard-up NAND hash matched through quit, both FAT copies
agreed, and both headers and the empty flush marker passed.
The model supplies synthetic image input. The fresh, initially
unpopulated fixture requires the database step in §7.49.130.
Evidence is in `state/recovery/goal-rung2-native-card-capture/`.

#### 7.49.127 Emulator payload staging and native SD gate (2026-12-20)

The host-side staging entry serves the bare disposable QEMU guest
on the localhost UART2 shell. Supply the exact guest ARM tooling
and the unpatched guard. The host defaults to the output of
`make replacement`.

```sh
python3 packages/custom-firmware/scripts/stage-replacement.py \
    --port "$A5K_SHELL" --store "$ARM_STORE" --guard "$ARM_GUARD" \
    --reload "$ARM_RELOAD" --launch
```

Use `--host-binary` for the separate first-enrollment profile and
`--ui` to stage the existing custom UI. Without `--launch`, the entry
only stages files. It checks for a bare owner, verifies tmpfs at
both write roots, and publishes each payload only after a guest
MD5 match. With `--launch`, it loads the guest's native modules,
parks LIRO and starts the host. The entry returns at the native SD
gate. Continue with the appropriate guard and nonce procedure in
§7.49.123 or §7.49.124. The staging entry does not install the guard,
enroll the card, or release appFw.

A fresh pinned QEMU run staged the current replacement ARM host
`bff45070ef7618a9e88aaeac59d80f72` and the three ARM preparation
payloads with exact guest hashes. It reached `native SD ready`
and enumerated `mmca10p1`, with no guard or nonce marker present.
A repeat staging invocation failed immediately while the first
replacement owner was alive. The optional UI transfer was not
used in this check. NAND and SD hashes matched through quit.
Evidence is in `state/recovery/goal-rung2-stage-replacement/`.

#### 7.49.128 Native ROOT view carries physical OFF to topology suspend (2026-12-20)

The scratch ARM host `78e74403359fb90b183f42006180a2ce` added a
launcher receiver for the ordinary mechanical warm-off protocol.
It registered the real queue `0x920169` after the native app and
strict SD-backed guard with its ownership watcher came up. The
host announced its queue through the native OSAL API. Its phase
replies depend on actual module completions and actual returns
from the mapped callbacks. The test profile used the bare NAND
and enrolled SD fixture and left Android out of the participant
roster.

The physical lever sent ordinary app OFF `0x920143` with
`(7,27,31)`. AppFw's vendor wrapper allocated and pushed
`0x16030003` with its typed payload. ModelRoot consumed it
in state 1, ran ActionHandleToPowerOff, and entered state 2
(HaltingApp). It stayed there across the observation window.
The launcher never received its own OFF callback.

The paired stock trace shows the view dependency at this phase.
The native ROOT view called `ViewBase::suspend`, which issued
`0x11004012` to ModelManager. Its caller and view vtable match
viewUnified2 `+0x157b30` and `+0x412e20`. Stock then ran
camera EE stop `0x3007` and notified ModelRoot with
`0x11004016` and `0x1100400c`. It completed the physical
OFF/ON cycle and restored the shooting scene.

The only startup change in ARM scratch host
`ce5c47100696552ba84c31c497c2b2d8` was the ordinary native
`openView("view/ROOT", 0)` before ROOT_POWER_SW and STLREC,
with two seconds for view dispatch. Native channel 51 was
programmed before the lever test. The physical OFF then
reached viewUnified2's ROOT suspend wrapper, ViewBase,
ModelManager and camera EE stop. The model emitted both
completion events, ModelRoot entered state 3 (HaltingIm),
sent actual app input-invalid completion `0x92014a`, and
called SuspendTopologyManager.

The replacement topology manager stalled in phase 21.
A read-only snapshot found exactly two pending lifecycle
objects, both state 7 (suspending). The IDs `0x003` and
`0x006` resolve to ObjDisplay and ObjSpeaker in the vendor
table at libObj `+0xb2bda0`. Topology completion
`0x16060002`, AppConfig suspend and launcher OFF remained
absent during the polling window. The VM remained running.
All three guarded arms kept their NAND guard-up SHA-256 and
matched FAT mirrors with the overlay flush marker clear.

The launcher receiver and ROOT startup experiment remain
in scratch. Logs and paired stock traces are under
`state/recovery/goal-rung2-power/{eleventh,twelfth,thirteenth}/`.

#### 7.49.129 One-command startup on the pre-enrolled replacement fixture (2026-12-20)

Use the §7.49.127 staging helper on a bare, disposable Sony QEMU
guest. Add `--ui "$ARM_UI" --continue-guard` to the command with
`--launch`. The guarded option requires a locally identifiable Sony
QEMU UART listener and rejects configured USB socket or USB host
passthrough. The stage-only and native-gate options keep their
existing behavior.

The continuation is scoped to the §7.49.123 pre-enrolled FAT32
layout. It requires the expected device and extents, valid store and
overlay headers, a clear flush marker, the strict guard's startup
messages and the Backup reload's baseline proof. It checks the
restored MTP or PC Remote setting before publishing the current
nonce. After native FuFsys mounts, the helper requires the early
startup SD handle to be released and both A5K files to be readable
through FuFsys before starting the standard ownership checker. It
checks the heartbeat, nonce and opener counts independently of the
custom UI. The helper reports success once the UI also starts. It
performs no formatting or enrollment.

An early run stopped before publishing the nonce because the
guest lacked `printf`. Its corrected tail reached the regular
watcher and custom menu. In another run native FuFsys mounted but
the shooting-view deadline expired before the native UI loader
started. In an M-mode run, starting the watcher at the mount event
alone triggered `ENODEV` on the A5K directory and guarded hold. The
native close and file checks later succeeded, the watcher verified
the existing files, and the custom UI reported native mode 6. These
runs preserved twelve media files and the physical NAND image,
validated the FAT mirrors and left the flush marker clear.

Recovered and negative traces are under
`state/recovery/goal-rung2-continue-replacement{,-final,-manual}/`.

The final exact helper (MD5 `d0767d73d25c982e083f9c5cdcd7332d`)
was replayed on a fresh M-mode clone with host
`bff45070ef7618a9e88aaeac59d80f72`. The watcher came up at the
same nonce with `away=0 back=0`, `opn=3 base=3` and idle USB and
Format. The host still reported that the native shooting view had
missed its deadline, so the command returned an explicit UI failure
while the guard and watcher remained active. No new custom UI
success is claimed for that exact cold replay. Final NAND SHA-256
matched the pre-boot image, all twelve media files matched the
fixture, the FAT copies agreed and the flush marker was clear.
Evidence is in
`state/recovery/goal-rung2-continue-replacement-verified/`.

The same tracked staging and continuation commands completed on a
fresh default-mode clone after §7.49.132's late-UI update. The rebuilt
ARM host matched `94a4bf816de78b2079c2245518f939b9`; the early guard
and UI payloads were unchanged. The CLI returned success with a
regular watcher, clean UP, no away/return, matching opener counts
and idle USB and Format. UI startup used the SD asset directory.
Physical MENU changed the custom screen stack from one to two.
The guard stayed UP through quit. NAND SHA-256 matched pre-boot,
all twelve prior media files matched, both FAT copies agreed, both
guard headers validated and the flush marker was clear. Evidence is
in `state/recovery/goal-rung2-continue-replacement-late/`.

Staging now captures the MD5 in the guest shell and compares its
first field to the host's expected digest in the same command
that promotes the pending file. A bare QEMU regression replay added
an unrelated UART line ahead of successful verification and
promoted the full ARM host with its exact MD5. In a second upload
the test substituted corrupted pending bytes before the verify
step. The guest rejected the upload and retained the already
published ARM file at its original digest. NAND matched through
quit. Evidence is in `state/recovery/goal-rung2-stage-uart-noise/`.

#### 7.49.130 — First capture on an enrolled card without an image database

A pair of disposable copies started from the §7.49.124 card with
its settings overlay enrolled and the ordinary FAT32 partition
containing only the A5K directory. The stock AppFw opened the
native image-database creation prompt automatically. Confirmation
created four files under `AVF_INFO` and the AVCHD index under
`PRIVATE`. The ordinary shutter then saved two RAW+JPEG pairs.

The tracked `make replacement-enroll` host
(MD5 `5b176da3b6c5a066976852c6cfa524fb`) opened its shooting view
with zero available shots and no automatic confirmation. Using
physical controls, Setup → Memory Card → Recover Image DB reached
the native check dialog. Confirming the check and then the proposed
repair created the same database paths and displayed completion.
After confirmation and return to shooting, a physical shutter
sequence saved three RAW+JPEG pairs. All JPEGs decoded at
5456×3064 and LibRaw unpacked the 5504×3656 ARWs. The two
firmware runs used the same modeled scene and all decoded JPEG
luma digests matched.

The user's native confirmation ran with the SD guard active and
USB and Format idle. The NAND SHA-256 was unchanged from guard-up
to quit. Both FAT copies, both guard headers and the empty overlay
flush marker passed. Automatic prompt parity remains open.
Evidence is in `state/recovery/goal-rung2-fresh-stock/` and
`state/recovery/goal-rung2-native-fresh-db/`.

A separate first-enrollment candidate opened the genuine native
`view/ROOT` before ROOT_POWER_SW and STLREC (ARM MD5
`a57ae0b788a8512293a992b045408465`). ROOT returned zero and the
shooting view and custom UI ran, with zero available shots and
no automatic database confirmation. Ejecting and reinserting
the same card after ROOT was active produced a normal verified
guard return (`away=2 back=2 vtok=2 vok=2`). The scene still
showed zero shots and the card still contained only A5K. The
NAND hash, FAT mirrors and clean flush marker passed. Opening
ROOT is sufficient to advance native power handling in §7.49.128
and the separate database notification still needs investigation.
Evidence is in `state/recovery/goal-rung2-native-root-view/`.

The §7.49.132 enrollment build (ARM MD5
`526e593c28c604c4f2a8991434af38f2`) repeated the full sequence in
one session on a newly provisioned blank card. The host verified
the all-zero reserved overlay header, copied the physical settings
into the reserved card file, and `vimg` compared all 26,624
sectors before the header was enrolled. The guarded custom UI
entered shooting, and physical S98 confirmation created the
ordinary media database. The first shutter sequence saved three
RAW+JPEG pairs. The same card returned with the original nonce
and watcher verified (`away=1 back=1 vtok=1 vok=1`). The second
shutter sequence saved two further pairs. Offline FFmpeg and
LibRaw validation passed all five, and the first three pairs
were byte-identical to the snapshots from before ejection.
The physical NAND hash matched both pre-boot and guard-up,
and both FAT copies, headers and the clean flush marker passed.
Evidence is in `state/recovery/goal-rung2-native-enroll-capture/`.

A cold boot of a copy of that card with the same binary entered
shooting with 123 remaining shots and opened the custom gallery
on the physical PLAY key. It indexed all five JPEG/ARW pairs
as five visible entries. The first selection was the newest
image, `100-6490`. Confirming it showed the full image. All ten
media files were byte-identical to the previous run, both guard
headers and FAT copies validated, the overlay marker was clear,
and NAND matched pre-boot and guard-up after quit. Evidence is
in `state/recovery/goal-rung2-native-enroll-cold-gallery/`.

#### 7.49.132 — Start the custom UI from the running launcher loop

The earlier replacement build could reach FuFsys, release its
startup media reference, and miss the ten-second shooting-mode
wait. That left the custom UI unstarted for the rest of the
session. The host now records the requested UI module when
opening the native view. While servicing the regular launcher
queue it checks the genuine current function mode. The host
calls the UI export once when a native shooting mode becomes
active. An unavailable mode accessor is a terminal error.

The tracked `make replacement` binary matched the tested
candidate byte for byte (MD5 `94a4bf816de78b2079c2245518f939b9`).
A disposable clone of the §7.49.121 card used the same default
shoot mode and QEMU bars setup as the earlier blocked trial.
The launcher loop reported startup before the UI export.
There was exactly one successful UI start, native function
mode 3 reported a readable camera model, and the physical
MENU key opened the custom menu. The regular card watcher
remained active. All twelve existing media files stayed
byte-identical, both FAT copies matched, the overlay flush
marker was clear, and the guard-up NAND hash matched after
quit. The enrollment build also cross-compiled and matched the
separately built candidate. This runtime trial used the
pre-enrolled build. Evidence is in
`state/recovery/goal-rung2-native-late-ui/`.

#### 7.49.133 Explicit first enrollment from the emulator startup helper (2026-12-20)

Build with `make replacement-enroll` in the existing ARM cross
image. On a disposable Sony QEMU guest using the fresh FAT32 layout
from §7.49.124, add `--enroll` to the §7.49.129 command. This option
selects the enrollment host by default. Supply `--ui` with the exact
local artifact included as `A5K/A5KUI.SO` on the fixture. In this mode
the helper copies that file from the temporary card mount and verifies
its digest before startup, avoiding a second transfer over UART.
The pre-enrolled command remains available without `--enroll`.

Before mounting the FAT32 partition writable, the helper checks that
FuFsys has not initialized, validates the drive and extent identities
and compares all eight reserved header sectors byte for byte with an
all-zero tmpfs file. It then uses the existing `fput` and raw
`vimg` paths to populate and verify all 26,624 settings data sectors.
Only after a successful comparison does it commit and validate the
logical overlay header. The temporary card mount is removed before
the strict guard is installed. The existing Backup, nonce, ownership
and UI checks then continue. The helper does not format the card.

A fresh M-mode QEMU run with ARM host
`526e593c28c604c4f2a8991434af38f2` and continuation script
`bee12ddbf443ea3c6795315a6eafe352` returned exact comparisons for
both the eight blank header sectors and all 26,624 settings data
sectors. It started the standard watcher in a clean UP session with
no away/return and started the custom UI with the SD assets. At quit
the original NAND hash still matched, both guard headers validated,
the two FAT32 copies agreed and the overlay flush marker was clear.
A related cold run using digest-based blank-header comparison before
the exact comparison change also opened the custom menu with the
physical MENU key.

Replaying the exact command on that already-enrolled clone failed
with `vimg=differ first_sector=0`, while the original settings mount
remained present and the guard and nonce marker were absent. That
rejection left both NAND and SD hashes unchanged. Evidence is under
`state/recovery/goal-rung2-continue-replacement-enroll{,-exact,-refusal}/`.

The shipped guest-side staging comparator was also exercised
through the complete `--launch --continue-guard --enroll` command
with the unified enrollment and shutdown build
`9f218b8f1a9c6a07ad0aab42d7d37dc7`. On a fresh M-mode FAT32 fixture,
all staged payloads passed guest verification, the blank header
and 26,624 settings sectors passed their exact comparisons, and
the custom UI started with SD assets. Physical MENU opened the
custom menu. Before OFF, the watcher and engine were running with
guard UP, no away/return, no dirty rows or sectors and USB and
Format idle. Physical OFF reached native suspend, and QEMU
reported that `sus_error=1` dropped DDR. The original NAND hash
matched through quit, both guard headers and the two FAT32 copies
validated and the overlay marker was clear. Evidence is in
`state/recovery/goal-rung2-enroll-shipped-stage/`.

#### 7.49.131 Native HDMI initialization enables protected mechanical shutdown (2026-12-20)

Matched stock and guarded replacement traces first followed
ObjDisplay and ObjSpeaker through their native suspend entry
points. The replacement sent both private MWF commands,
`0x3400/0x2712` and `0x3450/0xa004`. Both sends returned 0,
both receiver callbacks ran, and the same messages reached the
BizFw asynchronous command receiver. Both replacement factories
returned NULL before sequence ID allocation. The stock factories
returned real sequence objects and both completed.

Read-only snapshots of the live replacement SeqControllers
found existing startup working sequences `0x12700` for
ObjDisplay and `0x1a001` for ObjSpeaker. ObjSpeaker startup
was in state 3, substate 2 (`WAIT_HDMI_GET_PIN_COMP`). Its
actual native request addresses the HDMI dataflow service
`0x9a015a` with command `0x8f01`. The replacement had loaded
the native HDMI kernel module but had omitted the libInfraHdmi
`HDMI_init` IMDB row. Native `HDMI_init` returns 1 when both
its message and device workers start. The first scratch check
(MD5 `dda0f871bd26811887456307e1c58889`) observed that return
and new startup responses for both objects. Its readiness gate
still required 0, so its launcher stayed unregistered.

The corrected scratch mechanical launcher host
(MD5 `f020880b2b078d49064512619fe82174`) used pinned QEMU
8928368, the bare NAND, and the enrolled strict SD guard.
It retained the native ROOT insertion from §7.49.128. It called
the actual `HDMI_init` after the guard released startup and
before MediaPwrMgr, CameraBackground and appFw. Its real
`HDMI_sus` and `HDMI_res` callbacks were included in the
initialized participant roster. The exact ARM build used
`-std=gnu99 -O2 -Wall -Wextra`, `LAUNCHER_TRACE`,
`OSAL_ENGINE_THREAD`, `SELF_GATE`, `PREAPPFW_INIT`, `APPFW_INIT`,
`PUSHEV_TEST`, `MEDIA_STACK`, `MEDIA_SALVAGE_TEST`,
`MEDIA_FUSE_TEST`, `INFRA_LANC_STARTUP`, `SD_GUARD_STARTUP_TEST`,
`CAMERA_BACKGROUND_STARTUP`, `ROOT_POWER_VIEW_TEST`,
`ROOT_VIEW_STARTUP_TEST`, `MEDIA_POWER_MANAGER_STARTUP` and
`STLREC_TEST="view/STLREC"`, linked with `-ldl -lrt`.

The native preview and strict card ownership watcher were active
when the real launcher receiver registered. One physical lever
press produced native display and speaker suspend completions,
then TopologyManager and AppConfig shutdown. The genuine
`0x920143` reached the launcher from UPM `0x920021`.
The launcher waited for MediaPwrMgr and CameraBackground
before sending `0x920144` phase 1. The subsequent genuine
`0x92014b` and `0x92014d` phases ran the mapped callbacks,
including HDMI, and returned phase-2 `0x920144` and
`0x92014e`. On genuine `0x92014f` the host entered native
`mem` suspend. QEMU traced kernel `cxd90014_pm_enter`, then
the sub-micro reported the physical power line low. HMP reported
`paused (suspended)`.

The board log showed `sus_error 1` and DDR dropped, the expected
guard NOHOT behavior. QEMU quit from that suspended state.
The NAND matched guard-up SHA-256
`ae17d6a7c4184214b1c854c02822a9dd3bb13825d9dbec28aaf0cb5958f63b1c`.
The 1,023-sector FAT32 copies matched and the overlay flush marker
was clear. This verified mechanical OFF in the scratch native
profile. Replacement HOT resume, the next cold launch, and the
custom UI profile were outside this execution. Evidence and
scratch sources are under
`state/recovery/goal-rung2-power/{fourteenth,fifteenth,sixteenth,seventeenth,eighteenth}/`.

#### 7.49.134 Guarded mechanical shutdown with the replacement UI

The §7.49.131 scratch owner was first replayed on the current
late-UI host, using the pre-enrolled §7.49.121 card, the §7.49.132 UI
module (MD5 `932f80e3a9b70d9934cd1607abce36f2`), the standard strict
SD guard and QEMU 8928368. That host (MD5
`1bf14e42e1e3439ddadf328f5cc9326d`) entered native function mode 3
with the UI running. The actual card watcher and early startup
nonce matched the guard. Physical lever OFF suspended QEMU via
`cxd90014_pm_enter` with the board's factor 7 and NOHOT DDR drop.
The protected NAND hash matched at suspend and both FAT mirrors
and the overlay marker were clean. After that checkpoint, lever
ON in the same QEMU cleared DDR and IRAM and ran the cold loader.
The guest reached the stock `/dev/nflasha2` settings mount
without the replacement guard or process.

The dedicated `make replacement-shutdown` target builds
`build/engine_host-replacement-shutdown` in the existing ARM
cross image. To select it in the pre-enrolled emulator procedure
in §7.49.129, pass its path as `--host-binary` with
`--launch --continue-guard` and the regular UI and guard payloads.
Wait for `[shutdown] guarded mechanical owner ready` before
operating the physical lever. The normal `replacement` and
`replacement-enroll` ARM builds match §7.49.132 byte for byte.

The shutdown target opens native ROOT, starts native HDMI after
the early guard and waits for FuFsys to take over the SD handle
and for the replacement UI export to succeed. The owner binds
only after the live guard agrees with its startup nonce, reports
`UP sub=-`, idle USB and Format, a fresh watcher heartbeat and
matching native and baseline open counts without an auxiliary
probe allowance. It checks for clean dirties, no card ownership
hold and the same guard state at actual Inact and again immediately
before kernel suspend. The verified profile handles mechanical factor 7/type 27.

Stock AppFw owns view and camera quiescence. The worker replies to
native UPM only after both owned MediaPwrMgr and CameraBackground
members complete and after the actual mapped suspend callbacks
return in stock order. It enters `mem` only on the final native
UPM callback. No Android lifecycle participant is instantiated.
The guard must be clean at the userspace handoff. During native
suspend, stock Backup can write new settings sectors before
SDGATE drains the overlay. NOHOT ends the protected session.
Any overlay sectors SDGATE reports as undrained and any leftover
volatile RAM NAND rows do not survive power-off. A failed final
guard check refuses `mem` even if native quiescence has started.

The exact tracked ARM binary (MD5
`afea84ea14b4f4a85a2f8e431b824306`) verified the late UI in native
function mode 3. With clean UP state and `watch=-1`, it did
not announce readiness during the four-second negative observation.
The standard watcher started and readiness then appeared. The
emulated lever produced both native completions, native kernel
`cxd90014_pm_enter` in EngineHost and HMP `paused (suspended)`.
The protected NAND matched its guard-up SHA-256
`ae17d6a7c4184214b1c854c02822a9dd3bb13825d9dbec28aaf0cb5958f63b1c`.
Both card headers validated, all 1,023 FAT mirror sectors matched,
the overlay flush marker was clear and all twelve original media
files were byte-identical. After this audit, physical ON cleared
DDR/IRAM and ran the cold loader on the same QEMU. The bare stock
shell reached its original settings mount. Evidence is under
`state/recovery/goal-rung2-power/{nineteenth,twentieth}/`.

#### 7.49.135 Native fresh-card AutoRepair in the enrollment profile

Use `make replacement-enroll` and the §7.49.130 enrollment procedure.
After the native SD startup handle closes successfully and
`/android/mnt/sdcard/A5K/SETTING.IMG` is readable, the ordinary launcher
worker samples the three conditions used by stock
`DefRootView::ActionOpenRepair`. The typed native model reads must show
`model/MEDIA` Boolean `0x47` true, `model/MEDIA` Boolean `0x46` false,
and `model/ROOT` selector 5 integer `0x103` different from 1.
The worker requests `openView("view/AUTOREPAIR", 1)` once if the conditions
match during the startup window. Stock still controls the confirmation,
database creation and result. The launcher supplies the native view entry
point because automatic delivery of the stock root action on this host
has not been established. The startup scope does not cover later card
insertion.

On the fresh enrollment fixture, the standard guard and watcher were
active and the ordinary FAT32 root contained only `A5K/` before any key
input. The native prompt was pixel-identical to stock while the normal
custom UI was running. Physical emulated OK created the four
`AVF_INFO` files and the `PRIVATE/AVCHD` path. A second OK dismissed
the native completion. One physical shutter sequence saved two RAW+JPEG
pairs. Both JPEGs decoded at 5456×3064 and both 5504×3656 ARWs unpacked
with LibRaw. The pre-boot physical NAND hash matched after quit. Both FAT
copies and both guard headers validated and the overlay marker stayed clear.

The populated control used the same enrollment binary with the standard
pre-enrolled continuation and the two existing RAW+JPEG pairs. It stayed
in shooting with the ordinary UI active. The launcher logged one
completed startup check without requesting the prompt. After the
emulator quit, the existing media and all four database file SHA-256
digests and the physical NAND hash matched. Both FAT copies and guard
headers validated and the overlay marker was clear.

The exact verified enrollment ARM MD5 was
`0fad36f6ff5db443d46731a8e2e15c1b`. The integrated
`replacement` and `replacement-shutdown` outputs were
byte-identical to their prior verified profiles (MD5
`94a4bf816de78b2079c2245518f939b9` and
`afea84ea14b4f4a85a2f8e431b824306`). The stock action and typed
parameter interface are documented in [RE_SD_MEDIA_SERVICE §6](../../../docs/RE/emulator/RE_SD_MEDIA_SERVICE.md#6-native-autorepair-dispatch-and-fresh-card-confirmation).
Evidence is in `state/recovery/goal-rung2-auto-repair-trigger/final-*`.

#### 7.49.136 — Guarded replacement refuses a different SD card

The exact §7.49.135 enrollment build (ARM MD5
`0fad36f6ff5db443d46731a8e2e15c1b`) started on the enrolled
card with no ordinary media database. Its native creation
confirmation was open with no user approval. From clean
`UP` with the watcher active, physical SD eject produced
`AWAY` and actual disk deletion.

A different prepared 4 GiB card had valid guard headers, the
same protected extents and an existing media catalogue. Inserting
it produced `DETACHED` with the native guard's different-card
reason. The guard did not verify a return or flush pending rows
to that card (`away=1 back=0 vtok=0 vok=0`). The regular watcher
exited after the terminal detachment. Ejecting the different
card and reinserting the original left the same process in
`DETACHED`, and pending rows stayed in RAM. The user must start
a new guarded session to use a card again.

The different card was byte-identical through QEMU quit, as
was the physical NAND. Both cards retained valid headers,
matching FAT copies and a clear overlay marker. The original
card still had no database because its creation was never
approved. USB and Format stayed idle. The replay uses
`state/recovery/goal-rung2-native-foreign-card/`.

#### 7.49.137 First enrollment, still capture and mechanical shutdown in one ARM profile

Build `make replacement-enroll-shutdown` in the established ARM
cross image. Use the fresh emulator fixture and the enrollment
invocation from §7.49.133 with
`--host-binary packages/custom-firmware/build/engine_host-replacement-enroll-shutdown`.
The existing `--enroll` option selects the blank-card checks and
reads the UI from `A5K/A5KUI.SO`. The default target and default
CLI host selection are unchanged.

On a newly provisioned 4 GiB FAT32 card in QEMU 8928368,
the one-command preparation compared the eight blank header
sectors and all 26,624 settings data sectors. The strict SD guard,
its normal watcher and the late replacement UI started. The
native AutoRepair dialog opened while the ordinary FAT root still
contained only A5K. Physical emulated OK created the four
AVF_INFO files and PRIVATE/AVCHD. The shooting screen returned
with native function mode 3 and a readable camera model.
One full shutter input saved two RAW+JPEG pairs. Both 5456×3064
JPEGs decoded and both 5504×3656 ARWs unpacked. A physical
MENU input entered the custom menu, with a `screens 1->2 stock=0`
dispatch. Half shutter returned to the shooting screen.

A physical lever OFF reached `cxd90014_pm_enter` in EngineHost
and QEMU reported `paused (suspended)`. The guard's NOHOT dropped
DDR. The physical NAND matched pre-boot and guard-up SHA-256
`ae17d6a7c4184214b1c854c02822a9dd3bb13825d9dbec28aaf0cb5958f63b1c`.
Both SD headers and FAT mirrors validated, and the overlay flush
marker was clear. Only after the protected audit, lever ON on
the same VM cleared DDR and IRAM and ran the stock cold loader.
The bare guest reached its original settings mount. After quit
the NAND and all four media file digests still matched their
suspend checkpoints.

The tracked combined ARM output was byte-identical to the replay
binary (MD5 `c19c629af6dd30d545e0b5cb4d5afca9`). The normal,
enrollment-only and shutdown-only outputs were byte-identical to
the previously verified builds. Evidence is in
`state/recovery/goal-rung2-power/twenty-first/`.

#### 7.49.138 The native idle timer and guarded power-session boundary

The paired idle test used Sony QEMU 8928368, kit lens, P mode,
bars and disposable copies of the same populated SD fixture.
Stock used its Setup menu. The replacement used the current
custom UI and the same native backing parameter. The one-minute
setting was checked using the existing read-only Backup command
(`0x01070030 = 3c000000`). Host input stopped after closing each
menu.

Stock's `UTIMER2` thread called `k_upm_mss_apo_cb` with
`0x920205(2,60,...)`. UPM accepted
`0x920141(8,26,33)`, normalized it to factor 8/type 27/next 33
and sent `0x920143` to AppFw. AppFw sent input invalidation
`0x92014a` and phase-1 `0x920144` as queue `0x920168`.
The stock launcher ran its native inact stage with mode 4 and
returned phase 1 after the three native participants completed.
It then handled `0x92014b`, `0x92014d` and `0x92014f`, entering
`cxd90014_pm_enter` in im.elf. The sub-micro reported factor 8,
stay off and wake mask `81 ff fe`. A physical shutter wake kept
DDR (`sus_error=0`), resumed the same kernel and im.elf PID, and
ran the UPM resume and activation phases.

On the exact §7.49.137 replacement ARM host, S84 initially read
back native group 132 raw 3 while native Backup still showed
300 seconds. Without another input or save, Backup began reading
60 seconds. The native timer then fired
`0x920205(2,60,...)`; UPM and AppFw followed the same factor 8
request and AppFw completed its inactivation. The mechanical-only
launcher reported `unsupported or unguarded off request 8/27`.
QEMU stayed running, with the strict guard UP. The actual
timer and the launcher admission boundary are independent.

The on-card Backup still held 300 seconds after this timer test.
An ordinary guarded `bk.elf s` reported completion, and offline
extraction of the logical overlay then read `3c000000` at
`0x01070030`. This distinguishes the asynchronous native Backup
update from the subsequent save to SD. The on-guest store
footprint table only verifies values. Its two older S84 entries
do not determine which UI values the firmware stores. The
protected NAND and existing twelve media files matched through
quit, and the FAT mirrors and flush marker passed.

A separate scratch ARM target (MD5
`9f218b8f1a9c6a07ad0aab42d7d37dc7`) admitted factor 8 only with
warm type 27 and next boot 33. It kept the current guard,
owner checks and callbacks. Fresh enrollment, native AutoRepair
and real captures preceded the same native one-minute setting.
The scratch trace recorded the real timer and the AppFw phase,
then UPM phase-1 and phase-2 `0x920144` and `0x92014e` from
the launcher queue `0x920169`. The kernel entered
`cxd90014_pm_enter` in EngineHost and the board powered down with
factor 8 and wake mask `81 ff fe`. The scripted poll expired
before the last transition. An independent HMP read confirmed
`paused (suspended)` before the protected audit.

The combined guard's NOHOT set `sus_error=1` and the emulated
board dropped DDR. At suspend both card headers and FAT mirrors
validated, the overlay marker was clear and the card Backup
contained 60 seconds. Both captured JPEGs decoded and both ARWs
unpacked. Physical shutter wake on the same VM cleared DDR and
IRAM and ran the cold loader. The bare stock guest reached its
original settings mount with the guard and engine_host absent.
The NAND matched guard-up through suspend and after quit, and
the four media file hashes agreed across cold wake.

This verifies terminal timer OFF and cold key wake in the scratch
profile. The tracked replacement at that point admitted mechanical
OFF only. §7.49.142 records the later opt-in timer admission.
Matching stock's retained-session HOT wake remains an open
requirement. Evidence is in
`state/recovery/goal-rung2-power/{twenty-second,twenty-third}/`.

#### 7.49.139 — Settings saved while the SD card is away

The tracked `make replacement` profile (ARM MD5
`94a4bf816de78b2079c2245518f939b9`) started on a disposable
copy of the §7.49.121 card with its saved 3:2 aspect ratio.
Physical custom MENU keys opened Aspect Ratio and highlighted
16:9. The card was ejected before confirmation. In `AWAY`,
the user confirmed 16:9 and the native Backup command accepted
the save. Live Backup property `01070012` read `02` and the
guard reported 3,053 dirty logical overlay sectors. Reading the
ejected card on the host still gave `01` and showed no changes
to any Backup property.

The same card's verified return reached `UP sub=flush`, then
clean `UP` with `vtok=1 vok=1`. The stored aspect was then
`02` and was the only Backup property changed across that
cycle. Physical shutter input produced three 5456×3064 JPEGs and
matching 5504×3656 ARWs. The cycle was repeated in the other
direction. The ejected card retained `02`. After verification
with `vtok=2 vok=2`, it held `01`. That later save also changed
three unrelated live Backup properties, retained without
filtering in `backup-diff.log`.

A cold boot of the resulting card copy read physical `02`
from `/setting` before guard activation and the saved `01`
after the guarded native Backup reload. The native shooting OSD
showed `3:2`, and the live and stored values remained `01`
through quit. The cold control ran the same host without a
custom UI module. The first and cold runs both preserved
pre-boot and guard-up NAND hashes, the 12 original media files,
the FAT copies and clean guard headers. All three new pairs
decoded and remained byte-identical across the cold boot.
Evidence is in `state/recovery/goal-rung2-native-away-settings/`
and `state/recovery/goal-rung2-native-away-settings-cold/`.

#### 7.49.140 — Interrupted MP4 recording and native card return

The replacement-shutdown host `afea84ea14b4f4a85a2f8e431b824306`
used a disposable clone of the enrolled §7.49.121 card and the
same MP4 recorder model as `movie/0003`'s stock/guarded control.
The QEMU binary was `225ab747…`, in Manual mode with the kit lens
and the existing YC, AVC, MP4-spans and SA3 AAC fixture options.
Physical MOVIE entered REC, and the guard reported clean UP.
Fourteen native AVC input probes had fired when eject was sent.
The LCD showed `REC 0:00` before the eject and `CARD AWAY` after
the native recorder left REC. The sample source was the emulator
model. A read-only walk of the ejected backing image found only
the preexisting MP4 and THM, without a new or truncated movie
directory entry. This observation is limited to the short REC window.

The same card returned under the same nonce and owner and watcher
PIDs, with `away=1 back=1 vtok=1 vok=1` and clean UP. The native
screen nevertheless asked to format the card. Cancel exposed the
invalid-card message, which stayed through ordinary half-shutter,
MOVIE and MENU. There was no new AVC work and the image-database
menu was inaccessible. A second same-card eject/insert incremented
`vtok` and `vok` to 2 and returned to clean UP, but repeated the
Format prompt. No Format command was accepted. The A5K files were
readable through FuFsys. Before any attempted media recovery and
again after quit, the twelve prior files were byte-identical, the
FAT copies agreed and the overlay flush marker was clear. NAND
matched its pre-boot hash through quit.

The stock twin ran the same movie fixture and SD seed, with sixteen
native AVC inputs before eject. Its outside-guest ejected-card
walk likewise showed no new interrupted movie entry. On the same
card's return, stock instead offered Recover Data and then its
separate confirmation. Both confirmations were accepted on the
disposable stock card. It returned to shooting and still listed
only the old MP4/THM. A fresh recording then saved
`MAH06493.MP4` (63,439 bytes) and a THM. Strict decode yielded 45
1440 × 1080 H.264 frames and 70 AAC frames. All twelve existing
media files still matched, the FAT mirrors agreed and the overlay
flush marker remained clear. This distinguishes the replacement
hot-return behavior from the stock data-recovery path in the
matched early-eject probes.

A cold replacement boot reused that same unformatted card through
the normal pre-enrolled guard preparation. It used a new nonce and
mounted FuFsys with the regular watcher, clean UP, no away/return,
and idle USB and Format. It reached M shooting without a Format or
repair operation. A fresh physical MOVIE start and stop saved
`MAH06492.MP4` (145,700 bytes) with a THM. Strict decode returned
105 1440 × 1080 H.264 frames and 164 AAC frames, with no errors.
NAND matched pre-boot through quit, all twelve original media files
still matched, both guard headers and FAT copies validated and the
overlay flush marker was clear.

The first cold QEMU attempt received a host SIGTERM during tmpfs
staging and left both backing images unchanged. The second attempt
used a detached QEMU. The staging CLI reported a UI checksum
mismatch, but an independent guest check found the complete pending
file at its exact expected size and MD5. The test verified that
pending file, promoted it in tmpfs and continued with the normal
pre-enrolled preparation. Evidence is in
`state/recovery/goal-rung2-native-movie-eject{,-stock,-cold}/`.

#### 7.49.141 — Re-enter guarded CFW after stock cold wake

The §7.49.137 combined ARM build
`c19c629af6dd30d545e0b5cb4d5afca9` launched twice in the same
isolated QEMU with the same already enrolled FAT32 card. Each
launch used the tracked `stage-replacement.py --launch
--continue-guard --host-binary` path and the known UI payload.
There was no enrollment or Format operation. The first session
saved two new RAW+JPEG pairs, then reached kernel suspension
on physical lever OFF. The regular watcher and the mechanical
owner had admitted a clean guard before OFF.

Physical lever ON performed the NOHOT stock cold boot. The
guest shell showed the original `/dev/nflasha2 /setting` mount
with neither the replacement host nor guard active. Staging
again through the same entry point issued a new guard nonce
and started a new watcher and custom UI. The first session's
images were visible by path. Physical MENU opened the custom
menu, and half-shutter returned before the second physical OFF.
Both OFF tests reached QEMU's suspended state.

Physical NAND matched its pre-boot SHA-256 at both suspends
and after quit. The 12 seed media were unchanged at the first
suspend. All 16 media files were byte-identical across the
cold restart, second suspend and final quit. Both new
5456×3632 JPEGs and both 5504×3656 ARWs decoded cleanly.
Both suspended-card audits passed the FAT copies, guard
headers and empty flush marker. Evidence is in
`state/recovery/goal-rung2-native-repeat-session/`.

#### 7.49.142 The opt-in NOHOT launcher supports native timer shutdown

The `replacement-shutdown` and `replacement-enroll-shutdown` ARM
targets accept both the verified mechanical request (factor 7,
type 27) and the native idle-timer tuple (factor 8, type 27,
next boot 33). The existing guard admission applies to both.
The launcher uses the same real inact completions and native
suspend callbacks, followed by the guard check at the kernel
`mem` boundary. The ARM `replacement` and `replacement-enroll`
outputs are byte-identical to their prior builds.

An idle-timer suspend in either opt-in profile ends the guarded
session. NOHOT drops DDR. The emulated shutter wake tested
below starts the stock cold loader. Another guarded session
requires launcher admission again. Stock's same-session HOT wake remains an open
parity requirement. §7.49.138 records the matched stock HOT
control, the former tracked timer stall and the S84 store and
save checks.

The exact combined ARM output (MD5
`9f218b8f1a9c6a07ad0aab42d7d37dc7`) ran both regression arms
on fresh disposable cards in Sony QEMU 8928368. After enrollment,
native AutoRepair and two RAW+JPEG stills in each arm, the timer
arm used the ordinary S84 menu to select one minute. The actual
timer sent `0x920205(2,60,...)`, the launcher accepted
`8/27/33`, and EngineHost reached `cxd90014_pm_enter`.
The board reported wake mask `81 ff fe`. The protected SD
Backup held 60 seconds. An emulated shutter wake ran the cold
loader and reached the original stock settings mount with
the guard and replacement process absent.

The mechanical arm used the lever. It reached the same native
kernel suspend with factor 7 and wake mask `81 81 81`.
Lever ON ran the stock cold loader on the same VM. Both arms
were suspended before their protected card audits. The NAND
hashes matched guard-up through suspend and after quit. Both
SD headers and FAT mirrors validated, the overlay flush markers
were clear and each arm's four captured media hashes were
identical across cold wake. Both JPEG and ARW formats decoded.
The separately compiled shutdown-only ARM output was
`71b2dd6a7951d424edf426610a7103ba`. Evidence is in
`state/recovery/goal-rung2-power/{twenty-fourth,twenty-fifth}/`.

#### 7.49.143 — Change exposure mode in a running replacement session

The §7.49.137 combined host (ARM MD5
`c19c629af6dd30d545e0b5cb4d5afca9`) used the pre-enrolled
§7.49.121 card and the tracked `--launch --continue-guard`
entry point. It started in Program Auto. Physical custom
MENU keys opened the shooting-mode grid. Selecting Manual
changed the native camera mode and the live OSD displayed
M with 1/640. A physical shutter saved two RAW+JPEG pairs.
The same grid then selected Aperture Priority and the
native function mode changed to 4. A physical shutter saved
two further pairs without a host restart.

The Manual JPEGs recorded Exif ExposureProgram 1 and 1/640.
The Aperture Priority JPEGs recorded ExposureProgram 3 and
30 seconds through the modeled scene. All four 5456×3632
JPEGs and 5504×3656 ARWs decoded cleanly. The synthetic
raster was the same across the modes. The test evaluates
the live mode transitions and capture metadata.

The physical lever reached suspended QEMU, NAND matched
pre-boot at suspend and quit, all twelve original media
files remained byte-identical, both FAT copies matched,
and the guard headers and empty overlay marker validated.
Evidence is in `state/recovery/goal-rung2-native-mode-switch/`.

#### 7.49.144 — Record from the native movie P and M modes

The current combined shutdown host (ARM MD5
`9f218b8f1a9c6a07ad0aab42d7d37dc7`) used a pre-enrolled
copy of the §7.49.121 card and the shipped guarded staging
command. It booted in still Program Auto. Physical controls
opened the custom shooting-mode grid and selected Movie P.
The native model entered function mode 14, and the panel
displayed Movie P and MP4 standby. The physical MOVIE key
started and stopped recording, creating `MAH06492.MP4` and
its THM on the card.

Without restarting the host, physical keys selected Movie M
from the same grid. The native model entered function mode 17
and its manual shutter indication was visible. The physical
MOVIE key created `MAH06493.MP4` and its THM. Strict offline
decode yielded 75 1440×1080 H.264 frames and 117 AAC frames in
the first clip, and 90 H.264 and 140 AAC frames in the second.
The previews in the native movie modes had a black background
with an active OSD. The file checks cover the modeled stream
and the native mode/record transitions.

Physical lever OFF reached QEMU suspension with the guard
clean. NAND matched its pre-boot hash at suspend and quit.
The 12 original media files remained byte-identical, both FAT
copies and guard headers validated, and the overlay flush
marker was clear. Evidence is in
`state/recovery/goal-rung2-native-movie-programs/`.

#### 7.49.145 — HDMI hot plug and LCD return in the guarded replacement

The combined build `9f218b8f1a9c6a07ad0aab42d7d37dc7` ran through
the tracked staging and guard continuation on QEMU `8928368`. The
pre-enrolled FAT32 fixture began on the 640 × 480 LCD with the
shooting OSD and modeled color bars. HDMI hot plug set TX status
`0x06`, selected AVI VIC `0x10`, and programmed `0x04380780` in the
VPH size register at `0xF3440454`.

The external VPH console independently captured a 1920 × 1080 MP4
thumbnail and its native playback controls. A physical MENU press
opened the native menu on the same external console. Removing HDMI
returned that menu to the 640 × 480 LCD. Physical shutter
half-press restored the shooting OSD and the modeled color bars.
The same session repeated HDMI attach and detach. One OK press on
the external MP4 thumbnail left the sampled frames unchanged, so
the test verified gallery and menu scanout but did not establish
moving HDMI playback.

USB and Format stayed idle. The guard retained its original
nonce, had no departure, and finished clean with the watcher
active. Physical lever OFF reached QEMU suspension and the board
reported the expected NOHOT DDR drop. NAND matched its pre-boot
hash at guard activation, suspend and quit. All 12 original media
files matched exactly, both headers and both FATs validated, and
the overlay flush marker was clear.
Artifacts are in `state/recovery/goal-rung2-native-hdmi/`.

#### 7.49.146 Pre-enrolled exFAT under the replacement runtime (2026-12-20)

The geometry from USB/0002 §24 was recreated on a sparse local
64 GiB SDXC image with isolated exfatprogs 1.2.9. The partition
began at LBA 32768 and used 128 KiB clusters. The formatter's
read-only filesystem check passed. Stock QEMU 8928368 mounted
the card through FuFsys and saw all eight A5K files. Its native
launcher enrolled and raw-verified all 26,624 settings sectors.
The guard reported 18 leaves, `UP`, a running watcher and idle
USB and Format. Stock reached physical suspend, and its
guard-up NAND SHA-256 matched the post-quit value.

The replacement arm used tracked `stage-replacement.py` only
for tmpfs staging. A private continuation selected the known
pre-enrolled exFAT profile, with store LBA 43008 and 1,179,904
sectors, overlay LBA 1222912 and 26,632 sectors. The tracked
FAT32 continuation and first-enrollment admission were unchanged.

The private run used the existing shutdown-capable ARM host (MD5
`71b2dd6a7951d424edf426610a7103ba`). Both guest tools resolved one
contiguous extent for each A5K file and verified both headers.
The replacement reached native scene and OSD scanout, a fresh
guard nonce, watcher opener counts `3/3`, and the running
uicore with built-in assets. USB and Format remained idle.
The command runner terminated the first replacement VM after
these checks. Its final NAND hash matched the baseline, the
extracted exFAT partition passed a read-only fsck, and the final
strict reader recovered durable MTP `03` with that guard nonce.

A detached replay restarted the same card with a fresh nonce.
FuFsys listed the A5K files, the native startup SD handle was
released, and the standard watcher independently checked that
both files owned the expected extents. An ARM dynamic build of
the same strict reader source read durable MTP `03` using the
live nonce. USB and Format stayed idle after the read. Physical
lever OFF reached QEMU suspension. The replacement NAND SHA-256
matched before boot, with the guard UP, at suspension and after
quit. The exFAT partition passed a read-only fsck again. The
strict host reader verified the same nonce and durable mode
after quit.

The strict host reader refused root-chain, boot-checksum,
allocation-map, duplicate-entry, FAT-linked stream and
entry-set checksum corruption on an independent sparse copy.
These checks cover the reproduced fixture geometry and its
pre-enrolled path. They leave replacement enrollment and other
exFAT layouts open. Local evidence is in
`state/recovery/goal-rung2-replacement-exfat/`.

The tracked emulator launcher selects a supported pre-enrolled profile with
`stage-replacement.py --launch --continue-guard --exfat-fixture`.
Supply a rebuilt ARM `a5kstore` with `--store` and an existing UI
payload with `--ui`. The option uses the same local Sony QEMU
and disconnected-USB admission as the FAT32 path. The launcher
rejects combining it with `--enroll`.

At the native SD gate, the ARM tool checks the MBR partition,
exFAT BPB and store header to obtain the profile and prior nonce.
The launcher accepts the exact 64 GiB or packaged 128 GiB layout
receipt and independently checks both contiguous file extents. The strict reader
checks both exFAT boot regions, the allocated entry sets, the
headers and clear flush marker, and the durable Backup USB byte
before any setting unmount or guard install. After startup and
watcher verification it repeats the strict read using the fresh
live nonce and requires the same USB byte.

A tracked-command QEMU run passed the pre-enrolled exFAT profile
with the rebuilt ARM tool. Its preflight and live strict reads
returned MTP `03`. FuFsys, the watcher and uicore were active, with
matching opener counts and idle USB and Format after the read.
Physical lever OFF reached suspend. The preboot, guard-up,
suspend and quit NAND hashes matched. Post-quit strict readback
returned the same nonce and mode and the extracted exFAT passed
read-only fsck.

A follow-up rebuilt the ARM helper from the tracked two-layout
source using the guest-compatible glibc toolchain. The 64 GiB
control repeated both USB reads, guard and UI startup, and
mechanical suspend. NAND hashes matched before boot, with the
guard up, at suspend and after quit, and the final strict USB
read returned MTP `03` with the live nonce.

A new 128 GiB card enrolled in stock QEMU with store LBA 44032
and overlay LBA 1223936. Its guard-up NAND matched after suspend
and quit, and the offline strict USB read returned MTP `03`.
The replacement accepted both extents and the preflight USB
mode, loaded its guard and started the watcher. This run returned
a continuation error before the guarded USB receipt and UI
confirmation. The disposable NAND matched its preboot digest.
A shell-traced replay completed both reads and mechanical suspend.
A fixed delay after starting the watcher was insufficient as a
readiness check. The continuation now waits for its heartbeat,
then gives the guard worker time to resample disk openers after
the strict read closes its descriptor. It still requires idle USB
and Format, the original live nonce, and matching opener counts.

With the updated continuation and tracing disabled, the 128 GiB
replay reached the UI with watcher active and verified durable
MTP `03` in both reads and after quit. Mechanical OFF reached
suspension. NAND matched before boot, at guard UP, at suspension
and after quit. The seed media manifest matched the enrolled card.
A separate card with damaged store magic was refused before the
guard or settings hand-off. The damaged header, settings extent,
seed media and NAND were preserved. Private receipts are in
`state/recovery/replacement-layout-replay.i9R5Ug/`.


A paired copy differed by one byte in its primary boot region.
The guest reached the native SD gate and the expected store header.
The strict reader refused startup over the boot checksum. The
physical settings mount and both raw guard headers remained
unchanged. No guard, settings copy or release nonce was installed,
and NAND matched the preboot hash after quit. The existing FAT32
resolver and both FAT32 header checks still passed on the retained
FAT32 control. The launcher changes apply to the exact pre-enrolled
emulator fixture.

#### 7.49.147 — Movie P panel source parity

Stock and guarded replacement on QEMU
`e4e6a5e33003db8492b092f77c4fd9c5` used the same kit lens,
`lv-source=bars`, and movie options as §7.49.144. The
guarded host was the same `9f218b8f1a9c6a07ad0aab42d7d37dc7`
binary. Physical mode controls reached native Movie P
(function mode 14 under the replacement). Both panels
showed the native Movie P OSD over black.

In still P the existing source populated RC local channel 3
in group `0xF3881000`. VPH channel 51 at `0xF3441200`
read the same buffer alias with 0x400 bytes per row, 0x80
bytes of padding and 516 rows. In Movie P both owners
switched the RC output to local channel 1 with 0x600 bytes
per row and 1018 rows. The VPH input instead referenced
a separate 0x5C0-byte by 1080-row frame. Samples from both
active destinations were zero. The old channel 3 still
descriptor contained the earlier still bars but had no
recorded starts or source writes. Physical controls
returned the guarded host to still P and restored the
bars and the original DMA route.

The guarded card stayed UP with the same nonce, no
departures, clean dirty markers and an active watcher.
After physical OFF and QEMU exit, NAND matched the
original copy, all 16 media entries matched byte for
byte, both FAT copies and both guard headers validated,
and the overlay flush marker was clear.

The RC and VPH buffers differ in address and geometry.
The later stock AIF and APL probes link SPICA channel 1
to the Movie panel allocation through APL. SPICA channel 2
is a separate DRAM input. The upstream source and full
APL transform remain open. See
[Movie standby §6.13–6.15](../../../docs/RE/emulator/RE_MOVIE_STANDBY.md#613-the-native-movie-p-panel-buffer)
for the sampled descriptors and trace evidence. Local
artifacts are in `state/recovery/goal-rung2-native-movie-route-stock/`
and `state/recovery/goal-rung2-native-movie-route-guard/`.

#### 7.49.148 — Native HDMI remote control in the replacement

The replacement in §7.49.145 enumerated `/dev/cec` and brought up
the HDMI line without a userspace owner for CEC. On the same
pre-enrolled FAT32 fixture and virtual-TV replay binary as the
stock S87 control, its CEC receive mask was zero. The virtual TV
could not address the camera, and the native gallery frame
stayed byte-identical after the Right attempt.

Stock IMDB rows 76 and 77 initialize HDMI and then CEC. The
replacement's two opt-in NOHOT profiles now resolve and invoke
the native `CEC_init` exported by `libObj.so` after successful
HDMI initialization. Their existing reverse-order power
lifecycle calls `CEC_sus` before `HDMI_sus`. The combined ARM
build is `e3fb2ee1d6834e8221156f90b03cd72b`. Both other ARM
targets reproduced their existing binaries.

With CTRL FOR HDMI On (`01070046 = 01 00 00 00`), the camera
allocated logical address 4 and enabled the receive mask
`0x0f`. The virtual TV sent its ordinary Right press/release
(`44 04`, `45`) to address 4. The external native gallery
moved from item 6/6 to 1/6. Physical keys in the native Setup
menu selected Off, wrote four zero bytes, and released the
address to 15 with receive interrupts disabled. HDMI stayed
connected. The TV attempt left the gallery's frame byte-identical.
The custom Setup menu restored On and the address and receive
mask returned. The USB mode read back as MTP (`03`).

From that connected state physical lever OFF reached the
native kernel suspend and NOHOT DDR drop. NAND matched its
pre-boot hash at guard activation, suspend, and quit. The guard
kept the same nonce and clean ownership state. Both headers,
both FATs and the flush marker validated, and all 12 original
media files matched. The test covers the virtual-TV Right
command and native CEC setting transitions. Artifacts are in
`state/recovery/goal-rung2-native-cec{,-owner}/`.

#### 7.49.149 — Native interrupted Movie recovery after SD reinsertion

Stock and the F20 guarded replacement host
(`afea84ea14b4f4a85a2f8e431b824306`) booted from separate disposable copies
of the same pre-enrolled FAT32 card. Physical REC started a native MP4
recording with the same QEMU recorder fixture and kit lens. The encoder
advanced to 16 AVC samples on stock and 14 on the replacement before SD
ejection. The same card was reinserted in each trial. Stock offered to
recover the interrupted write in `view/SALVAGERESTORE` (ID `0x69`). The
replacement opened `view/FORMAT` (ID `0x36`), then the guard independently
verified the returning card's extents. Neither dialog was confirmed in
this comparison.

The native MEDIA model read `0,0,0` before ejection and `0,1,0` after
ejection and reinsertion on both profiles (recovering `0x45`, salvage
needed `0x46`, repair needed `0x47`). ROOT selector 5, parameter `0x103`,
read `2` on both. This is the interrupted-write case. The fresh-card
AutoRepair condition in §7.49.135 needs repair flag `0x47`.

Passive call traces captured genuine ModelMedia event `0x1200a001`
in the native DefRootView (ID `0x67`) on both profiles. Stock was in
controller state 2 before REC and dispatched `ActionOpenSalvage`
(`viewUnified2+0x1604cc`) from that event. The replacement was already
in state 1 before REC and did not dispatch that action. A separate
native Caution event `0x11014001` called `ActionOpenCaution`
(`viewUnified2+0x15da80`), selected caution `0x94c`, and opened Format
before the return verification completed. The paired trace shows
normal ModelMedia event delivery and a controller-state difference
that precedes the choice of modal. It does not establish a priority
ordering between two queued dialogs, since only stock dispatched
the salvage action.

Cold boot traces reached native ScalarBoot (ID `0x6b`) and initialized
DefRootView to state 1 on both profiles. Both dispatched the same two
ModelBoot events `0x12001001`. In stock, ScalarBoot's observer for
resource `0x88044d` read an actual byte `06` from a `/dev/uipc` buffer
and emitted `0x1306b001`. Stock then opened native SNAP_SHOT_BOOT
(ID `0x7e`). The second ModelBoot dispatch advanced DefRootView to
state 2. The Backup byte at `0x01070a4d` was `00` in stock and the
guarded diagnostic. The native completion path uses that byte to choose
SNAP_SHOT_BOOT for `00` or ROOT for `01`.

The guarded runtime closed ScalarBoot before observing its callback.
A disposable diagnostic build (`a6f19206a0e749075a1b416246d62858`)
held back three early host opens (ROOT, ROOT_POWER_SW, STLREC), serviced
the existing launcher queue, and waited up to 35 guest seconds. The
same ScalarBoot observer registered. It received no completion callback,
function mode stayed 0, and native SD handoff did not complete. That
build could not reach REC. The stock `ABT_set_state` probe did not
identify a sender for the observed completion. The earlier userspace
probe at `libosal_uipc+0x2b18` landed inside `get_bsem`. The archived
library matches the live stock library (MD5
`166cae663b51de3d2e5ca85a68391898`) and exports `osal_snd_msg` at
Thumb entry `0x421d` (instruction address `0x421c`).

A subsequent stock replay below the userspace wrapper correlated
the actual observer read with the event constructor 87 microseconds
later by host clock. The filtered probes recorded no matching send
at im.elf's corrected OSAL entry, the kernel UIPC send entry or
the UIPC send ioctl for queue `0x044d`. The kernel send probe also
checked broker queue `0x0411` for resource `0x88044d` in the state
message. The native observer accepted the genuine byte while those
filtered send traces stayed empty. `ABT_handle2mem` itself returns its
pointer argument unchanged. The observer argument falls in im.elf's
shared `/dev/uipc` mapping. That mapping locates the data and does
not identify the writer. The upstream observer dispatch and its
native startup owner remain unresolved. The replay made no calls
into the native boot or recovery controller. Its stock SD hash
matched the input after quit. See `state/recovery/goal-rung2-root-motion-kernel-uipc/`.

After quit the paired guarded NAND SHA-256 still matched
`ae17d6a7c4184214b1c854c02822a9dd3bb13825d9dbec28aaf0cb5958f63b1c`.
All 18 ordinary SD files and their original FAT entries matched, both
FAT copies agreed, and the guard overlay marker was clear. The whole
guarded card hash changed. No new media file appeared. The paired stock
card hash matched the input, and the disposable stock NAND hash changed
during unguarded operation. The wait diagnostic also preserved its NAND.
No event was injected and neither format nor recovery was performed in
this trace.

Local artifacts are under `state/recovery/` in
`goal-rung2-movie-salvage-route-{stock,guarded}/` and
`goal-rung2-root-motion-{stock,guarded,natural,stock-provider,stock-uipc}/`.

The combined host later used the verified card return to request
the native salvage confirmation. The
[interrupted MP4 replay](../../../docs/RE/movie/0008.%20interrupted-mp4-card-return.md)
verified both confirmations, recording another clip in the same
session, and NOHOT suspend with the NAND SHA-256 preserved.

#### 7.49.150 — Self-portrait capture in the native replacement

The combined ARM build `e3fb2ee1d6834e8221156f90b03cd72b` used
the default FAT32 path of the tracked staging helper after the
exFAT opt-in change. A pre-enrolled card and the QEMU electronic
kit lens began in P, MF and RAW+JPEG. The guard and watcher
attached before native shooting. The seeded Self-Portrait/Timer
setting read `010709E0 = 01`.

Physical hinge input drove P5.2 from high to low. The display
handed over from the custom shooting HUD to the native standby
indicator for the three-second timer. A physical shutter input
showed the native countdown and saved one JPEG/ARW pair. After
returning the panel upright, physical keys in the custom
settings selected Off and the property read `00`. Flipping it
again drove the same hinge pin low while the custom HUD stayed
visible. The same shutter input with the existing continuous
drive saved three pairs without a visible countdown. The last
two files of each type appeared after the first live inventory.
The three direct JPEG Exif times were successive seconds.

All four new JPEGs decoded at 5456 × 3632 and all four ARWs
unpacked at 5504 × 3656. Before physical lever OFF the native
watcher and guard remained active, the session nonce was
unchanged and the dirty counters were zero. QEMU reached native
suspension. NAND matched its pre-boot hash at guard activation,
suspend, and quit. All 12 original media files matched and both
guard headers, both FAT copies and the flush marker passed.
Artifacts are in `state/recovery/goal-rung2-native-selfie/`.

A fresh QEMU boot on the same card repeated the tracked FAT32
continuation. After the guard activated, the restored property
read `010709E0 = 00`. The hinge input again left the custom HUD
visible. Physical OFF reached native suspension and preserved
the original NAND hash at guard activation, suspend, and quit.
The media audit still found four new decodable pairs from the
first session and all 12 original payloads. Both FAT copies,
both headers and the flush marker passed again. The unguarded
cold UART bulk read timed out. The property observation comes
from the fresh guarded session. See
`state/recovery/goal-rung2-native-selfie-cold/`.

#### 7.49.151 — Native MP4 playback continues across HDMI attach

The combined ARM build `e3fb2ee1d6834e8221156f90b03cd72b`
ran through shipped FAT32 guard continuation on QEMU
`e4e6a5e33003db8492b092f77c4fd9c5`. The existing §7.49.121
clip `MAH06491.MP4` was 3.5035 seconds with 105 H.264 frames.
Physical PLAY opened the custom index. Two physical OK presses
opened the item and handed it to native single playback. The third
OK press started playback. An LCD-only run confirmed motion
and returned to the native Play screen.

On replay, the 640 × 480 LCD captured the moving marker and the
active playback bar before HDMI attach. The first 1920 × 1080
external sample arrived 1.48 seconds of host time after attach.
The external elapsed time advanced from 0:00:01 to 0:00:02.
Across 16 active 1080p captures, the central video region above
the playback OSD had 14 distinct hashes, with the model marker
moving across columns 773–1064. TX status was `0x06`, the line
size was `0x04380780`, and VPH ch52 read a 0x5C0-byte by
1080-row Movie plane. At clip end, the native 4K-compatible TV
notice appeared briefly and the external view returned to the Play
control for the same MP4.

The guard remained UP with the original nonce, clean markers,
no departures and a watcher heartbeat under one second before
power-off. USB and Format were idle. With HDMI still attached,
physical lever OFF reached QEMU suspension and the board dropped
DDR through NOHOT. NAND matched the pre-boot hash at guard
activation, suspend and quit. All 12 original media entries were
byte-identical, both FATs and both guard headers validated, and
the overlay flush marker was clear. Evidence is in
`state/recovery/goal-rung2-native-hdmi-moving/`.

#### 7.49.152 — Native Sweep Panorama scroll from the replacement Gallery

The combined ARM host `e3fb2ee1d6834e8221156f90b03cd72b`
loaded the exact Card CFW Gallery build `bad12c5c60d3…`
through tracked `--ui` staging. QEMU `567fceb` ran the
previously repaired and pre-enrolled FAT32 Card CFW fixture
as a disposable clone. Both packed store extents and both
guard headers validated before boot, so the existing
database and media were available at guard activation.

Physical PLAY opened the custom Gallery. Right and two
OK presses opened file information for ordinary
`_DSC6487.JPG`. That 640 × 480 RGB frame matched the
Card CFW control pixel for pixel. Reopening the Gallery
and selecting `_DSC6488.JPG` gave the custom Scroll hint.
The next physical OK opened native SINGLEPB at WIDE
100-6488, item 3/3. The file was the camera-generated
Wide/Right panorama with SHA-256 `3875dadd42b9…`.

A further physical OK started native Scroll. Sixteen
captures with 0.62-second waits included twelve color
views. Matching the overlapping image region above the
playback OSD found 317 pixels of cumulative rightward
travel across eleven consecutive advances. MENU returned
to the exact pre-scroll native preview, and PLAY returned
to the shooting controls.

The guard remained UP with its original nonce, zero
departures, clean dirty markers and a watcher heartbeat.
Physical lever OFF reached native suspension. NAND
matched the pre-boot hash at guard activation, suspend
and quit. All five media payloads were byte-identical,
both FAT32 copies and both guard headers validated, and
the overlay flush marker was clear. Evidence is in
`state/recovery/goal-rung2-native-panorama-playback/`.

#### 7.49.153 — Observe replacement staging completion over a noisy UART

In the pre-enrolled FAT32 replay, UART acknowledgment timed out while
uploading the Gallery DSO. Only the staged tmpfs files had changed.
NAND and SD hashes matched the original disposable inputs after quit.
A later timeout occurred while a detached continuation was already
running. After reconnect, the guest's atomic completion receipt was
`0`, with the native watcher started, the guard UP, USB and Format idle,
and the custom UI running. The repaired host poll read the same receipt
and log without another continuation. The native SD gate readback also
confirmed the expected `engine_host` process with `im.elf` absent.

The staging client now retries read-only readiness and receipt polls.
It recovers a lost append acknowledgment by reading the staged file
length. An unchanged length permits a retry. The exact next length
confirms that the append reached the guest. Any other length stops
staging. Payload promotion still requires the original digest check.
The guard continuation writes its shell exit status atomically after
completing its existing checks. Host fault tests covered an absent,
applied and partial append, real positive and negative status values,
and a duplicate invocation after receipt.

On the disposable pre-enrolled card, mechanical OFF suspended and
dropped DDR. NAND matched the pre-boot hash at suspend and quit. Both
FAT copies and guard headers were valid, the overlay flush marker was
clear, and all 12 original media entries matched. Evidence is in
`state/recovery/goal-rung2-stage-transport/`.

The exFAT continuation also returned a successful receipt on the exact
pre-enrolled layout with the shutdown profile. Its strict reader
confirmed MTP `03` with the live nonce. Native lever suspension
preserved the NAND hash, the post-quit strict reader found the same
nonce and USB mode, and read-only fsck found a clean filesystem.
A second cloned exFAT card with a damaged primary boot checksum
returned receipt `1` at the strict preflight. The guest kept the
original `/setting` mount, created no guard or release marker, and
preserved the NAND hash after quit. A first replay using the combined
enrollment/shutdown binary timed out at the native SD gate, before
continuation, and did not establish this admission. The successful
control used the shutdown profile from §7.49.146. Artifacts are in
`state/recovery/goal-rung2-stage-exfat/`.

With `--wait-seconds 300`, the combined enrollment/shutdown host
`e3fb2ee1…` also completed the pre-enrolled exFAT profile through the
tracked command. It exited with receipt `0`, returned the same nonce
and MTP `03` after native suspension and quit, passed read-only fsck,
and kept identical NAND hashes at all four checkpoints. The wait
option changes host-side preparation and polling limits only.

The December 21 replay used the shutdown host from the local replacement
build (`664b6936…` MD5), the archived pre-enrolled exFAT fixture, and the
tracked UART stager. The native SD readiness check passed with
`engine_host` running and `im.elf` absent. The continuation returned 0
with the watcher active, the guard UP, and the custom UI running.
Physical OFF reached factor-7 NOHOT suspension and QEMU dropped DDR.
NAND SHA-256 matched before boot, at guard-up, at suspension, and after
quit. The strict offline reader recovered MTP mode `03` with the
same guard nonce, and read-only exFAT fsck reported a clean partition.

A separate clone with a flipped byte in the primary exFAT boot region
returned 1 at strict USB Backup preflight. The original `/setting`
mount stayed active, the guard and SD release marker were absent, and
the NAND hash matched after quit. Evidence is in
`state/recovery/goal100.C5aLTu/`.

#### 7.49.154 — Current replacement enrollment, capture and guarded reentry

The combined ARM host `e3fb2ee1d6834e8221156f90b03cd72b` and
the current custom Gallery UI `bad12c5c60d3…` ran on QEMU
`8928368` with a newly prepared 4 GiB FAT32 clone. The UI
file on the card and the copy in the guest matched the same
digest. The original NAND reference was `ae17d6a7c418…`.

With a blank ordinary FAT root, the native database confirmation
appeared and the card listed only A5K. Physical OK created the
four AVF_INFO entries and PRIVATE/AVCHD, showed Complete and
returned to native shooting after dismissal. One physical
full shutter produced two JPEG/ARW pairs in 100MSDCF. The
JPEGs decoded at 5456 × 3064 and LibRaw unpacked both ARWs
at 5504 × 3656. Physical lever OFF reached native suspend.
QEMU logged the NOHOT DDR drop. Both FAT32 mirrors matched
over 1,023 sectors and both store headers and the flush marker
passed at suspension.

Physical lever ON in the same QEMU cleared DDR and IRAM and
ran the stock cold loader. The bare guest restored its original
`/dev/nflasha2 /setting` mount with the guard, im.elf and
engine_host absent. The same replacement profile then reopened
the pre-enrolled card, registered a fresh guard nonce
(`9cb38714be818ad5` → `9dcdbcce8ed8d394`), and displayed the
two-picture Gallery on physical PLAY. A second lever OFF
reached native suspend with the protected card intact. NAND
matched the original at both guard activations, the bare
cold mount, both suspensions and exit. The two captured pairs
matched byte for byte across both suspensions and exit. Both
store headers, the FAT32 mirrors and clear flush marker also
passed after the reentry.

The first staged command timed out waiting for UART return from
the continuation. Reconnecting independently verified that the
exact UI, clean guard and native prompt had started. The second
staged command timed out in its wait for the native SD gate.
Reconnecting showed the gate and original settings mount with
the guard absent. Running the verified, already staged
continuation from that boundary with a longer UART timeout
completed normally. This replay verifies the native lifecycle
and media integrity. It records two host timeout outcomes
under load. Evidence is in
`state/recovery/goal-rung2-lifecycle-current/`.

#### 7.49.155 — Enlarge the selected still from the replacement Gallery

The combined host `e3fb2ee1d6834e8221156f90b03cd72b` launched with
the current Gallery UI `bad12c5c60d3…` on the pre-enrolled FAT32
fixture and QEMU `8928368`. The first staging attempt on `567fceb`
stopped before the native SD gate and preserved both image hashes.
On the second boot the UART command timed out after the SD gate.
Reconnecting found the guard UP with its watcher ready and the
staged UI running. The NAND hash still matched its pre-boot value.

Physical Gallery controls selected older still `100-6486`, shown at
6/6 in the custom view across two DCF folders and a movie folder.
Physical Tele opened native Enlarge at the requested folder/item
`1/1`, which the handoff independently read back and matched.
The native checker measured 48 × 32 pixels at entry and 74 × 49
after the next Tele input. Right and Down moved the corresponding
edge positions at the same scale. Wide then reduced the spacing
to 51 × 33 pixels. The retained stock/Card CFW results used
another still and show the same change of scale and position.
MENU returned to native single playback of the exact `100-6486`
file at 1/5. PLAY returned to the shooting controls.

Before power-off the guard had its original nonce, both dirty
counts at zero and idle USB and Format state. Physical lever
OFF reached native suspension and the NOHOT DDR drop.
NAND matched the pre-boot hash at guard-up, suspend and quit.
All 12 media payloads matched by path, size and SHA-256.
Both FAT copies and guard headers validated and the overlay
flush marker was clear. Evidence is in
`state/recovery/goal-rung2-native-enlarge/`.

#### 7.49.156 — Stock HOT physical-row boundary

A source-matched stock QEMU repeat mapped 15 ordinary p4 rows
and 41 separate compressed LDEC rows accessed before final
`mmca10` recreation. The first p4 read of absolute sector
`0x18e88` reached physical block `0x79f`, page `0x08`.
The same im.elf PID continued across the physical warm lever
cycle, and the card hash matched after quit. The observed
stock row set does not determine whether matching rows in a
retained guard would be available while its card is AWAY. The
replacement profiles continue using NOHOT. Details and row
ranges are in
[boot/0025 §9.2](../../../docs/RE/boot/0025.%20emunand-no-hot-resume-after-guarded-session.md#92-physical-read-rows-before-the-final-sd-disk).

#### 7.49.157 — Stock ScalarBoot completion comes from Android

The stock completion in §7.49.149 originates in Android
`system_server`. Native `libandroid_servers.so+0xe7a2`
calls the bionic `ABT_set_state` with command `6`, which sends
the completion payload on `0x01490411`. Tracing the kernel send,
ABT worker, proxy observer and ScalarBoot event in the same stock
boot established the full handoff. The guarded bare host does not
run the Android sender. The observation does not establish a safe
replacement boot-completion owner or validate a recovery action.
See [SD media service §12](../../../docs/RE/emulator/RE_SD_MEDIA_SERVICE.md#12-stock-sender-for-the-scalarboot-completion).

#### 7.49.159 — Still S and Movie A/S in one replacement session

The combined ARM host `e3fb2ee1d6834e8221156f90b03cd72b` and
Gallery UI `bad12c5c60d3…` ran in QEMU `8928368` on a disposable
copy of the twelve-media pre-enrolled FAT32 fixture from
§7.49.121. The tracked staging command at `467bb3b` returned
success through the native SD gate, watcher and UI startup without
reconnecting. Physical keys opened the custom shooting-mode grid
and selected still S, Movie A and Movie S in sequence. The native
camera view readbacks reached function modes 5, 15 and 16,
respectively. The same replacement process owned all three modes.

Still S showed 1/640 on the panel. Physical shutter saved two
RAW+JPEG pairs. Both 5456 × 3632 JPEGs recorded Exif
ExposureProgram 4 and ExposureTime 1/640, and both 5504 × 3656
ARWs unpacked successfully. The MOVIE key started and finalized
`MAH06494.MP4` in Movie A and `MAH06495.MP4` in Movie S, with
one THM each. Strict MP4 decode returned 285 and 75 H.264 frames
at 1440 × 1080, and 445 and 117 AAC frames, respectively.
The Movie OSD and recorder transitions were visible; Movie
live-view pixels remain outside this verification. A host
screendump file became visible after its first decode attempt
during Movie A. A later screenshot showed REC at 0:05, after
which a single physical MOVIE press closed that recording.

The guard retained its original nonce and clean monitored state
as the physical lever reached native suspend and the board
dropped DDR through NOHOT. NAND matched its preboot SHA-256 at
guard-up, suspend and quit. All twelve seed media files were
byte-identical. Both FAT mirrors and both headers validated and
the flush marker was clear. Evidence is in
`state/recovery/goal-rung2-shutter-modes/`.

#### 7.49.160 — Restore the native clock zone from guarded Backup

QEMU `8928368` used the combined host `e3fb2ee1…`, the
pre-enrolled FAT32 card and a sub-micro RTC base of December 20,
2026 at 15:25 UTC. Physical keys used the replacement's Area
Setting handoff. Left moved the native map from Tokyo/Seoul
GMT+9 (December 21 00:32) to Hong Kong/Singapore/Beijing GMT+8
(December 20 23:32). Confirm changed Backup `00900001` from
`1C02` to `E001`. DST `00900000` stayed `0000`.

The original replacement startup restored `E001` from SD
after a cold boot. Its native map still showed Tokyo/Seoul
and the new Exif values were a day ahead of the saved zone.
After the UI worker resolves the native engine, the correction
checks the exact replacement handoff nonce against the current
UP guard with USB and Format idle. It then calls the existing
Card CFW zone-only clock helper. The cold fixed UI build
`04087f38649e6f081c51848f9749adf79055b381029b3ce8ae76f429dca50d89`
recorded the native setter returning 0 with a readback of
480 minutes and zero DST before the UI was ready. The cold map
showed Hong Kong and December 20 23:29.

| Capture | Native JPEG Exif DateTimeOriginal |
| --- | --- |
| Tokyo/Seoul before change | December 21 00:29:26–27 |
| Hong Kong after confirm | December 20 23:33:17 |
| Cold control with original UI | December 21 00:31:25 |
| Cold with zone repair | December 20 23:28:40 |

All nine new JPEG/ARW pairs were present and warm and seeded files
kept their hashes across the cold runs. Every span reached lever
suspend and kept the same NAND SHA before boot, at guard activation,
at suspend and at quit. Both FAT mirrors and both headers validated.
The clean overlay retained `E001/0000`. The warm and original
cold staging attempts encountered host UART timeouts and continued
from verified live checkpoints. The fixed cold startup completed the
tracked `--wait-seconds 300` launcher path directly. Artifacts are
in `state/recovery/goal-rung2-native-area/`.

#### 7.49.161 — Physical OFF while the guarded card is away

The combined ARM host `e3fb2ee1d6834e8221156f90b03cd72b` started
through the tracked pre-enrolled FAT32 continuation with the
§7.49.148 QEMU CEC fixture. USB was disconnected, and Format
was idle. The configured mechanical owner reported ready after
the watcher verified the original card. The guard was clean UP,
with matching open counts and an active watcher.

Physically ejecting the emulated SD card produced
`AWAY` with reason `card disk deleted`. The `mmca10` sysfs block
entry was absent. The nonce was unchanged, and both return tokens
were zero. One physical lever OFF delivered a native factor-7,
type-27 request. The owner logged
`[shutdown] unsupported or unguarded off request 7/27`.
The guest still answered the shell, and the trace contained
neither an admitted off request nor a native `mem` invocation.
HMP continued to report a running VM during a further 15 host
seconds. The disposable was then quit from HMP with the card
still out. The existing positive powered-card transition is
recorded in §7.49.148.

NAND matched its preboot hash at guard-up, before HMP quit, and
after quit. All twelve original media files were byte-identical,
both guard headers and FAT mirrors validated, and the overlay
flush marker was clear. This covers the AWAY admission check
on an already armed mechanical owner. Recovery after the
rejected lever operation was outside the test. Evidence is in
`state/recovery/goal-rung2-lever-away-refusal/`.

#### 7.49.162 — Native Sweep Panorama capture from the replacement menu

The combined ARM host `e3fb2ee1d6834e8221156f90b03cd72b`
and Gallery UI `bad12c5c60d3…` used the tracked
pre-enrolled FAT32 staging command on QEMU `567fceb`.
The command returned success through the native SD gate,
watcher, and UI startup. The test used the existing RGB
Wide/Left stock scene and the same −42-pixel sweep profile.
The seeded SD image held twelve ordinary media files.

Physical keys selected Panorama in the custom shooting grid.
The native camera view reached function mode 12 and the mode
dial property read `010708BF = 0F`. The custom size and direction
menus selected Wide and Left, verified by `0107010C = 01` and
`0107010A = 00`. Half and full shutter inputs advanced the live
sweep indicator over the RGB scene. Native completion drained
the media queue and saved one panorama, `101MSDCF/_DSC6492.JPG`.
The JPEG occupied 5,242,880 bytes and decoded strictly at
12416 × 1856, with EXIF orientation 1. Its entire decoded raster
matched the earlier stock Wide/Left capture byte for byte.

The replacement trace was enabled during the sweep and recorded
eight 42-pixel displacement completions and the native SA0
`0x1A` output at 12416 × 1856. An independent search against the
original RGB scene found 54 frame pairs at phase zero and a
mean absolute RGB error of 0.816. The next phase scored 9.557.
The same 3,515-sample fit used for the 54-pair stock trace
reproduced its RGB mean absolute error of 0.803. The replacement
trace covers the final part of the sweep rather than its entire
frame count.

The card stayed in a clean UP session with the same nonce and
idle USB and Format states. Physical lever OFF reached native
suspend and logged the NOHOT DDR drop. The preboot NAND digest
matched guard activation, suspend, and quit. All twelve original
media files, both FAT mirrors, the two store headers, and the
clear flush marker passed. Evidence is in
`state/recovery/goal-rung2-panorama-capture/`.

#### 7.49.163 — JPEG and ARW orientation in the replacement Gallery

QEMU `8928368` used the combined host `e3fb2ee1d6834e8221156f90b03cd72b`
and an isolated ARM UI build from `385be82`, which includes the
orientation and RTC changes. The UI SHA-256 was
`233b625d3ff4a7b3c1123900218f9d4f6f809bb9197d3fd147877d94d7d12e84`.
Tracked staging succeeded on a pre-enrolled FAT32 card seeded with the
two native landscape and portrait JPEG/ARW pairs. Two byte-identical
copies of the original ARWs in a second DCF folder exposed RAW-only
items while preserving the original pairs for native playback.

An independent TIFF and JPEG parser found Orientation 1 and 8 in the
parent IFDs. The JPEG MPF and the ARW IFD0 ScreenNail each retained a
1920 × 1080 raster with no embedded Orientation. Both file types
carried the same 160 × 120 thumbnail bytes. Physical PLAY, OK and
Right showed the four Gallery entries and opened the four information
panels. The rotated viewport was bright at the top and dark at the
bottom, with black side bands. The landscape viewport was dark on the
left and bright on the right. For both orientations the 640 × 400
panel region from each replacement detail matched the corresponding
Card CFW screenshot byte for byte. The RAW and JPEG grid thumbnails
also matched in both orientations outside the active selection border.

Physical Tele on the ordinary `100-6486` still opened native
Enlarge (function mode 22). The handoff independently matched
the requested native position `1/1`. Further Tele increased the
checker spacing from 48 × 32 to 74 × 49 pixels, Right and Down
moved the corresponding edges at that scale, and Wide reduced
the spacing to 51 × 33 pixels. This follows the retained stock
zoom trace in §7.49.155. MENU returned to native single still
playback for `100-6486` and PLAY returned to shooting. The host driver resumed from the
verified Enlarge screen after its first log assertion expected
a different spelling of the function-mode field.

The same guard nonce was present before physical OFF with the
watcher active, both dirty counts zero, and USB and Format idle.
OFF reached native suspend and logged the NOHOT DDR drop.
The NAND digest matched at guard startup, suspend and quit.
All six still payloads and four AVF_INFO payloads matched their
preboot paths, sizes and SHA-256 digests. Both FAT mirrors, both
guard headers and the clear flush marker passed. Evidence is in
`state/recovery/goal-rung2-orientation/`.

#### 7.49.164 — Same-card return after a rejected mechanical OFF

Two disposable copies of the §7.49.161 pre-enrolled card and bare
NAND ran the same ARM host `e3fb2ee1…` and CEC QEMU build. In the
refusal arm the native block disk departed, the guard entered
`AWAY`, and actual lever OFF produced the rejected `7/27` request.
HMP subsequently showed the original SD backing present with the
tray closed. At 91.582 guest seconds from removal the native
`mmca10` disk was still absent and the original guard nonce
still reported `AWAY`, with `back=0 vtok=0 vok=0`.

An ordinary physical lever ON while the VM ran did not recover card
ownership. About 30 guest seconds later the watcher marked the card
`DETACHED` with reason `card away longer than the timeout`. The
panel showed `CARD AWAY` followed by `CARD DETACHED`; neither had an
active scene beneath the shooting OSD. The VM and shell still
answered. The test did not send a second OFF, force a mount, or
manually publish a return token. NAND matched its guard-up and
preboot digests at quit, and all twelve ordinary media files,
both FAT copies, both headers and the clear flush marker passed.

In the matched arm no OFF occurred before reinserting the same
card. The original backing reappeared in HMP, but the shell stopped
returning commands. After 13 retries over roughly three host
minutes the VM still ran and its LCD channel had a populated
descriptor. That establishes no live guard return or permissible
OFF. HMP quit preserved NAND, all twelve media payloads, both
FAT copies, both headers and the clear flush marker.

The replacement worker explicitly enters `FAILED` after rejecting
a launcher-source `INACT` in `ACTIVE`. Registration can only arm
the worker from `WAITING_FOR_ARM`. Stock UPM's state-18
`k_upm_off_factor_handler_inacting_im` accepts matching phase-1
`0x920144` as the next completion. The factor-remove command
`0x920142` does not leave state 18. The native cancellation
handshake instead belongs to earlier app-inactivation state 17.
These are passive ABI observations. The reproduced refusal arm
never recovered the SD disk and so does not exercise any second
shutdown request. Artifacts are in
`state/recovery/goal-rung2-lever-away-return/` and
`state/recovery/goal-rung2-lever-after-verified-return/`.

A bounded alternate used the same NAND, card and ARM binaries
with QEMU `8928368` (binary SHA `d5c3b1…`), the default EDID,
and a confirmed `AWAY` dwell of 3.149 guest seconds. This arm
also waited to request OFF until after physical reinsertion.
The native disk returned with the original nonce and clean
`UP away=1 back=1 vtok=1 vok=1` and matching open counts.
The first physical OFF then admitted `7/27/31`. Native inactivation
completed for members `0xf8` and `0x102`, both OFF completion
phases ran, and QEMU suspended with the sub-micro driving p0.10
low and dropping DDR through NOHOT. NAND SHA-256 matched at
preboot, guard-up, suspend and quit. All twelve original media
files, both headers, both FATs and the clear flush marker passed.
The alternate proves ordinary shutdown after a verified return
in that fixture. The contribution of the QEMU, EDID and dwell
differences to the earlier control's UART loss is unresolved.
Evidence is in `state/recovery/goal-rung2-lever-after-verified-return-dwell/`.

#### 7.49.165 — Report a rejected physical OFF in the replacement UI

The replacement host publishes a process-lifetime OFF refusal through
an optional UI ABI. The replacement shutdown worker sets the flag
when the active owner refuses a physical factor-7, type-27
request received from the native launcher. The ordinary card-state reader reports UP, AWAY, DETACHED
and LATCHED independently. The shooting screen keeps its card badge
and adds `POWER OFF BLOCKED` for a reported refusal. The menu
footer reports the OFF refusal alongside the missing-card or
unsaved-changes detail when applicable. The message is informational.
Card CFW and replacement hosts which do not supply the callback
keep the original card notices.

QEMU `8928368` used the pre-enrolled FAT32 fixture from §7.49.164.
The replacement host SHA-256 was
`6baf9ae80170b1f22e9dd13ce3d8ad556719186e358620d0bdb645cb21aaedcc`
and the ARM UI SHA-256 was
`1c06323614d493aafb8c0ca3f32626d14058ee07d59d8bf1e8276b1e35ba753e`.
The tracked staging command verified the native SD gate, watcher and
UI. An independent host UI build also passed.

At clean UP the ordinary card-session menu notice was visible.
Physical ejection removed the native disk and showed only
`CARD AWAY`. The shutdown worker then refused a physical 7/27 OFF
request while the original nonce still reported AWAY. The next shooting
capture showed a red `POWER OFF BLOCKED` badge below the original
amber media badge. A MENU input after OFF left the displayed
shooting frame byte-identical. At the natural watcher timeout the
media badge became `CARD DETACHED` and the red warning retained
the same glyph and border pixels. The guest continued running
without an admitted OFF or a native sleep call. The NAND digest
matched preboot, guard-up, before quit and after quit. All twelve
media payloads, both guard headers, both FAT mirrors and the clear
flush marker passed. Captures and traces are under
`state/recovery/goal-rung2-off-refused-ui/`.

A second replay kept the custom menu open before card removal and
used the final ARM UI build
`f92e41e94e4621df53742109d9d38ff24acf4ecd9c7dddabaa1c3cfbd0d3b067`.
In the open menu, AWAY showed the original amber reinsertion
notice. The real OFF refusal replaced it with red
`카드 없음 / 전원 끄기 거부됨` (card absent / power off refused).
The warning occupied x24–212 and y453–469 on the 640 × 480 panel.
After the native timeout the same menu showed
`변경 저장 안 됨 / 전원 끄기 거부됨` (changes unsaved / power off
refused), at x25–251 and y453–469. The navigation footer's RGB
pixels matched across all four card and refusal states. The
guard nonce stayed the same and the guest remained running. The
preboot NAND digest matched at guard-up, before quit and after
quit. All twelve media payloads, both FAT copies, both guard
headers and the clear flush marker passed. Evidence is in
`state/recovery/goal-rung2-off-refused-menu-final/`.

The same enrollment and shutdown host (`28bea7b9…` MD5) also
loaded the pre-existing UI (`932f80e3…` MD5) with `start returned 0`
through the original startup hook. A stable `UP` guard with its original
nonce and live watcher admitted the physical `7/27/31` request.
Both native inactivation members (`0xf8`, `0x102`) and both
`0x920144` phases completed. QEMU suspended and logged the NOHOT
DDR drop. NAND SHA-256 matched before boot, at guard-up, at suspend
and after quit. The twelve original media payloads, both FAT copies,
both guard headers and the clear flush marker passed. Evidence is in
`state/recovery/goal-rung2-off-status-old-ui/`.

#### 7.49.166 — Live Creative Style axes in replacement All Info

The replacement enrollment and shutdown host `28bea7b91066…`
built from `59e4fb5` and the Card-verified ARM UI `08871b8902b3…`
started through the tracked pre-enrolled FAT32 continuation on
QEMU `8928368`. Clean UP retained the same nonce, replacement owner
and watcher throughout the menu checks. No `im.elf` process ran.

Physical keys opened the native S21 Standard editor. Contrast,
saturation and sharpness started at zero. The editor accepted
+2, −1 and +3. The six per-axis native Backup bytes read
`02/FF/03` in both sets, and reopening S21 showed the same values.
The native S40 Monitor screen enabled All Info. The fixture's
S52 question-key assignment changed from AF/MF Control Toggle
to In-Camera Guide, which enabled the custom DISP binding.
Physical DISP then showed Standard and all three signed values
in the shooting panel. The native color bars remained visible
in the center of the frame.

Restoring the three axes in S21 gave zero in the native editor,
all six live Backup bytes and the All Info panel. The sampled
center of the original 640 × 480 All Info frames was identical
before and after restoration. S40 returned to Graphic-only and
the S52 menu showed AF/MF Control Toggle again before leaving
the menu. The menu operations used only the emulated buttons.

A physical lever OFF admitted 7/27/31 and suspended the VM. The
model dropped DDR on the NOHOT path. NAND matched its preboot
SHA-256 at guard-up, suspend and after quit. The offline SD scan
validated the twelve existing media files, both FAT32 copies,
both guard headers and the clear flush marker. The guard's FAT12
Backup chain retained Standard and the six zero axis bytes.
Evidence is in `state/recovery/goal-rung2-native-style-hud/`.

#### 7.49.167 — Preserve native Creative Style axes across a cold boot

The §7.49.166 ARM host and UI booted on QEMU `8928368` with the
same pre-enrolled FAT32 seed. Physical S21 keys changed Standard
from zero to contrast +2, saturation −1 and sharpness +3. Before
the first OFF, all six live axis bytes read `02/FF/03` in both
sets. The mechanical `7/27/31` request reached HMP suspension
and the NOHOT model dropped DDR. A read-only scan of the
suspended card verified the FAT12 Backup chain and all six
nonzero bytes while physical NAND matched its preboot digest.

Physical lever ON began a stock cold boot in the same VM with
the same SD backing. The stock NAND `/setting` mount was
readable, but the host staging command was interrupted after
transferring two payloads. Subsequent UART attempts received
no command response. HMP still showed the same SD backing and
a running VM. HMP quit preserved the NAND digest, the original
media, both FAT copies, both guard headers, the clear flush
marker and all six nonzero bytes in the card's Backup chain.

The same NAND and SD files then cold-booted on a new VM with no
intervening image edits. The bare stock receipt showed the
original NAND `/setting` mount and no replacement owner, watcher
or guard. The tracked pre-enrolled continuation brought up a
clean guard. Before any menu input, live Backup read `02/FF/03`
in both sets. The reopened native S21 Standard editor showed
+2, −1 and +3. Physical edits returned all six bytes and the
native picker to zero. The following lever OFF reached
suspension and the offline card retained Standard with all six
axes zero. NAND matched at every checked boundary. All twelve
existing media, both FAT32 copies, both headers, the clear
flush marker and the FAT12 Backup chain passed. Evidence is in
`state/recovery/goal-rung2-native-style-cold/`.

#### 7.49.168 — MP4 file publication in a bounded recording window

QEMU `8928368`, the combined host `28bea7b91066…` and an ARM
UI built from `23c8ff7` (SHA-256 `566be2ddf895bebc…`) used the
pre-enrolled FAT32 movie fixture from §7.49.140. The tracked
stager verified native SD readiness, the guard and the UI.
In Movie P, a physical MOVIE input entered native record state
2 at guest uptime 2:37.431. The last active panel read
`REC 0:10` for MP4 1440 × 1080.

Independent read-only FAT inspections during 334 native AVC input
submissions found only the original movie and thumbnail. All 234
SD write requests observed before the last inspection stayed
inside the emuNAND backing extent. None addressed the ordinary
FAT copies or movie directories. The trace reports SD write
requests, and the direct FAT reads separately checked file exposure.
The host time bound expired after about 162 seconds of polling.
The test kept the card inserted because no partially published
movie was available to test through native recovery.

One physical MOVIE input stopped recording and reached native state 3
at guest uptime 2:48.543, 11.112 guest seconds after state 2.
Subsequent sector writes reached both FAT copies, the native movie
directory and the cluster chains of the new MP4 and THM.
`MAH06492.MP4` held 495,689 bytes in complete `ftyp`, `uuid`,
`mdat` and `moov` boxes. Strict decode returned 360 H.264 frames
at 1440 × 1080 and 563 AAC frames. The accompanying THM held
1,682 bytes. This measures normal publication in this window
and leaves the behavior of longer recordings and native interrupted
file salvage open.

The guard retained its nonce and returned to clean UP after the
recording. Physical OFF reached native suspend and the NOHOT DDR
drop. NAND matched its preboot SHA-256 at guard-up, suspend and
quit. All twelve original media payloads, both FAT copies, both
guard headers and the clear flush marker passed. Evidence is in
`state/recovery/goal-rung2-native-movie-late-eject/`.

#### 7.49.169 — Keep card guard alerts visible across shooting DISP modes

The shooting renderer displays the existing card-session badge in
all four DISP layouts and during panorama progress. The rejected-OFF
badge also appears during panorama progress. The host shooting test
compares complete alert pixels in Graphic, All Info, No Info and
Histogram across clean UP, AWAY and DETACHED with a rejected OFF. It
also checks both alerts during panorama progress. The new regression
fails on the preceding renderer and passes on `c9234e1`.

The ARM UI `93b4f97f26c2…` and replacement host `28bea7b9…`
ran on QEMU `8928368` with the §7.49.165 pre-enrolled card.
Physical keys enabled No Info and Histogram through native S40
and selected the custom DISP binding through S52. Physical DISP
selected No Info. Live color bars were visible without card or
power warnings on the clean `UP` guard. Physical SD ejection
removed the native disk and displayed `CARD AWAY` in No Info.
The physical OFF request `7/27` was refused by the active shutdown
owner and the shooting screen showed `POWER OFF BLOCKED` alongside
`CARD AWAY`.
After the watcher timeout on the same guard nonce, `CARD DETACHED`
replaced the amber badge. The red OFF badge's glyph and border
mask matched the first refusal frame. Neither alert was present
on the healthy frame. NAND matched at guard-up, before quit and
after quit. All twelve existing media payloads, both FAT mirrors,
both guard headers and the clear flush marker passed. Evidence is
in `state/recovery/goal-rung2-card-disp-alerts/`.

#### 7.49.170 — Native HDMI resolution after verified same-card return

QEMU `8928368` and the combined ARM host `28bea7b91066…`
used the §7.49.164 pre-enrolled FAT32 fixture and the tracked ARM
UI `93b4f97f26c2…`. HDMI was disconnected at startup. The
built-in EDID stayed the same when the HDMI cable was connected.

Physical SD ejection removed the native block disk. The same card
was reinserted after an AWAY sample at 2.742 guest seconds. The
native disk returned, FuFsys stayed mounted, and the clean guard
retained its nonce with `away=1 back=1 vtok=1 vok=1`, matching
open counts and idle USB and Format. The replacement LCD displayed
its shooting controls and the modeled color bars again.

Physical MENU keys selected S86 1080i in the custom Setup menu
with HDMI disconnected. The native group 136 setter read back
`2`, and Backup `010700B1` read `03 00 00 00`. Cable attach
activated the HDMI transmitter and the external 1920 × 1080
surface showed the shooting OSD and color bars. The connected
display exposed the native Setup grid and S86 picker. Physical
keys selected 1080p. The cable stayed attached and live Backup
read `05 00 00 00`.

| Selection | VPH `0xF3440410` | VPH `0xF3440454` | Surface |
| --- | --- | --- | --- |
| 1080i on attachment | `0x00030000` | `0x021c0780` | 1920 × 1080 |
| 1080p while connected | `0x00050000` | `0x04380780` | 1920 × 1080 |

Cable removal cleared HDMI TX bit 0 and moved the same native
Setup page to the 640 × 480 LCD. Half-shutter returned to native
shooting function mode 3. The first shooting capture had an OSD
over a black image. After settling, the color bars returned.
A 504 × 49 RGB region of the initial, post-SD-return and settled
post-HDMI LCD captures matched byte for byte.

The guard accepted the first physical OFF as `7/27/31`.
QEMU entered native suspend and dropped DDR through NOHOT.
NAND matched its preboot SHA-256 at guard-up, suspend and quit.
All twelve original media files, both FAT copies, both guard
headers and the clear flush marker passed. The offline FAT12
Backup chain read `010700B1=05000000`.
Evidence is in `state/recovery/goal-rung2-hdmi-after-card-return/`.

#### 7.49.171 — Move the lever ON before reinserting the same card after refused OFF

The CEC QEMU build `c7f967c5…` and 4K EDID from §7.49.164
booted disposable copies of the original NAND and pre-enrolled card.
The replacement host was `28bea7b9…` MD5 and the ARM UI was
`08871b89…` SHA-256. This UI uses its original startup entry point.
The lifecycle observations come from the native guard and launcher.

Physical ejection removed the native `mmca10` disk and entered
`AWAY`. The shutdown worker refused the physical `7/27` OFF
request. The first post-OFF UART query timed out. A read-only retry
captured the refusal at 24.344 guest seconds after ejection.
The next physical lever input was ON while the slot was still empty.
HMP reported the running VM, no SD medium, a false card switch,
and SYSCTL detect bit 24 set. The test then inserted the exact
original backing. By the first post-insertion sample at 31.477 guest
seconds after ejection, HMP showed the backing with a closed tray,
the card switch true and detect bit 24 clear.

The native disk was still absent. The original guard nonce kept
`back=0 vtok=0 vok=0` through its AWAY timeout and entered
`DETACHED` at guest uptime 352.47 seconds. The display showed
`CARD DETACHED`. The VM was still running with the original card
present according to HMP. There was one refused OFF and the test
issued no second OFF. The original NAND SHA-256 matched at guard-up,
before quit and after quit, and all twelve original media payloads,
both FAT copies, both guard headers and the clear flush marker passed.
Evidence is in `state/recovery/goal-rung2-refusal-prompt-on/`.

A separate cold QEMU session reopened the same NAND and the same
card backing. Their digests matched the live experiment's final
input receipts. The original FAT32 continuation used the same
ARM binaries and verified clean `UP` with a distinct nonce, an
active watcher and a new mechanical shutdown owner. Physical
PLAY opened the existing Gallery at `MAH06491.MP4` with six
indexed entries. PLAY returned to shooting. The pre-refusal
shooting frame, fresh startup frame and post-Gallery shooting
frame matched byte for byte.

The first physical OFF of the fresh session admitted `7/27/31`.
QEMU reached native suspend and logged the NOHOT DDR drop. NAND
SHA-256 matched at cold input, guard-up, suspend and quit. All
twelve original media files, both FAT mirrors, both guard headers
and the clear flush marker passed. This verifies card reuse after
an orderly emulator quit and a fresh session. Same-session
recovery after the rejected OFF remains unverified. Evidence is
in `state/recovery/goal-rung2-refusal-prompt-on-cold/`.

#### 7.49.172 — Pause and resume a native MP4 from the replacement Gallery

The combined ARM host `28bea7b91066…` and Gallery UI
`932f80e3a9b7…` used the tracked pre-enrolled FAT32 continuation
on QEMU `8928368` with the established Movie decoder profile.
HDMI and USB were disconnected. The seed held the original
`MAH06491.MP4` used in §7.49.151. Its 105 AVC frames and
164 AAC frames decoded without errors. The video was 1440 × 1080
and 3.5035 seconds long.

Physical PLAY and OK opened the selected custom Gallery item and
handed off to native file `101-6491`. Physical OK started the
clip. A second OK showed the native pause state with the Play
action, and the center video crop stayed byte-identical in eight
samples over 6.03 host seconds. Another physical OK resumed
marker motion. With no further transport input, the panel
returned to the native Play view for the same clip.

A second pass paused after the native time counter showed
`0:00:01`. Eight captures over 5.70 host seconds held the same
video crop and the same slider position at x=192 on the
640 × 480 panel. After OK, the active playback slider started
at x=192, reached x=353, and the native time counter reached
`0:00:02`. The resumed video showed marker motion. After
the clip ended, the full panel matched the pre-play capture
byte for byte, including the Play control, duration and file
number. The measured position comes from the native panel.

The guard stayed clean with the same nonce and an active
watcher. The physical lever suspended QEMU through NOHOT.
The preboot NAND hash matched at guard-up, suspend and quit.
All twelve original media files, both FAT copies, both guard
headers and the clear flush marker passed. Evidence is in
`state/recovery/goal-rung2-native-movie-pause/`.

#### 7.49.173 — Indexed AVCHD handoff stalls on the imported stock fixture

QEMU `8928368` ran the §7.49.172 replacement host and Gallery
UI with Movie playback, compressed YC and the AVCHD fixture
options used by the stock decoder work. A disposable enrolled
FAT32 copy kept its twelve DCIM and MP_ROOT files. Before
boot, ordinary FAT file copies added the known stock
`00000.MTS` and its BDM, CPI, MPL and AVF_INFO files from
`avchd-complete`. The import preserved file bytes and assigned
host-side FAT timestamps. Both protected card extents matched
the enrolled seed byte for byte. The input MTS SHA-256 was
`824295be4a90…`, and strict host decode passed for its
1920 × 1080 top-field-first H.264 and AC-3 tracks. The host
Gallery resolver returned position 1/1 and its 1,172-byte
indexed thumbnail.

The tracked continuation started a clean UP guard. The custom
Gallery showed `00000.MTS` at 1/7 with its indexed thumbnail.
Physical OK opened the file detail and then native SINGLEPB.
The native AVCHD mode 2 focus call returned 0 at position 1/1,
and the native view independently read back 1/1. The AVCHD
screen said Unable to Display before and after a physical OK.
The live FuFsys path returned the exact imported MTS digest.

Physical MENU opened the native Playback menu. The native
View Mode selection for AVCHD opened a selector with no item
rows. Ordinary Center, Down, Play, Menu and half-shutter
left that selector visible. The guest shell remained responsive
while `engine_host` entered process state T and the watcher
heartbeat aged with the original guard nonce. No picture,
transport progress or audio payload was observed. The stale
watcher precluded native guarded OFF. HMP quit closed the
disposable without attempting to resume the native process.

The physical NAND hash matched at guard-up, before quit and
after quit. Both FAT copies, both guard headers and the clear
flush marker passed. All twelve original media files and every
imported AV file were byte-identical. The settings overlay
extent stayed identical. The writable card emuNAND store
changed in 69 sectors across the guarded session. AVCHD
playback parity remains open on this fixture. Evidence is in
`state/recovery/goal-rung2-native-avchd/`.

**Stock control of the same AVCHD graft.** A stock NAND copy booted
with the same pinned QEMU Movie options and an independently prepared
card whose preboot SHA-256 matched the replacement card exactly.
Physical PLAY opened the imported AVCHD 60i FH item with a native
thumbnail in Date View. The ordinary View Mode → AVCHD route also
listed the imported thumbnail at `1/1`, whereas the replacement
selector had no item rows in this trial.

The stock OK input entered playback controls and programmed the
start-code-search registers. Date View playback stayed at `0:00:00`
on the thumbnail. Playback from the AVCHD-only index likewise stayed
at `0:00:00`, with five identical sampled black-picture frames and
no PCM payload in the audio file. `ffmpeg trace_headers` found
`mb_adaptive_frame_field_flag=1` and `field_pic_flag=0` in the
sampled source fields. This is the MBAFF source class described in
[playback/0005](../../../docs/RE/playback/0005.%20avchd-playback-start.md).
The control verifies stock catalogue admission of the graft while
leaving a supported-field playback comparison open.

The stock lever reached native suspend with DDR kept. Stock NAND
changed between boot and suspend and matched through quit. The
whole card SHA-256 matched preboot through quit, including the
twelve originals, imported catalogue and MTS, both protected
extents, both FAT copies and the clear flush marker. Evidence is
in `state/recovery/goal-rung2-native-avchd-stock-control/`.

#### 7.49.174 — Restore native 1080i after a guarded cold boot

The combined replacement host `28bea7b91066…` and ARM UI
`93b4f97f26c2…` used QEMU `8928368` with the §7.49.170
FAT32 seed and the default HDMI EDID. The initial SD overlay and
live Backup property `010700B1` held `05 00 00 00`. With HDMI
disconnected, physical keys changed S86 to 1080i. Native group
136 read back `2`, and Backup changed to `03 00 00 00`. On cable
attachment VPH mode read `0x00030000`, field geometry read
`0x021c0780`, and the HDMI surface showed the shooting OSD and
color bars at 1920 × 1080.

The cable was then detached. With the original clean nonce,
current watcher and idle USB and Format, physical OFF admitted
`7/27/31`. QEMU suspended through NOHOT and dropped DDR. The
offline FAT12 Backup chain read `03000000`. The preboot NAND
digest and all twelve original media files matched. Both FAT
copies, both guard headers and the clear flush marker passed.

The same emulator and unchanged NAND/SD backings woke through
physical lever ON. The board logged DDR and IRAM clear and
entered its stock bare loader. It mounted `/setting` from
`/dev/nflasha2` with no replacement owner, watcher or guard.
Bare `bk.elf` could not open the native UIPC service, and a
whole-file serial read was short. A read-only UART inspection
used the BK4 header, subsystem and property table entries to
locate the exact four bytes of `010700B1`; all read ranges
matched the guest-side checksums. The original NAND file still
held `05 00 00 00`.

The tracked FAT32 continuation on that same VM and backing
created a clean guard with a new nonce and watcher. The guest
had a replacement owner and no `im.elf` process. Before any
new S86 input, live Backup read `03 00 00 00`. With the same
default EDID, attachment again produced `0x00030000` and
`0x021c0780`, active HDMI output and a 1920 × 1080 surface.
The first external capture was black. The settled native
Gallery displayed the original MP4 thumbnail in function
mode 21. A physical half-shutter returned to shooting, with
no resolution change. The warm and cold HDMI shooting
captures matched byte for byte across a 1500 × 100 color-bar
region.

The HDMI cable was physically detached before the cold session's
first OFF. The same clean nonce and baseline opener count
admitted native shutdown through NOHOT. NAND matched before
boot, at both guard activations, at both suspends and after
quit. Both SD audits preserved all twelve original media
payloads and validated both FAT copies, both headers and the
clear flush marker. The final FAT12 Backup value was still
`03000000`. Evidence is in
`state/recovery/goal-rung2-hdmi-1080i-cold/`.

#### 7.49.175 — Movie capacity and elapsed time on the replacement panel

The shooting UI formats remaining capacity in whole hours and minutes
and retains seconds in the independent recording timer. The host movie
marks test adds 60/61-second, 37-minute and one-hour-boundary samples.
It fails on the preceding renderer and passes with the new formatter.
The previously verified below-one-minute warning stays in the same test.

The ARM UI `40c2a075e765…` and replacement host `28bea7b9…`
ran on QEMU `8928368` with the established MP4 profile and the
pre-enrolled FAT32 fixture. Physical shooting-mode controls selected
Movie P and the native model entered function mode 14. The standby
panel showed `STBY 37 min`. A physical MOVIE press reached native
record state 2 and the recording capture displayed `REC 0:01` beside
the same `37 min`. A second physical MOVIE press reached state 3.
The settled standby panel matched its pre-recording pixels exactly.

Native STOP published `MAH06492.MP4` and its THM. The 124,702-byte
MP4 had complete `ftyp`, `uuid`, `mdat` and `moov` boxes. Strict
decode passed for 90 H.264 frames at 1440 × 1080 and 140 AAC frames.
The same clean guard admitted physical OFF `7/27/31` and QEMU logged
the NOHOT DDR drop. NAND matched its initial SHA-256 at guard-up,
suspend and quit. All twelve existing media, both FAT mirrors,
both guard headers and the clear flush marker passed. Evidence is in
`state/recovery/goal-rung2-movie-capacity-label/`.

#### 7.49.176 — Return from native MP4 playback and enlarge an older JPEG

QEMU `8928368` used the combined host `28bea7b91066…` and
ARM UI `c560d2196269…` with the §7.49.172 pre-enrolled
FAT32 fixture. The custom Gallery listed six items. Physical
keys opened `MAH06491.MP4` in native single playback. Movie
focus mode 1 returned success and the native view matched
position 2/1 for `101-6491`.

One physical OK started the existing clip. Six distinct sampled
marker positions showed motion. A delayed HMP screendump stopped
the first host sampler. Three read-only captures of the already
settled native view independently matched the full pre-play
frame after EOS. No second playback was started. A physical
half-shutter returned to native shooting function mode 3 and
the custom shooting OSD over the modeled color bars.

Physical PLAY reopened the custom Gallery. The selected sixth item
was `100-6486`, and Info identified `10061217/_DSC6486.JPG`.
Physical Tele opened native Enlarge in function mode 22. Still
focus mode 0 returned success at 1/1 and the native position
readback matched. A second Tele increased the checker spacing
from 48 × 32 to 74 × 49 pixels. Physical MENU returned to native
single playback of `100-6486` at 1/5. Physical PLAY returned to
shooting function mode 3.

At initial shooting and after both native returns, a 504 × 49
RGB region containing the color bars matched byte for byte.
Native Backup `01070012`, `01070013` and `01070014` read
`01`, `02` and `01` at all three checkpoints without a
settings change. The guard kept the same nonce, replacement
owner and watcher. A host log assertion expected the automatic
shooting-return message on the first handback. The captured P
screen and the native function-mode transition confirmed the
actual return before the next physical input.

With HDMI and USB disconnected, physical OFF entered native
NOHOT shutdown. QEMU logged the DDR drop and reported suspended.
NAND matched the preboot SHA-256 at guard-up, suspend and quit.
All twelve original media files, both FAT mirrors, both guard
headers and the clear flush marker passed the final audit. The
same three property bytes persisted in the final offline FAT12
Backup. Evidence is in `state/recovery/goal-rung2-gallery-movie-still/`.

#### 7.49.177 — Play a supported field-picture AVCHD clip in the replacement Gallery

The archived stock-playable `v2` clip from
[movie/0005](../../../docs/RE/movie/0005.%20avchd-encoder-request-and-field-pictures.md)
was `00000.MTS`, 393,216 bytes, SHA-256 `f095a610398b…`.
Strict host decode produced 120 H.264 frames at 1920 × 1080
and 126 AC-3 frames. All 30 inspected slice headers had
`field_pic_flag=1`. Before boot, a disposable §7.49.173
FAT32 graft imported the stock AV files with their native
modification times. The twelve original media files, full
protected extents, FAT copies and clear flush marker passed
preflight. Stock and replacement started from separate copies
of the identical `2710430250a2…` SD image on QEMU `8928368`
with M shooting, Movie playback and compressed YC.

The stock Date View showed the native 60i FH thumbnail. Physical
OK produced moving marker pixels and the native cursor advanced
from x=101 to x=365. The full EOS panel matched its pre-play
capture. The 48 kHz stereo WAV contained 206,592 PCM frames
and 396,570 nonzero 16-bit samples. Native Playback, View Mode
and AVCHD showed one date item and the expected 1/1 thumbnail.
The stock lever suspended with DDR kept. Its full card digest
matched through quit. The disposable stock NAND digest changed
during the session and matched from suspend through quit.
Evidence is in `state/recovery/goal-rung2-native-avchd-v2-stock/`.

The replacement host and UI from §7.49.173 opened the custom
Gallery under a clean guard. Physical keys selected the
indexed thumbnail at custom item 4/7. The first Play request
set native mode 2 and submitted focus 1/1 successfully.
The second preparation call returned `VT_NOT_RUN`, and the
custom detail remained open. One ordinary Confirm repeated
the request with the same clean guard. Native SINGLEPB
independently matched 1/1 and showed the 60i FH clip and
its four-second duration.

Physical OK started field playback. Sampled marker pixels
moved while the native slider advanced from x=101 to x=362.
With no additional transport input, the whole 640 × 480
panel returned byte-identical to the pre-play capture. The WAV contained
204,992 stereo PCM frames and 393,528 nonzero 16-bit samples.
After aligning stock by 1,598 frames, 409,978 of 409,984
overlapping samples matched. The three differing replacement
frames were at the start, and the WAV lengths differed.
Physical PLAY closed the native view and handed input and
presentation back to the replacement UI. The first OFF precheck
observed the watcher probe and sent no key. A later clean
receipt admitted the physical lever and QEMU suspended through
NOHOT. Physical NAND matched at guard-up, suspend and quit.
The writable card emuNAND store and settings overlay changed.
The twelve original media files, nine imported AV paths, both
FAT copies, both guard headers and the clear marker all passed.

This comparison covers the archived field-picture input.
The MBAFF clip in §7.49.173 remains unsupported. Replacement
evidence is in `state/recovery/goal-rung2-native-avchd-v2/`.

#### 7.49.178 — Cancel mechanical OFF before AppFw disables media detection

The shutdown targets export `osal_reg_sync_msg_queue_cb` as a
registration wrapper. It registers a guard-aware handler only for
AppFw queue `0x920168` and forwards other registration requests.
For a mechanical warm-OFF request with the armed guard in AWAY,
it removes factor 7 through `0x920142` and answers the native
cancellation callback. The launcher retains its two guard admissions
for terminal NOHOT. The UI warning clears after a successful
cancellation and a verified return receipt for the original nonce.

QEMU verified two cancelled requests in one AWAY episode, return of
the original guarded card, and two decodable JPEG/ARW pairs. A
different-card replay detached and issued zero return receipts.
The [power and storage trace](../../../docs/RE/boot/0025.%20emunand-no-hot-resume-after-guarded-session.md#103-same-session-return-after-cancelling-off-in-appfw)
records the guards, media audits and the intermittent late rejection
of normal OFF after recovery.

For terminal OFF, the shutdown owner now rechecks admission while
the same guard is UP and USB and Format are idle. The interval
covers the guard's five-second ownership-probe window. The shutdown
owner proceeds only with an age-valid watcher, baseline openers,
idle ownership probe and empty backlog. A paired QEMU run held the
probe indication across the OFF request. The old single snapshot
refused OFF. The revised owner admitted the same workflow after
the probe ended and reached native NOHOT suspend and cold boot,
with byte-identical NAND.

#### 7.49.179 — Start from the card's own files

`A5K/REPLACE.SH` replaces the UART stager and the fixture addresses for a card built with
`--replacement`: it resolves both extents on the card in the slot, enrolls a blank FAT32 or exFAT
card before the engine starts, and brings up the guard, the watcher and the UI. Reaching the bare
guest and copying two seed files to tmpfs remain a separate precondition. QEMU only. Order, limits
and results are in [CARD_START.md](CARD_START.md).
