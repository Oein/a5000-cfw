# Replacement-transition readiness plan (PLAN ONLY — not for a real device)

> **This document is design and preparation only.** Per CLAUDE.md §1 (zero brick
> risk, the highest-priority constraint) and §4, the replacement transition must
> **not be started on a real device** until NAND backup, a proven recovery path,
> in-person user presence, and full verification are all in place. Writing this
> plan is *preparing* those preconditions, not *starting* the transition. Every
> step below that touches a real device is gated behind the checklist in §1 and
> is marked **[DEVICE — user present]**. Nothing here is executed autonomously.
>
> Written 2026-12-08. Synthesizes: emuNAND SHADOW guard (`docs/RE/boot/0008`,
> live-verified in the emulator), `RECOVERY_MAP.md`, `docs/RE/persistence/0001`
> (no code signing; `/setting` LD_PRELOAD cold-boot survival), `docs/RE/persistence/0002`
> (ramboot RAM handover), `BOOT_TIME.md`, and the two-track architecture (CLAUDE.md §4).

## 0. Where the transition sits in the roadmap

Track A (android-app) and Track B (route-b `a5kinproc.so`) are both **brick-safe
and reversible**: they run from RAM/tmpfs and a reboot fully recovers the stock
system. Track B is implemented and real-device-validated (STATUS §7). The
**replacement transition** is the only phase that makes the custom UI *persist*
across a cold boot without re-injection — and it is the **only phase with real
brick risk**, because persistence ultimately means the stock boot path runs our
code instead of (or before) Sony's.

The strategic point established by the RE: **persistence does not require writing
to the risky partitions.** Two independent, low-risk persistence mechanisms exist,
and the plan uses them in preference to any raw flash rewrite:

| Mechanism | Where it writes | Brick tier (CLAUDE.md §1) | Source |
|---|---|---|---|
| `/setting` LD_PRELOAD (`dmode` + `env.txt`) | `/setting` (nflasha2), menu-writable class | low (equivalent to a menu op; reverts cleanly) | persistence/0001 |
| ramboot RAM handover (inject before Android, no flash write) | RAM only | none (reboot recovers) | persistence/0002 |
| raw rewrite of `/system`·`/usr`·`/android`·WBI | nflasha3/15/16/5 | **highest (real brick)** | — **avoided** |

So the transition is designed to live almost entirely in the **low/none tiers**,
and to keep the **highest tier untouched** for as long as possible — ideally
permanently.

## 1. Precondition gate (ALL must be ✅ before any [DEVICE] step)

This is the §1/§4 checklist. The transition does not begin until every item holds.

1. **Full NAND backup exists and is restorable.** A complete, verified image of
   every partition (at minimum nflasha1, nflasha2, nflasha3, nflasha5, nflasha15,
   nflasha16), taken read-only, stored off-device in `packages/data/` (gitignored),
   with a restore procedure rehearsed in the emulator. → §2.
2. **Recovery path proven and preserved.** Per `RECOVERY_MAP.md`: the lifeline is
   **nflasha1 (updater core) + nflasha2 (`/setting` + updater flag)**. The plan
   must guarantee (a) nflasha1 is never written, (b) the `/setting/updater/mode`
   flag can always be set while the system is alive enough to run the USB gadget.
   A recovery dry-run (set flag → SWITCH_MODE → updater shell at 054C:03E2) must
   pass on the target before and after each transition stage. → §3.
3. **The write guard is armed during every device experiment.** The emuNAND
   SHADOW guard (boot/0008, live-verified: physical write/erase delta 0 across a
   real `/setting` write, data served from shadow, rmmod clean, no Oops) is
   insmod'd so that *accidental* flash writes during the session are blocked and
   the flash stays pristine. Teardown = **cold reboot** (the guard is a one-way
   shield; the FTL RAM diverges while it is loaded but the flash is untouched). → §4.
4. **In-person user presence.** A camera crash needs a physical power reboot; no
   remote recovery exists. The user is physically present for every [DEVICE] step.
5. **Emulator pre-flight passed.** The exact transition stage has been run on the
   QEMU `sony-a5000` machine against a pristine NAND clone, reaching the custom
   UI, with the recovery dry-run still passing afterwards.

Until 1–5 all hold, the transition stays in the emulator and on paper.

## 2. NAND backup (read-only; the first precondition)

- **[DEVICE — user present, read-only]** Dump each partition over the guest root
  shell or the USB path, never writing the device. Store under `packages/data/nand/`
  (gitignored). Verify each dump's md5 and, for the critical lifeline partitions,
  confirm they match the emulator's known-good references (nflasha1 md5
  `c06cc96d…` is the pristine updater-core reference from `RECOVERY_MAP.md`).
- Rehearse a **full restore in the emulator** from these dumps (provision a NAND
  from the backup, boot it, reach the shooting screen) so the backup is proven
  *restorable*, not merely *taken*.
- Because the guard (§4) blocks writes, the dump can be taken with the guard armed
  as a belt-and-suspenders against any tool that would write.

## 3. Recovery path — what must never break

From `RECOVERY_MAP.md` (emulator-measured):

