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
                              │  (platform adapter interface: display / input / camera / actions)
      ┌───────────────────────┼────────────────────────────┐
  platform/host         platform/a5000-inproc        platform/a5000-standalone   (NEW, rung ①)
  (simulator)           (ptrace into im.elf)          (own process; im.elf hosts engine)
                                                              │
                                                      full replacement (rung ②)
                                                      (our binary IS the app; no im.elf)
```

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

1. **The D2A trigger (TOP PRIORITY).** Find, on the engine / `im.elf` side, the code
   that causes `ScalarDaemon::onD2ARequested` to run (either a `SwitchD2A` `0xF000`
   SDCom message sent to the daemon, or a direct engine-internal call). Determine
   whether a standalone process can reproduce it. The D2A machinery itself is fully
   present in `libScalarDaemon.so` (`CommandProcessorSwitchD2A`, `onD2ARequested`
   @`d232c`); what is missing is the **caller on the engine side**. → feeds a new
   `docs/RE/sdcom/` report.
2. **SDCom session ownership / app-slot occupancy.** `sdcom/0001 §6 #1`: does the
   engine still drive D2A when a non-Android, non-`im.elf` process occupies the app
   slot? What registration makes a client the *owner* (not just a reader)?
3. **Liveview dataflow setup.** How `im.elf` wires the engine's liveview output to the
   display plane (the CameraSequenceDiadem preview events 299/300, `docs/RE/camera`,
   and the VDF plane our adapter already drives).
4. **App-mode entry sequence.** The ordered startup `im.elf` performs (ScalarInput /
   ScalarDaemon handshake → camera open → mode set) that our binary must replay.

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
2. **Resolve RE item 3.1 (the D2A trigger)** — the gating unknown for ②.
3. Scaffold `platform/a5000-standalone/` (rung ①) reusing `uicore` unchanged, with the
   SDCom client read path that works context-independently.
4. Emulator bring-up of rung ①: our process draws over a suppressed `im.elf` and reads
   live camera values via SDCom.
