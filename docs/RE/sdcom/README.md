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

## Open items
- Obtain D2A/state 5 from a standalone process (top-priority device probe for Track B)
- Measure the event id round trip; whether preview frames can be pulled
- Superior Auto exposureMode value
- Re-dump 0x100A per stock dial mode → determine the full domains of flash/driveMode/selfTimer/steadyShot (0006 §9)

The original TSVs (message ids, request parameters, camera parameters, event table) and sdprobe run logs are in `packages/data/re/` (private).
