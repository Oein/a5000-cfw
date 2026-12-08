# network — Wi-Fi/Network Stack Behavior, Drop Causes, Remote Control Channels

| No. | Report | Status |
|---|---|---|
| 0001 | [Wi-Fi drop during AF/live view — intent vs side effect](0001.%20af-wifi-drop.md) | derived + emulator-observed. **Verdict: side effect (PREEMPT_RT scheduling starvation)**, no intentional Sony stop path. 4 RAM-only mitigations, awaiting one real-hardware measurement to seal |

## Current Summary
- The Wi-Fi data path (ksdioirqd FIFO 1, htc_rx/ath6kl workqueues, telnetd, adbd = CFS) sits below the av-cam µITRON tasks (111 SCHED_FIFO 1–154 kernel threads) and the im.elf RR threads (68). The mmc1 IRQ is pinned to CPU0.
- The NetService state machine's stop triggers are only the API (Android/Sony UI), system suspend (IMDB `*_sus`), HW errors, and hot-shoe removal — no imaging trigger.
- Contributing factors: `vm.min_free_kbytes=256` + the ath6kl AMSDU RX buffer order-1 atomic allocation.
- The stack/protocol itself is in `packages/emulator/docs/RE_WIFI.md`.

## Open Items
- The actual RT load increment during AF and which layer starves Wi-Fi (real-hardware measurement, 0001 §7).
- Whether the link (association) is maintained, and the temporal correlation of page-alloc failures.
- Whether Sony modified WifiService in `services.dex` (odex) — unrelated to the immediate drop but uninterpreted.
- USB control channel (stock has no network/serial gadget): PTP vendor operations or RE of a custom gadget module.
