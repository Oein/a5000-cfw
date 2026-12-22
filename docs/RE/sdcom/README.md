# sdcom — ScalarDaemon IPC (SDCom) Protocol

The camera engine control channel. Queue 0x1540432; the engine state is volatile, so a reboot recovers it (brick-safe).

| No. | Report | Status |
|---|---|---|
| 0001 | [Transport, connection, daemon lifecycle](0001.%20transport-connect-and-daemon-lifecycle.md) | connect observed / D2A state machine derived |
| 0002 | [Message catalog](0002.%20message-catalog.md) | derived, effectively complete (146 ids / 147 handlers) |
| 0003 | [Camera parameters and Shift commands](0003.%20camera-parameters-and-shift-commands.md) | observed (Get/ShiftShutter) |
| 0004 | [Event subscription and receive dispatch](0004.%20event-subscription-and-dispatch.md) | derived, id round trip unverified |
| 0005 | [Client safety rules and incident](0005.%20client-safety-rules-and-incident.md) | observed |
| 0006 | [Device-measured parameter enum domains](0006.%20device-measured-parameter-enums.md) | observed (0x1002 116 / 0x100A 155 / movie·audio on device) |
| 0007 | [The D2A trigger is the Arbiter (ABT)](<0007.%20d2a-trigger-is-the-arbiter.md>) | mechanism located end-to-end (OBSERVED); standalone = arbiter-state problem, follow-up RE in progress |

## Open items
- **D2A from a standalone process** — mechanism now located (0007: it is an Arbiter `SET_A`, not an SDCom message; `ABT_set_state` is exported and un-authenticated). Remaining: the arbiter state table / handshake + the `ABT_set_state_0` packet format (0007 §5), then an emulator ABT-send experiment. This gates the rung-② full replacement.
- ~~Event id round trip~~: measured ([0004](0004.%20event-subscription-and-dispatch.md)); `RegisterEvent` 0x0001 takes SDCom event IDs, current values arrive in about 45 ms. ~~Superior Auto exposureMode value~~: none exists ([0006 §10.5](0006.%20device-measured-parameter-enums.md)). ~~Per-mode 0x100A re-dump~~: not needed, the lists are static ([0006 §10.3–10.4](0006.%20device-measured-parameter-enums.md)); 0x100A IDs map to 0x1002 IDs only through shared value tables (0006 §10.2 corrects earlier names).
- Preview frames: 0x0127 returns physical-address tickets, not pixels. The `CamseqStartPreview` 0x0124 17-word argument array is unknown.
- ⚠️ Resolved cause ([0004 follow-up](0004.%20event-subscription-and-dispatch.md)): leaving app mode while any SDCom client is still registered makes stock `im.elf` (ABT_WORKER) `abort()` after a 10 s disconnection timeout (`ScalarDaemon::onA2DRequested` → `onDisconnectionTimeout`). The daemon does not notice dead clients, so a SIGKILLed client stays registered. 0x100D itself is harmless. Long-lived clients must poll GetSystemState 0x0009 and disconnect at param 69 = 4 (waiting for disconnection); disconnecting from a 0x000A subscription hung the exit in QEMU. Track B clients now do this (0004 follow-up).
- Labels for flash 0/1/2 and drive 2; the second value-table column (request parameter 118 = 1) (0006 §10.6).

The original TSVs (message ids, request parameters, camera parameters, event table) and sdprobe run logs are in `packages/data/re/` (private).
