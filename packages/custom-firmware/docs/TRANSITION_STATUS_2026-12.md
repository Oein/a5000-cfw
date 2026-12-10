# Replacement-transition status — 2026-12 (honest snapshot)

> **Status snapshot, not a plan.** This reconciles the design in
> [`REPLACEMENT_TRANSITION_PLAN.md`](REPLACEMENT_TRANSITION_PLAN.md),
> [`UI_REPLACEMENT_ARCHITECTURE.md`](UI_REPLACEMENT_ARCHITECTURE.md) and
> [`REPLACEMENT_BRINGUP_SEQUENCE.md`](REPLACEMENT_BRINGUP_SEQUENCE.md) against the
> work actually landed as of 2026-12-10 (threads A–D in `docs/AI_DOCS/0002.TODO.md`,
> Track B in `packages/custom-binary-app/STATUS.md`, the emuNAND/boot RE, and the
> rung-② engine_host campaign in `RUNG2_IMPLEMENTATION_SPEC.md §7`). It does not
> change the plan and invents no device work. CLAUDE.md §1 (zero brick risk)
> governs: everything below is emulator/static unless explicitly marked
> **[DEVICE — user present]**.

## 1. One-paragraph standing position

The replacement transition is **ready to the device boundary and no further by
design**. Every piece that can be built or proven without a camera in hand is
done: the engine-side RE is exhausted (D2A trigger, panel bring-up, and the
render-wall are fully reverse-engineered with no open RE value), the brick-safety
net (emuNAND SHADOW guard) is live-verified in QEMU, the recovery lifeline is
mapped, and rung-① persistence (`/setting` LD_PRELOAD) is proven end-to-end in the
emulator. What remains splits cleanly into (a) a short list of **device-independent
implementation/hardening steps** that are still actionable now, and (b) the
**in-person replacement transition** itself, which is gated — by CLAUDE.md §1 and
by one genuine engineering wall (the im.elf-free model-layer bootstrap) that is
not an autonomous emulator task. The shippable custom-UI path today is **Track B**
(inject into the live `im.elf`), which renders and takes input on the real device.

## 2. DONE — hardware-free, verified

### 2.1 Rung-② engine-side RE — COMPLETE (no open RE value)
- **D2A trigger LOCATED + emulator-verified.** D2A = an Arbiter `SET_A`
  notification (not an SDCom message); `ABT_set_state` is exported, receiver does
  no sender authentication (`docs/RE/sdcom/0007`). `src/abtd2a.c` (bionic) emits
  `SET_A` standalone and the arbiter accepts it (rc=0) — confirms "no sender auth".
- **Native live-view / panel bring-up LOCATED** (`docs/RE/display/0010`): engine
  start (queue `196609`), VDF pin-connect (`0x50004`→`0x59000E`), video-plane
  config, per-frame OSD ch53 submit (`vdf_if_port_send_update`).
- **Render-wall reconstruction COMPLETE** (`docs/RE/display/0011`, TODO §7.49.79–82):
  the 4 VDF render clusters are decompiled to a reconstruction spec **and** all 4
  intrinsic runtime values are dumped from a booted live-view (VPH enable/set
  leaves, runtime vtable binding, live `vph_desc`, and the pin-manager osal qids —
  with the cross-link that engine-side qid `0x59000E` == the Linux-side pin-connect
  pathId, unifying both handshake ends). **No runtime value remains open.**
- Net: rung-② gating shrank from "reconstruct the compositor" to "drive the
  recovered sequences" — i.e. from RE to implementation.

### 2.2 Brick-safety net (emuNAND SHADOW guard) — LIVE-VERIFIED
- `emunand/a5k_nandguard.c` (`A5K_GUARD_SHADOW`): trampoline-hooks the 6 FTL
  physical leaves + sinks 7 auxiliary write/erase leaves; (pblk,page)-keyed shadow.
- Host unit tests pass, cross-builds clean (`a5k-cross`), and **LIVE acceptance test
  PASSED in QEMU** (`docs/RE/boot/0008` App C): a real `/setting` write → oracle
  physical-write delta **0**, reads served from shadow, `rmmod` clean, **0 Oops**,
  flash pristine. Teardown nuance recorded: cold reboot, not rmmod-then-resume.
