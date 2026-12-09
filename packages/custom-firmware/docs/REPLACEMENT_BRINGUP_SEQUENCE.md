# Replacement bring-up sequence (rung ②: the exact startup a replacement binary performs)

> **Implementation blueprint** synthesizing the two crux RE findings into one concrete,
> ordered startup the `im.elf`-free replacement executes to reach a live, controllable
> camera. Sourced from [`docs/RE/sdcom/0007`](../../../docs/RE/sdcom/0007.%20d2a-trigger-is-the-arbiter.md)
> (engine session / D2A) and [`docs/RE/display/0010`](../../../docs/RE/display/0010.%20native-liveview-panel-bringup-sequence.md)
> (panel bring-up). Still **design**: two gates are flagged `⚠` and must pass a named
> emulator experiment before any device step (CLAUDE.md §1). Nothing here runs on a device.

## 0. What the replacement must become

`im.elf` plays three roles our binary takes over: **(1)** the **App** in the device/App
arbitration (so the engine opens its SDCom session — D2A), **(2)** the **view/engine client**
that commands live-view onto the panel (OSAL/VDF), and **(3)** the **UI** (already ours:
`uicore`). The sequence below performs 1 and 2, then hands off to the uicore event loop.

## 1. Ordered bring-up

```
PHASE A — become the App (open the engine's SDCom session)            [RE: sdcom/0007]
  A1. Ensure the arbiter is receptive. If arbiter state (dword_BAF0) is 1 (cold) or 5,
      send ABT_set_state(6 = BOOT_CMP)  → moves it to state 2 and flushes deferred queue.
      (In the stock stack Android's DAConnectionManagerService already sends BOOT_CMP,
       independent of im.elf — so on a normally-booted system this may already hold.)
  A2. (optional) ABT_set_state(3 = APP_INFO, cat, func,param,env, blob) to provision the
      App category/name.
  A3. ABT_set_state(2 = SET_A, cat, ...) .
        → arbiter 2→4 → ABT_RES_call_resources → ScalarDaemon ArbiterObserver::updateCallback(UCmd=2)
        → onD2ARequested → executeSyncProcess(0xF000=SwitchD2A) → openSDCom() → setState(5).
      Wire: a 436-byte OSAL message to queue 21562385, msg-type tag 9568289, +0=cmd,
      +4=category, +8/+136/+264 = func/param/env strings, +392 = 10-dword key blob.
      Simplest impl: link libarbiter_proxy.so and call ABT_set_state(cmd,cat,...).
  A4. SDComIPC::connect(queue 0x1540432, client type) — now returns 0 (daemon in state 5).
      (This is exactly what platform/a5000 camera_sdcom.cpp already does; today it returns
       -5 because im.elf, not us, had done D2A. After A1–A3 WE are the App.)

PHASE B — put live-view on the panel                                   [RE: display/0010]
  B1. Start the engine shooting sequence — OSAL to camera-biz queue 196609:
        SetEE(eid 0x3003), SetStillAspect(2), scn_mode (event 0x1D).
  B2. Connect the VDF pin graph — _MSG_PIN_REQUEST_CONNECT (0x28 bytes) to pin-mgr 0x50004,
        referencing VDF node 0x59000E (reply 0x8001).            ⚠ pin-ID namespace: §3 gate 2
  B3. Configure the VDF video plane — to 0x59000E (header {0x2001,msgId,size,1}; wait reply
        msgId|0x1000):   SetPath (0x400) · panel/EVF-out-on (0x100) · YUV In/Out layout+area
        640×480 (ObjRenderer) · panel color 0x104 / brightness 0x102 / mute-off 0x301.

PHASE C — own the OSD + run the UI                                     [RE: display/0003,0010]
  C1. Allocate a linear RGBA4444 ch53 double-buffer (map via /dev/stream for speed —
        display/0006; /dev/mem fallback). This is OUR canvas (uicore renders into it).
  C2. Per frame: uicore draws → submit the ch53 record via vdf_if_port_send_update
        (sub_5dc3d4) → OSDPin → 0x59000E. (Path A / SenserIf-style full-screen record;
        no stock funcMode-23 contention because there is no im.elf — see architecture §3a.)
  C3. Drive camera control through the SDCom client (platform/a5000 camera_sdcom.cpp):
        reads (0x1002/0x100A/group gets), sets (CameraSetParameters 0x1003), S1/S2
        (0x1006 / model/STILL_REC 7/8), events (subscribe + poll).
  C4. Run the uicore App event loop (input via evdev/InfraDial, our screens/model).

PHASE D — teardown (brick-safety, CLAUDE.md §1)
  D1. On exit/crash: ABT_set_state A2D (device-return) so the engine restores its own
        session; RAM-only, a cold reboot fully recovers. (A2D symmetry: onA2DRequested,
        UCmd=5; sdcom/0001 §4 — honor the 10s client-disconnect window.)
```

## 2. What is reused vs new

- **Reused as-is:** `uicore` (all UI), `platform/a5000` `camera_sdcom.cpp` (SDCom client — it
  already avoids state-changing messages), `display_rigel.cpp` present path (+ `/dev/stream`),
  `input_a5000.cpp`.
- **New for ②:** a **bring-up module** that performs Phase A (arbiter SET_A → D2A) and Phase B
  (engine start + VDF pin/video config) — the work `im.elf` did that `platform/a5000` currently
  assumes was already done. This is the single new component rung ② adds over rung ①.

## 3. Gates before any device step (each has a named emulator experiment)

1. **⚠ Arbiter-worker host process** (sdcom/0007 §6). The whole scheme assumes the arbiter
   worker is a separate long-lived process that survives `im.elf`'s death. **Experiment:** find
   the owner of OSAL queue 21562385 in QEMU (process with `arbiter.so` mapped, not just
   `libarbiter_proxy.so`); confirm it is not `im.elf`'s pid. *(in progress)*
2. **⚠ Pin-ID namespace for `_MSG_PIN_REQUEST_CONNECT`** (display/0010 §4). The scene hardcodes
   `0x50004`/`0x59000E` + a sub-pin index, but which numeric pin IDs map the sensor-preview
   source to the panel video node is not static. **Experiment:** OSAL trace on queues
   `0x59000E`/`0x50004`/`196609` during a stock shooting-mode entry in QEMU; capture the exact
   pin IDs + message ordering, then replay them from a standalone tool.
3. **End-to-end dry run in QEMU:** from a standalone injected process (no engine view running),
   perform Phase A then Phase B and confirm SDCom reaches state 5 and live-view appears on the
   panel — the full ② proof, entirely in the emulator, before any device transition
   (`REPLACEMENT_TRANSITION_PLAN.md` governs the device side).

## 4. Relation to the rungs

Rung ① (`platform/a5000` over a suppressed `im.elf`) needs only Phase C + the SDCom client
(im.elf supplies A and B). Rung ② adds the **bring-up module** (A + B) and drops `im.elf`.
Building A+B incrementally on top of the working ① adapter is the staged path the user chose.
