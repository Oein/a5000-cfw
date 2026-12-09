# Custom UI replacement architecture (inject → standalone → full replacement)

> **Design document.** Target chosen by the user (2026-12-09): the **end goal is a
> full `im.elf`-free replacement (rung ②)**, reached **incrementally starting from a
> standalone UI process (rung ①)**. Everything is built and verified in the QEMU
> `sony-a5000` emulator first; any real-device step is gated by CLAUDE.md §1 (zero
> brick risk) and the precondition checklist in `REPLACEMENT_TRANSITION_PLAN.md §1`.
> This document defines the architecture and the RE agenda; it does not itself touch
> a device.

## 0. The key fact: the UI is already ours

Track B's `packages/custom-binary-app/uicore/` is a **platform-independent UI core**
(canvas, gfx, screens, model) with a `platform/host/` simulator. "We implement the
UI" is therefore **largely already done**. The reason the current approach is called
"inject" is **not** that the UI lives inside `im.elf`'s code — it is that the
*platform adapter* which binds our UI to the screen, input and camera is implemented
by **ptrace-injecting** `a5kinproc.so` into `im.elf` (`platform/a5000-inproc/`).

So moving from "inject" to "we implement it entirely" is, at its core, **swapping the
platform adapter** — not rewriting the UI. This document is about that adapter and the
engine-session plumbing underneath it.

```
            uicore/  (canvas · gfx · screens · model)        ← unchanged across all rungs
                              │  platform.h interface: Input · Display · CameraControl · Storage · SysAction
      ┌───────────────────────┼────────────────────────────┐
  platform/host         platform/a5000-inproc        platform/a5000   (ALREADY EXISTS = rung ①)
  (simulator)           (ptrace into im.elf)          (own process; im.elf hosts engine)
                                                              │
                                                      full replacement (rung ②)
                                                      (our binary IS the app; no im.elf)
```

**Rung ① is not greenfield — `platform/a5000/` already implements it.** It is a
self-contained process (`main.cpp` with its own entry + crash-safety signals) wiring:
`camera_sdcom.cpp` (CameraControl as an **SDCom client**: component id 2, queue
`0x1540432`), `display_rigel.cpp` (Rigel window server), `input_a5000.cpp` (evdev
`/dev/input/event0`), `sys_a5000.cpp`, `keymap.cpp`. By design it is **brick-safe**:
`camera_sdcom` connects only when the daemon is already in app mode (`connect()` → rc
`-5` = "not app mode" otherwise) and **never sends a state-changing message** (no
`OpenCamera 0x1000`) — it reads/sets on top of the session the stock app already holds.
So the rung-① task is **reviving and bringing `platform/a5000` up in the emulator**,
not writing a new adapter.

## 1. The three rungs

| Rung | What runs | im.elf | New platform adapter work | New RE | Brick tier |
|---|---|---|---|---|---|
| **① standalone process** | our UI as a **separate process**; `im.elf` stays alive as the **engine-session host** (holds the camera open, D2A done) | runs, **UI suppressed** | own-process display (VDF/`/dev/mem` or GRM), input (evdev/InfraDial without ptrace), camera reads via SDCom | im.elf UI suppression; stable engine reads from a non-owner process | **low** (RAM; reboot recovers) |
| **② full replacement** | our binary **is** the app; `im.elf` does **not** run | **not started** | everything in ① **plus** engine-session bringup: trigger D2A, open SDCom as the session owner, set up the liveview dataflow | ⚠️ **the D2A trigger** (who/what makes the daemon enter state 5) — `sdcom/0001 §6 #1`, the top-priority unknown | **high when persisted** → §1 gate |

Rung ① is the natural next step from the working inject build (STATUS): same `uicore`,
same VDF/input/SDCom mechanisms, but the adapter runs in its own process instead of
inside `im.elf`. Rung ② is the end goal; it is gated on the engine-session RE below.

## 2. Why ② is hard: the engine session, not the UI

`im.elf` is not merely "the stock UI app" — it is the **app shell** that brings the
camera engine into *app mode* and owns the SDCom session. From `sdcom/0001`:

- SDCom (daemon queue `0x1540432`) accepts client connections **only in state 5/9**
  ("Scalar active"). The transition into state 5 is **D2A** (device→app):
  `onD2ARequested → openSDCom() → onD2ACompleted → setState(5)`.
- **No scalar binary calls `onD2ARequested`.** It is triggered from the **engine /
  `im.elf` Diadem view-mode layer** when the camera enters app mode. This is why a
  separate probe process could connect to SDCom *only while the stock app was in the
  foreground* (`sdcom/0001 §4`, `sdcom/0005`).

Consequences:

