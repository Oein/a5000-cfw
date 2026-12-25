# input — Key, Dial, and ABT Input RE

The [capture-hold MENU check](<0004. first-menu-leak-heartbeat-and-key-pairing.md#11-menu-at-capture-hold-release>) reproduced the lost press and verified its retained dispatch in QEMU. First-paint latency remains open.

The [gallery zoom check](<0004. first-menu-leak-heartbeat-and-key-pairing.md#10-gallery-zoom-during-a-save>) traced paired Tele and Wide input while the SD card was writing.

The [custom Fn panel](<0003. exposure-dial-and-fn-menu.md#custom-fn-panel>) shows the twelve factory entries in two rows with live values. The report records the ISO and EV defaults, saved keymap behavior, and sampled return to shooting.

The stock native UI receives keys and dial events through the firmware input queues and the view event filter. Android apps receive the separate virtual evdev output (`/dev/input/event0`), where foreground key ownership depends on ABT.

| No. | Report | Status |
|---|---|---|
| 0001 | [evdev keymap and ABT key ownership](0001.%20evdev-keymap-and-abt-key-ownership.md) | keymap observed / ABT derived / trash·Fn·DISP unconfirmed |
| 0002 | [InfraDial dial rotation pipeline](0002.%20infradial-dial-pipeline.md) | derived + direction determination corrected on real hardware (observed) |
| 0003 | [Dial exposure mapping and Fn menu](0003.%20exposure-dial-and-fn-menu.md) §2.2.1–2.3 (QEMU): Fn → trigger 0x1A → FNMENU; DISP mode 6 + Fn → QUICK_NAVI; Track B can open both stock grids with `openView` and gets control back. | derived / Fn key code unconfirmed |
| 0004 | [First MENU also reaching the stock camera: heartbeat and key pairing](0004.%20first-menu-leak-heartbeat-and-key-pairing.md) | 6 fresh injections on pinned QEMU across the M1 and M2 harnesses, 0 leaks, maximum heartbeat gap 3.312 s. §7: a second MENU right after a stock screen closed opened the stock tile menu; reproduced and fixed on QEMU, camera check pending. §8: MENU during a photo save went to stock (worker starved, not hung); grace period added, and a hung worker now gives the screen back too, tested on QEMU. Gallery gaps of up to 14.8 s after a stock player closed, their cause and fix: §5.4 |
| 0005 | [Native key and jog dispatch](0005.%20native-keys-and-jog-dispatch.md) | Stock MENU, DISP, DELETE, PLAY, both shutter levels and both jog directions traced through the native event filter on QEMU |
| 0006 | [ABT key masks and foreground input ownership](0006.%20abt-key-masks-and-foreground-input-ownership.md) §9 emulator E1–E6: E5 hazards confirmed and fixed in Track B (live `IsViewModeDiadem` check in the createEvent/InfraDial hooks); Tweak does send an AppInfo; clients see ANDROID_EXIT→EXIT_CMP, never SET_D; TTE constants corrected to `0x11012004/5`; CEC TV keys act on native playback (entry path open); E2/E6 inconclusive, E4 not run. | The APP_INFO key field is the native trigger-inhibit mask (`inh_key`), written only by Android `DAConnectionManagerService` and persisted in Backup `0x10709DB`; evdev is gated only by view mode and the InputServant ABT state. Native views, AVBB, movie, PC Remote and Wi-Fi remote never touch ABT. Track B visibility per foreground context derived statically; residuals pinned to emulator experiments E1–E6. Corrects input/0001 §3, sdcom/0007 §5/§7 and menu/0003. |

The [native Shooting Mode assignment check](<0004. first-menu-leak-heartbeat-and-key-pairing.md#12-shooting-mode-assigned-to-c-or-down>) records C and Down pairing through the native mode-dial handoff.

## Open Items
- Verify receiving all keys by sending ABT APP_INFO from a native process
- Re-capture app-mode evdev DELETE, DISP and configurable soft-key mappings. Native DELETE and DISP are identified in 0005.
- Confirm which stock controls can open the shared Fn view on the a5000. The body has no dedicated physical Fn key.
