# custom-firmware/src — rung-② replacement components

First executable pieces of the `im.elf`-free replacement (rung ②), built strictly
emulator-first under CLAUDE.md §1 (zero brick risk: RAM/tmpfs only, no flash writes).
Design: [`../docs/UI_REPLACEMENT_ARCHITECTURE.md`](../docs/UI_REPLACEMENT_ARCHITECTURE.md),
bring-up sequence: [`../docs/REPLACEMENT_BRINGUP_SEQUENCE.md`](../docs/REPLACEMENT_BRINGUP_SEQUENCE.md).

| File | Bring-up phase | What it does | Status |
|---|---|---|---|
| `abtd2a.c` | **Phase A** (engine session / D2A) | Standalone process that triggers D2A via an Arbiter `SET_A` (`ABT_set_state`), driving the ScalarDaemon to state 5 so SDCom clients can connect. RE basis: [`docs/RE/sdcom/0007`](../../../docs/RE/sdcom/0007.%20d2a-trigger-is-the-arbiter.md) §5–§6. | ✅ **emulator-verified** (standalone SET_A accepted, rc=0) |
| `build-abtd2a.sh` | — | Reproducible bionic build of `abtd2a` (a5k-ndk). | — |
| `engine_host.c` | **②-host scaffold** | Reproduces im.elf's engine init order in one process (dlopen `{libOnDemandLoader,libMWF,arbiter,libObj,libScalarDaemon}` + deps, resolve/call `odl_init→MWF_Init→ABT_init→input inits→ScalarDaemon_Init`), then registers the launcher sync-cb + runs the OSAL rcv loop on queue `0x94016a` (step 2/8), then opens the first view via exported `viewManagerIf::openView` (step 9, gated on `-DUICORE_VIEW`). RE basis: [`subsystems/0007`](../../../docs/RE/subsystems/0007.%20im-elf-launcher-and-engine-init-order.md) §b + [`subsystems/0008`](../../../docs/RE/subsystems/0008.%20rung2-gating-closure-queue-view-model.md). | **DRY-RUN VALIDATED live (deps 9/9, init 12/12 + 1 deferred)** — full co-located stack (incl. libObj 15.6 MB + libScalarDaemon) loads in one process; `input_servant_init` (libInputServant.so, load-time blocking) deferred to `--go`. Queue id `0x94016a` + `openView` + modelId 2 all CONFIRMED. Remaining: `--go` bring-up (im.elf stopped) → `openView` liveview → route-b overlay |

## Build & test (emulator-first) — ✅ done 2026-12-09

**Key finding:** `ABT_set_state` is exported **only by the bionic `/android/system/lib/libarbiter_proxy.so`** — the glibc-native `/usr/lib/arbiter.so` does **not** export it. So `abtd2a` must be an **Android (NDK/bionic) binary**, not glibc; this matches how Android `system_server` drives the arbiter. (A glibc-native trigger would instead post the raw 436-byte OSAL message to queue `0x1490211`.)

- **Build:** `./build-abtd2a.sh` (docker `a5k-ndk`, NDK r10e). Interp = `/android/system/bin/linker`
  (the native `/system` is the firmware partition, not Android). Output `build/abtd2a` (gitignored).
- **Deploy + run:** `a5kshell push build/abtd2a` → `/android/a5k/abtd2a`; then
  `LD_LIBRARY_PATH=/android/system/lib /android/a5k/abtd2a --boot`.
- **Result (QEMU, Android app up):**
  ```
  abtd2a: ABT_set_state from libarbiter_proxy.so
  abtd2a: ABT_set_state(cmd=6 cat=2) = 0      # BOOT_CMP
  abtd2a: ABT_set_state(cmd=2 cat=2) = 0      # SET_A
  ```
  → A standalone, non-`im.elf` process **does** emit `SET_A` and the arbiter accepts it (rc=0),
  **empirically confirming sdcom/0007's "no sender authentication".**
- **Residual (one follow-up):** in this boot the Android app had already driven the daemon to
  state 5, so a *clean* "SET_A caused the transition" isolation needs a pre-app-mode boot or a
  daemon-state probe (arbiter `dword_BAF0` / an SDCom connect returning 0 where it had returned −5).

## Scope note (sdcom/0007 §6, emulator-proven)
`arbiter.so` + `libScalarDaemon.so` are hosted **inside `im.elf`**. So:
- While `im.elf` runs (rung ①), `abtd2a` posts SET_A to `im.elf`'s arbiter worker — a valid
  cross-process trigger test, and the primitive our UI client relies on.
- A true `im.elf`-free replacement (rung ②) must additionally **host** `arbiter.so` +
  `libScalarDaemon.so` + `libObj.so` itself (the engine-stack init order is the next RE
  item). `abtd2a` is the trigger primitive, not the full ② host.