- **Rung ①** sidesteps this entirely: `im.elf` performs D2A and keeps state 5, and our
  process connects as an additional client (clients are distinguished by their own
  receive queue id — `sdcom/0001 §1` — so our reads do not disturb im.elf's session).
  The STATUS "in-proc engine read failed" issue is the ①-level problem to solve: our
  reads must go through the SDCom client path that works regardless of context
  (STATUS confirms `setparam 263 → SR_OK` works from the debug channel), not through
  an in-proc Engine object that is not the session owner.
- **Rung ②** cannot sidestep it: with no `im.elf`, **our binary must itself trigger
  D2A** (or reproduce whatever `im.elf` does to make the engine open SDCom). This is
  the single largest open unknown for the end goal and the focus of the RE agenda.

## 3. RE agenda for rung ② (the crux)

Ordered by how much each gates the end goal. All of this is static RE + emulator
observation — no device.

1. **The D2A trigger (TOP PRIORITY).** ✅ **LOCATED — see `docs/RE/sdcom/0007`.** D2A is
   driven by an **Arbiter (`ABT`) `SET_A`** notification, *not* an SDCom message: the
   engine's `ScalarView` lifecycle (`sub_38D4B0` OpenScalar → `sub_38D934` ctor →
   `ABT_set_state(SET_A)` → `osal_snd_msg(queue 21562385)`) → arbiter → the daemon's
   `ArbiterObserver::updateCallback` (registered as arbiter resource `0x1540432`,
   `UCmd==2`) → `onD2ARequested` → state 5. `ABT_set_state` is **exported** by
   `libarbiter_proxy.so` and the receiver does **no sender authentication**. ✅ **Standalone
   feasibility now RESOLVED at the static level (0007 §5):** the arbiter state machine,
   the no-identity-check dispatch, the ScalarView gate's irrelevance, and the exact 436-byte
   `ABT_set_state_0` packet are all pinned; a replacement drives D2A with **1–3
   `osal_snd_msg` to queue 21562385** (BOOT_CMP if cold → optional APP_INFO → SET_A). **One
   gate remains, and it is emulator-testable (0007 §6):** which process hosts the arbiter
   worker — it must survive `im.elf`'s death (almost certainly a separate long-lived
   process, but unproven from the corpus). Settled by finding the owner of OSAL queue
   21562385 in QEMU. **Rung ② is therefore statically viable, pending that one experiment.**
2. **SDCom session ownership / app-slot occupancy.** `sdcom/0001 §6 #1`: does the
   engine still drive D2A when a non-Android, non-`im.elf` process occupies the app
   slot? What registration makes a client the *owner* (not just a reader)?
3. **Liveview dataflow setup.** ✅ **LOCATED — see `docs/RE/display/0010`.** Panel
   live-view is **app-driven, not DSP-autonomous**: `im.elf`/libObj issues an OSAL/VDF
   message set a replacement must reproduce — engine start (queue `196609`: SetEE eid
   `0x3003` / aspect / scn_mode event `0x1D`), VDF pin-graph connect (`_MSG_PIN_REQUEST_CONNECT`
   → pin-mgr `0x50004`, node `0x59000E`), VDF video-plane config (SetPath 0x400 /
   panel-out-on 0x100 / YUV layout 640×480 → `0x59000E`), and per-frame OSD ch53 submit via
   `vdf_if_port_send_update` (`sub_5dc3d4`). Note this corrects an earlier conflation: the
   `CameraSequenceDiadem` preview 299/300 path is the **Android/SDCom HAL** world, *not* the
   native display path. Remaining: exact pin-ID namespace + live ordering (runtime/emulator
   OSAL trace on queues `0x59000E`/`0x50004`/`196609`).
4. **App-mode entry sequence.** The ordered startup `im.elf` performs (ScalarInput /
   ScalarDaemon handshake → camera open → mode set) that our binary must replay.

### 3a. Rendering / responsiveness / GPU path (cross-cutting, all rungs)

The user flagged "Track B responsiveness + how GPU rendering should be done." **This
is already heavily RE'd** (`docs/RE/display/0001–0009`); the gap is **verification and
finishing the implementation**, not fresh investigation. Current state, with pointers:

- **GPU compositing: investigated and ruled out.** The CXD90014 *does* have a GPU with
  OpenGL ES (`grm_gles.ko`, `grm_ma.ko`, `WS_SubProcess.elf` = the Rigel window server).
  The stock UX draws the OSD with **GLES2** into a tiled buffer and moves it to the
  linear ch53 panel buffer via **PPF** (`0007`). But an in-proc GPU blit
  (`GRM_gpermRectblit`) + our own EGL context gives **≈0 benefit** over the CPU present
  once the mapping is fixed, so it is **not recommended** (`0001`, `0007`). A
  separate-process Rigel client **cannot reach the panel** during live view
  (`0004`, permanently closed).
- **Responsiveness: the fix is known AND already coded.** The bottleneck is the
  **strongly-ordered `/dev/mem` mapping (~8 MB/s)**. Sony is fast because it maps the
  same SDRAM through **`/dev/stream`** (stream.ko clears `L_PTE_MT` → non-cached
  **write-buffered**; no dcache clean, barriers only) (`0006`). This is **implemented**
  in `platform/a5000-inproc/display_rigel.cpp` (opt-in `wantStream`, `/dev/mem`
  fallback so a bad `/dev/stream` can never break the panel — brick-0, with the
  write barriers at end of `present()`).