- **Never write nflasha1.** The updater core boots independently of the main
  firmware; wiping `/system`/`/usr`/Android still leaves USB recovery reachable
  **iff** the `/setting/updater/mode` flag can be set. The transition must treat
  nflasha1 as read-only forever.
- **Preserve the flag-set path.** The only software way to set the flag is while
  the main is alive enough to run the USB gadget + `up.sh` (SWITCH_MODE). So any
  transition stage must keep the system able to reach that path, or must itself
  provide a flag-set hook, *before* it disables any stock component the gadget
  needs. The non-flag bootloader entry (key combo / boot-failure counter) is
  **[?] unprovable in the emulator**, so it is treated as *not guaranteed* — the
  flag path is the one we actively preserve.
- **Recovery dry-run** (gate item 2) brackets every stage: pass → stage → pass.

## 4. The write guard as the transition safety net

The live-verified SHADOW guard (boot/0008 Appendix C) is the mechanism that makes
device experimentation safe:

- It trampoline-hooks the 6 FTL physical leaves and sinks 7 auxiliary write/erase
  leaves, so **no code path reaches the ARM7 NAND command engine** — proven by the
  QEMU oracle staying at exactly `0x164 / 0x30f / 0xf` across real `/setting`
  writes (incl. a 594-write mixed workload), while reads are served correctly from
  the RAM shadow.
- On a real device this means: with the guard armed, an experiment that *would*
  have written flash instead writes a RAM shadow; the physical flash stays
  pristine; a cold reboot discards the shadow and the FTL reloads from clean flash.
- **Use:** arm the guard at the start of every [DEVICE] session (gate item 3),
  do the experiment, and **cold-reboot to tear down** (never rely on `rmmod` to
  resume normal flash use — the FTL RAM has diverged by design; the flash has not).
- **Production evolution:** the current shadow is RAM-backed (lost on reboot). For
  a persistence experiment that must survive a reboot *within the guard*, the
  shadow backing moves to the SD vdisk (`emunand/vdisk_fat`, `loop_attach`), so
  the "flash" the FTL sees is actually an SD image — a true emuNAND. This is the
  bridge from "block all writes" to "redirect writes to SD", and it is the safe
  substrate on which a persistent custom system can be staged before any real
  flash is ever touched.

## 5. Transition mechanism (preferred order, lowest risk first)

1. **`/setting` LD_PRELOAD (persistence/0001).** ✅ **Executed and verified in the
   emulator (2026-12-08, persistence/0003).** No signing on CXD90014 (CRC32 +
   symmetric cipher, not RSA/ECDSA), so a cold-boot-surviving preload via
   `/setting` (`dmode`+`env.txt`) injects our code with **brick tier low** and a
   clean revert (delete the file). Confirmed: cold reboot → `a5kinproc.so` mapped
   into `im.elf` (no ptrace) → custom OSD rendered. This is the first and safest
   persistence rung: the custom UI loads on every cold boot without any
   `/system`/`/usr` change.
2. **ramboot RAM handover (persistence/0002).** Hand control to the custom system
   in RAM *before* Android starts — no flash write at all (tier none). The av-cam
   oops on handover is the documented obstacle to solve in the emulator first.
3. **SD-backed emuNAND run.** With the guard's shadow backed by an SD image (§4),
   boot the whole custom system off the SD overlay while the internal flash stays
   pristine — the safest possible "replacement" because the real flash is never
   the target.
4. **Raw flash rewrite — last resort, may never be needed.** Only if 1–3 cannot
   deliver the end goal, and only with §1 fully satisfied, the WBI-snapshot
   consistency problem solved (the real blocker per persistence/0001, not signing),
   and nflasha1 preserved. This rung is **out of scope for autonomous work** and
   is documented here only so the ordering is explicit.

## 6. What is DONE vs what waits for the user

- ✅ **Done (hardware-free):** the write guard is implemented and live-verified
  (boot/0008); **rung 1 of the transition — `/setting` LD_PRELOAD cold-boot
  persistence — is executed and verified end-to-end in the emulator with the real
  route-b `.so` (persistence/0003): custom UI auto-loads into im.elf on cold boot,
  no ptrace, custom OSD rendered;** the recovery path is mapped (`RECOVERY_MAP.md`);
  the persistence mechanisms are RE'd (persistence/0001, 0002); the SD vdisk
  substrate exists (`emunand/vdisk_fat`); Track B runs and is device-validated
  (STATUS §7); the precondition gate (§1) and the staged mechanism (§5) are specified.
- ⏸ **Waits for the user (CLAUDE.md §1, [DEVICE — user present]):** the NAND
  backup (§2), the recovery dry-run on the target (§3), arming the guard on the
  device and running stage 1 (`/setting` preload) with the user physically present,
  and every subsequent rung. None of these is startable autonomously.

The transition is therefore **ready to execute up to the device boundary**: the
safety net is proven, the recovery lifeline is known, the mechanism is ordered
lowest-risk-first, and the only thing missing is the user's physical presence and
the one-time NAND backup — exactly the §1 preconditions, by design.
