# custom-firmware/src — rung-② replacement components

First executable pieces of the `im.elf`-free replacement (rung ②), built strictly
emulator-first under CLAUDE.md §1 (zero brick risk: RAM/tmpfs only, no flash writes).
Design: [`../docs/UI_REPLACEMENT_ARCHITECTURE.md`](../docs/UI_REPLACEMENT_ARCHITECTURE.md),
bring-up sequence: [`../docs/REPLACEMENT_BRINGUP_SEQUENCE.md`](../docs/REPLACEMENT_BRINGUP_SEQUENCE.md).

| File | Bring-up phase | What it does | Status |
|---|---|---|---|
| `abtd2a.c` | **Phase A** (engine session / D2A) | Standalone process that triggers D2A via an Arbiter `SET_A` (`ABT_set_state`), driving the ScalarDaemon to state 5 so SDCom clients can connect. RE basis: [`docs/RE/sdcom/0007`](../../../docs/RE/sdcom/0007.%20d2a-trigger-is-the-arbiter.md) §5–§6. | written; needs emulator test |

## Build & test (emulator-first)
- Toolchain: the `custom-binary-app` glibc ARM cross (docker `a5k-cross`):
  `arm-…-gcc -O2 -o abtd2a abtd2a.c -ldl`.
- Deploy to RAM tmpfs `/android/a5k/` (adb staging → telnet/`a5kshell push`) and run under the
  guest root shell in QEMU.
- **Phase-A test (sdcom/0007 §6 experiment #3):** run `abtd2a --boot` and confirm the
  ScalarDaemon reaches state 5 (a client connect to queue `0x1540432` returns 0), with
  `im.elf` *not* emitting SET_A. This proves the cross-process D2A trigger.

## Scope note (sdcom/0007 §6, emulator-proven)
`arbiter.so` + `libScalarDaemon.so` are hosted **inside `im.elf`**. So:
- While `im.elf` runs (rung ①), `abtd2a` posts SET_A to `im.elf`'s arbiter worker — a valid
  cross-process trigger test, and the primitive our UI client relies on.
- A true `im.elf`-free replacement (rung ②) must additionally **host** `arbiter.so` +
  `libScalarDaemon.so` + `libObj.so` itself (the engine-stack init order is the next RE
  item). `abtd2a` is the trigger primitive, not the full ② host.