- **What is actually missing (the "couldn't achieve responsiveness"):**
  1. **Device verification of the `/dev/stream` speedup.** ⚠️ The emulator **cannot**
     measure this — QEMU backs guest RAM with ordinary host memory, so the
     strongly-ordered-vs-write-buffered throughput gap that produces the 8 MB/s floor
     does not exist in emulation. Confirming the actual frame-time win is a
     **[DEVICE]** measurement (emulator can only check functional correctness of the
     path: open/map/present/barriers).
  2. **Full-screen ownership (funcMode 23) — an ①-only problem, MOOT in ②.** In the
     inject/coexist approach, detour-swap is **shooting-only**; MENU/DISP/playback drive
     ch53 through the stock widget path, so our menu is not shown in funcMode 23 (`0005`;
     note the "+28 vs +20" root cause was **withdrawn** — the real reason the swap fails
     in 23 is unconfirmed, but the fix sidesteps it). The fix — **block entry to funcMode
     23 (consume DISP) + disable the stock UpdateManager present via `mgr+100`** — is
     **already implemented** (brick-0, RAM-only): DISP-consume in
     `input_createevent.cpp` (`stockShooting_consumeDisp`) and `presentDisable()` toggling
     `UPDATEMGR_PRESENT_DISABLE_WORD` in `display_rigel.cpp`. Unverified bits are
     device-only (the exact DISP key code `A5K_DISP_KEY_CODE`; the 23-swap root cause).
     **Why it is moot in rung ②:** with no `im.elf`, there is no stock funcMode-23 view
     contending for ch53 — our binary owns the OSD submit path outright (path A /
     `SenserIf`-style full-screen record via `vdf_if_port_send_update`). So this
     workaround only needs to hold for the ① interim; the ② end goal replaces the
     contention with sole ownership (see RE item 3.3, liveview/display bring-up).
  3. **Per-row/dirty-rect present** as a CPU-side complement (`0002`).

→ Action is **enable+verify `/dev/stream` and finish the funcMode-23 path**, tracked in
`docs/RE/display/`, not a new RE from scratch.

## 4. Brick-safety and staging (unchanged from the transition plan)

This architecture plugs into `REPLACEMENT_TRANSITION_PLAN.md`, which already defines
the persistence and recovery story:

- Build/verify **every rung in the emulator first** (gate item 5).
- Rung ① on a device is **RAM/tmpfs only** (reboot recovers) — brick tier low/none,
  the same class as the current inject build.
- Persisting rung ② uses the **lowest-risk mechanism first**: `/setting` LD_PRELOAD
  (persistence/0003, already emulator-verified) and/or SD-backed emuNAND
  (`boot/0008`, live-verified), **never** a raw `/system`/`/usr`/nflasha1 rewrite.
- No [DEVICE] step runs until the §1 precondition gate (NAND backup, recovery dry-run,
  write guard armed, user present, emulator pre-flight) all hold.

## 5. Immediate next steps

1. ✅ This document.
2. ✅ **RE item 3.1 (the D2A trigger)** — resolved: D2A = Arbiter `SET_A` (`docs/RE/sdcom/0007`).
   Emulator proved `arbiter.so`+`libScalarDaemon.so`+`libObj.so` live **inside `im.elf`** → ②
   must re-host the engine `.so`; rung ① (client alongside `im.elf`) is validated.
3. **Resolve RE item 3a (rendering / GPU / GRM)** — the gating unknown for a responsive
   UI, on every rung (user-flagged; `/dev/stream` fix coded, device-verify pending).

### Build status (verified 2026-12-09, a5k-cross glibc ARM)
- **rung ① `platform/a5000` → `a5kui`**: ✅ builds clean (165 KB ARM EXEC). Links
  `libsdcom.so` + `libosal_uipc.so` (the Sony SDCom/OSAL client path) — i.e. the standalone
  UI client is buildable as it stands; the open work is bring-up, not compilation.
- **rung ② Phase-A `custom-firmware/src/abtd2a.c`**: ✅ **emulator-verified**. A standalone
  (bionic) process emits `SET_A` and the arbiter accepts it (rc=0), confirming "no sender
  authentication". Key find: `ABT_set_state` is a **bionic-side** export (libarbiter_proxy.so),
  so the trigger lives on the Android client path (as `system_server` does). See
  `docs/RE/sdcom/0007 §7` and `src/README.md`.
- Both artifacts live under gitignored `build/` (Sony-linked, not committed).

### Remaining
4. **Revive `platform/a5000` (rung ① — already exists, now build-verified)** and bring it up in the
   emulator: our process draws over a suppressed `im.elf` and reads live camera values
   via the SDCom client path (which works whenever im.elf holds state 5). The two
   things that made inject the interim primary — (a) `connect()` returns `-5` unless
   the daemon is in app mode, and (b) display/input ownership while im.elf's UI also
   runs — are exactly what ① must settle (the former is the ②-crux D2A question seen
   from the client side; the latter is the im.elf-UI-suppression task).
