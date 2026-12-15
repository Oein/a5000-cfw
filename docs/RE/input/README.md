# input — Key, Dial, and ABT Input RE

The a5000's input centers on the virtual evdev device (`/dev/input/event0`) created by `im.elf`, and receiving all keys requires an ABT (arbiter) notification. Dial rotation is a separate InfraDial path.

| No. | Report | Status |
|---|---|---|
| 0001 | [evdev keymap and ABT key ownership](0001.%20evdev-keymap-and-abt-key-ownership.md) | keymap observed / ABT derived / trash·Fn·DISP unconfirmed |
| 0002 | [InfraDial dial rotation pipeline](0002.%20infradial-dial-pipeline.md) | derived + direction determination corrected on real hardware (observed) |
| 0003 | [Dial exposure mapping and Fn menu](0003.%20exposure-dial-and-fn-menu.md) | derived / Fn key code unconfirmed |
| 0004 | [First MENU also reaching the stock camera: heartbeat and key pairing](0004.%20first-menu-leak-heartbeat-and-key-pairing.md) | 4 fresh injections on pinned QEMU, 0 leaks, maximum heartbeat gap 3.312 s; navigation latency measurements partial |

## Open Items
- Verify receiving all keys by sending ABT APP_INFO from a native process
- Re-capture evdev codes for trash·Fn·DISP·C·SK1/SK2
- Identify the upstream dial event producer (the sender to queue 0x11B02AA)