- **FW-update brick-class path proven emuNAND-safe by construction** (`boot/0010–0013`):
  every updater write funnels through hooked FTL leaves; the one physical-ioctl
  family (loader `pformat`) is already sunk (NORMAL→mumin leaves hooked, SAFE→PNAND
  already sunk) — covered with no new hook.

### 2.3 Recovery + persistence groundwork
- **Recovery lifeline mapped** (`RECOVERY_MAP.md`): nflasha1 (updater core) +
  nflasha2 (`/setting` + updater flag); never-write-nflasha1 rule; flag-set path to
  preserve.
- **Rung-① persistence executed + verified in emulator** (`persistence/0003`): cold
  reboot → `a5kinproc.so` mapped into `im.elf` via `/setting` LD_PRELOAD (no ptrace)
  → custom OSD rendered. No signing on CXD90014 (CRC32 + symmetric, not RSA/ECDSA).
- **ramboot RAM handover** RE'd (`persistence/0002`); SD-vdisk substrate exists
  (`emunand/vdisk_fat.c` + `loop_attach.c`).

### 2.4 Track B (the shippable path) — render + input working on device
- route-b `a5kinproc.so` injection stable; **detour-swap** is the device-verified
  render path; custom OSD + menu render on the stock live view.
- **Input fully working on device** (`display/0005 §8.6`): MENU + 4 nav + control
  wheel all reach our UI; no-reboot recovery.
- In-proc engine reads PASS in the stock foreground (live battery/shutter/focus/wb/ev).
- funcMode-23 MENU/DISP leak **verified absent** in the emulator (fixes ①② hold;
  `funcModeTick` guard not needed).

### 2.5 engine_host (rung-② re-host) — proven to the model-layer boundary
- Live engine bring-up **outside `im.elf`** works (SPEC §7.10: correct liro `adr`
  `0x83541000`, av-cam.bin loads, `entry_pre`/`entry_main` run and return, engine
  ticks, shell stays alive).
- md5-verified deploy channel solved (`deploy_eh.py`, chunked append — kills the
  serial-corruption wall). DRY-RUN live: deps 9/9, init 12/12.
- `--go` re-hosts the stack through 10/12 inits incl. `grm_init`; the VDF-connect
  message set is specified + implemented + live-tested through `openView`.
- **Emulator proven to render the stock shooting OSD** (SPEC §7.17) → the crash is
  not an emulator/GLES wall.

## 3. DEVICE-GATED — [DEVICE — user present], do NOT start autonomously

These are gated by CLAUDE.md §1 (NAND backup + proven recovery + user present +
emulator pre-flight) — see `REPLACEMENT_TRANSITION_PLAN.md §1`.

1. **Full read-only NAND backup** of all partitions, verified restorable (§2).
2. **Recovery dry-run on the target** bracketing every stage (§3).
3. **Arm the guard on the device + run stage-1 `/setting` preload** with the user
   physically present (§5 rung 1 on real hardware).
4. **`/dev/stream` responsiveness measurement.** QEMU backs guest RAM with ordinary
   host memory, so the strongly-ordered-vs-write-buffered gap (the 8 MB/s floor)
   does not exist in emulation; the path's functional correctness is emulator-checkable
   but the frame-time win is a device measurement.
5. **funcMode-23 `+28`-vs-`+16` device-seal** (`display/0005 §1.2`): the fixes
   prevent entry to 23, so no path-B FbContainer record is produced in the
   emulator — the seal needs a real device where the stock menu renders.
6. **Track B render-cadence fix validation** (`display/0005 §8.8`, Candidate A
   funcMode-23 auto-exit via `closeView`): code committed/built (`a5kinproc_f2.so`);
   device validation pending one clean reboot. RAM-only/reversible.
7. **The im.elf-free rung-② render DRIVE** (engine_host `--go` to a shippable
   live-view). The render *target* is fully known, but the libObj **model-layer
   bootstrap** (`initializeModelConfig`→`ModelConfig::realize`, which stages the
   object graph the render sequence consumes) cannot be driven from the re-host:
   it hangs on the appFw static-init/heap lock or hits a broken-relocation cascade
   because the re-host lacks `im.elf`'s full loader/init state (SPEC §7.49.60–67,
   §7.49.83). This is declared **not a finite patch** but the replacement-transition
   reconstruction itself = in-person device phase.

## 4. DEVICE-INDEPENDENT — still actionable now, in priority order

1. **emuNAND impl completion — SD-vdisk backing of the SHADOW guard.** Today the
   shadow is **RAM-backed** (`a5k_nandguard.c`, lost on reboot). The documented
   "production evolution" (`boot/0008`; PLAN §4/§5 rung 3) is to back it with the
   **SD vdisk** (`loop_attach` + `vdisk_fat`, both already built as the storage
   substrate) so the shadowed "flash" survives a reboot-within-guard = a true
   emuNAND. This is the bridge from "block all writes" to "redirect writes to SD",
   the safe substrate a persistent custom system stages on before any real flash is
   touched. **Entirely RAM/host-side; no device.** (This is the single largest
   open *implementation* item on the brick-safety side.)
2. **emuNAND acceptance hardening.** Run the live guard acceptance test **multiple
   consecutive times** (`0007 §4.1` explicitly asks for consecutive passes) and
   widen guarded-I/O coverage (playback, menu setting changes, the 594-write mixed
   workload) to raise confidence before any device use.
3. **Rung-② bring-up gates — the two named emulator experiments**
   (`REPLACEMENT_BRINGUP_SEQUENCE.md §3`). Both are read-only QEMU work and both
   remain genuinely doable:
   - **Gate 1 — arbiter-worker host process.** Find the owner of OSAL queue
     `21562385` in QEMU; confirm it is a long-lived process separate from `im.elf`
     (the scheme assumes the arbiter worker survives `im.elf`'s death).
   - **Gate 2 — pin-ID namespace for `_MSG_PIN_REQUEST_CONNECT`.** OSAL-trace a
     stock shooting-mode entry on queues `0x59000E`/`0x50004`/`196609`, capture the
     exact pin IDs + ordering, then replay from a standalone tool.
   *Caveat (honesty):* passing these gates validates Phase A/B primitives; it does
   **not** by itself unblock §3 item 7 (the model-layer bootstrap), which stays the
   replacement-transition wall. They are worth doing as the last emulator-provable
   links of the ② chain, not as a route around the device gate.
4. **abtd2a clean-isolation follow-up** (`src/README.md` residual): re-run `SET_A`
   on a **pre-app-mode boot** (or probe `dword_BAF0` / an SDCom connect that returns
   `-5`→`0`) so the transition is attributable to our `SET_A` alone, not to an
   Android service that already drove the daemon to state 5. Emulator-only.
5. **Rung-① revival (`platform/a5000` standalone client).** It already builds clean
   (`a5kui`, 165 KB ARM EXEC, links `libsdcom`/`libosal_uipc`); the open work is
   bring-up in the emulator (our process draws over a suppressed `im.elf` and reads
   live values via the SDCom client path). This is the natural next emulator step
   from the working inject build and is brick-tier low/none (RAM only).
6. **Docs reconciliation (this file + the plan family).** Keep PLAN §6 "DONE vs
   waits-for-user" and ARCHITECTURE §5 in step with the render-wall-complete and
   emuNAND-live-verified facts.

## 5. Known environment blocker (not device work, but not autonomously fixable here)

`provision.sh` needs the device-private `data/NAND.BIN`, which is **absent in this
environment**, so a degraded emulator NAND cannot be cleanly re-provisioned here
(SPEC §7.2). Pre-damage provisioned images under `state/` (e.g.
`a5000_clean.nand`) are the current workaround; a durable fix is to make the
clean NAND available under `packages/data/` (gitignored).

## 6. CFW relevance

This is the custom-firmware package's own status, so the whole document is CFW
relevance. The actionable takeaway for the next autonomous session: the highest-
value device-independent work is **§4.1 (SD-backed emuNAND)** — it completes the
brick-safety substrate the entire transition depends on — followed by the §4.2
acceptance hardening and the §4.3 emulator bring-up gates. The shippable UI
remains **Track B**; rung-② is RE-complete and implementation-walled at the
in-person boundary, exactly as the plan intends.
