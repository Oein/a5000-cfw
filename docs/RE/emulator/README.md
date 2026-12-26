# RE — emulator (hardware models reversed toward 1:1)

Reverse engineering that backs the QEMU `sony-a5000` machine: the register-level
behaviour of the CXD90014 SoC blocks, the av-cam (LIRO) engine and sub-micro link,
the boot/resume paths, and the storage / USB / network front ends. Reproducing a
hardware block's programming model in a device model *is* RE, so these reports are
part of the project-wide RE total (see root `README.md` → RE progress).

> **Filename convention.** These reports keep their original `RE_<TOPIC>.md` names
> (not the `NNNN. <name>.md` form used by the other categories). They predate the
> `docs/RE/` restructure and carry ~200 cross-references from emulator source
> comments and sibling reports; renaming them would break those links for no gain.
> `HARDWARE.md` and `NAND_PROTOCOL.md` are hardware/provenance references in the
> same set. The emulator's build/run guides (`BOOT.md`, `BUILD_LINUX.md`) and
> runtime data stay in `packages/emulator/docs/` — they are operation, not RE.

The integrated overlay with the grayscale CCNR option off passed the
stock three-HOT regression in 377 seconds, including MTP, SD hotplug,
native capture and playback. Both new JPEGs and both ARWs decoded
independently. With the option on, stock Landscape timer captures
saved a pair and suspended on both APL routes.
[Grayscale CCNR evidence](RE_RAW_DEVELOP.md#grayscale-ccnr-during-native-still-development)

## Boot, resume and recovery
| Report | One-line status |
|---|---|
| [RE_COLD_BOOT_MODE.md](RE_COLD_BOOT_MODE.md) | Cold boot (Backup 0x51000F=1): MENU, SA boot unit, `wbi_memclr` hand-off word |
| [RE_WARM_RESUME.md](RE_WARM_RESUME.md) | Warm power-off/-on: suspend-to-RAM resume vs WBI snapshot boot |
| [RE_REBOOT.md](RE_REBOOT.md) | Reboot paths: USB SWITCH_MODE restart and warm reset after stage 2 |
| [RE_UPDATER_BOOT.md](RE_UPDATER_BOOT.md) | Updater boot (nflasha1 "updater core") in the emulator |
| [RE_AUTOSTART_ENV.md](RE_AUTOSTART_ENV.md) | Clean-boot LD_PRELOAD autostart (`env.txt` / `dmode`) |
| [RE_UART_RESUME.md](RE_UART_RESUME.md) | UART2 debug console after HOT resume: the `amba2:1:TXRIS` deadlock |
| [RE_LIRO_SUSPEND_RACE.md](RE_LIRO_SUSPEND_RACE.md) | Suspend hang `external abort at 0xf3881f28` = `liro.ko` waker/waiter stack race exposed by MTTCG timing (not AIF, not the UI) |
| [RE_EMULATOR_FIDELITY.md](RE_EMULATOR_FIDELITY.md) | Timing fidelity: lost ticks (jiffies 0.63 → 1.00), deterministic SMP mode (recommended, `A5K_DET=1`, now with `rr-irq-hold`), off stall = backwards virtual clock (fixed), HOT/SS/COLD, USB model fixes + stress, lens-line regression; §17: card insert = harness (fixed), USB → playback not a stall (replug hold 1.5 s); USB after a power-save wake = GIC trigger types lost at the HOT power-on (fixed, §17.1); off-sequence stall = PREEMPT_RT `sync_unplug` hot-unplug race widened by IPIs seen before they were sent (fixed by `rr-irq-hold`, §17.3); acceptance: mixed session 12/12, a5k_regress 3/3 green (§17.5); §19.3 records load-delayed boot and two genuine mechanical HOT wakes, with saved stills after the first |
| [RE_ENGINE_START.md](RE_ENGINE_START.md) | Lens stays attached: caps 02/03/04, 05/06 sync replies, IRQ 126 edge, power-off 0A/16; sub-micro CAIF release handshake modelled (payload room rule, burst ordering; the 1-in-3 "stall" was a guest oops), IDT frame-end IRQ, develop passes complete; SPICA + SA0 JPEG HLE → full press writes DSC0xxxx.JPG/.ARW; gdb misses CPU2/3 breakpoints |

The [stock readiness replay](RE_EMULATOR_FIDELITY.md#stock-readiness-replay-with-an-extended-panel-timeout)
verified both MENU transitions and traced the original guest's continuity failure to a watchdog reset before the first APO could suspend.
A focused repeat recorded 388 watchdog feeds during native power-off preparation and passed the HOT continuity check. [Watchdog and timer trace](RE_EMULATOR_FIDELITY.md#stock-apo-with-watchdog-and-timer-tracing)
The current-overlay stock replay saved stills after each of three physical HOT resumes in the recovered epoch, following a separate factor-7 watchdog reset. [Physical lever and capture replay](RE_EMULATOR_FIDELITY.md#repeated-stock-stills-after-a-factor-7-watchdog-recovery)
The focused replay separates the CPU0 timer and watchdog on one virtual clock across three successful factor-7 shutdowns and two post-HOT still captures. [Factor-7 timer checkpoints](RE_EMULATOR_FIDELITY.md#factor-7-suspend-on-a-shared-virtual-clock)

## av-cam engine, sub-micro and interrupts
| Report | One-line status |
|---|---|
| [RE_AVCAM_IRQ_BOOT.md](RE_AVCAM_IRQ_BOOT.md) | av-cam interrupts, early task graph, sub-micro link (static) |
| [RE_USERLAND_SUBCPU.md](RE_USERLAND_SUBCPU.md) | Cold-boot userland, av-cam (LIRO) and the "sub-CPU" side |
| [RE_SUBMICRO_LINK.md](RE_SUBMICRO_LINK.md) | av-cam ⇄ sub-micro link — transport layer. Section 7: slot-A-triggered strobes restored timely shutter notices in a stock M-mode trial |
| [RE_ENGINE_TICK.md](RE_ENGINE_TICK.md) | Engine frame tick → sub-micro → UI startup |
| [RE_ENGINE_OOPS.md](RE_ENGINE_OOPS.md) | av-cam task-113 NULL `memcpy` oops |
| [RE_ENGINE_STABILITY.md](RE_ENGINE_STABILITY.md) | Nondeterministic engine failures: sensor power-on + NULL call |
| [RE_INTERMITTENT_FAULTS.md](RE_INTERMITTENT_FAULTS.md) | Power-off stall, lost shutter and panorama strip retries. The VFX classification fix restores Wide/Up save and suspend on stock and guarded CFW. |
| [RE_SA_DSP.md](RE_SA_DSP.md) | SA DSP manager protocol, Apollo motion and JPEG completion. Opt-in scene models saved native panoramas on stock and guarded CFW. |
| [RE_SA_JPEG.md](RE_SA_JPEG.md) | JPEG codec on SA0, including doorbell commands, encode/strip/sort/decode buffers, SPICA interrupts and the HLE encoder/decoder. §6 verifies dual-event 516-row S39 handback in QTest and native stock shooting. §8 verifies guarded RAW-only and 16:9 Fine M/S captures. §9 fits the scene-backed Fine S thumbnail and compares actual SPICA and JPEG transport for S22 Off and High Contrast Mono. The MakerNote changes while scene-backed effect rendering remains open. §10 identifies the HDR CamCore prepass and measures zero-filled HME reference samples at both native dispatches. §11 verifies all four orientation ADC input pairs and native JPEG Exif values from 11 saved JPEG/ARW pairs. |

## Sensor, live view, capture and playback
| Report | One-line status |
|---|---|
| [RE_SENSOR_ISP.md](RE_SENSOR_ISP.md) | Image sensor → capture front end → ISP → live view |
| [RE_LIVEVIEW.md](RE_LIVEVIEW.md) | Live-view / AE pipeline status and the live F-number gap |
| [RE_LIVEVIEW_IMAGE.md](RE_LIVEVIEW_IMAGE.md) | Live-view image content: ch51 is compressed YC 4:2:2, resize writer, injection. Opt-in colour model `-M yc-codec=on` with a private layout |
| [RE_LIVEVIEW_PIPELINE.md](RE_LIVEVIEW_PIPELINE.md) | Why YC output 0 never reaches state 2 (EE/Image pipeline, SYSV V) |
| [RE_LIVEVIEW_REQUEST.md](RE_LIVEVIEW_REQUEST.md) | Why the panel YUV live view is never requested |
| [RE_STILL_CAPTURE.md](RE_STILL_CAPTURE.md) | Still capture: RAW-buffer DMM gate and the loader boot mode |
| [RE_CAPTURE_COMPLETION.md](RE_CAPTURE_COMPLETION.md) | Sgc1 exposure completion + Iif frame end; OPD grid, Gate 3 |
| [RE_CAPTURE_TRIGGER.md](RE_CAPTURE_TRIGGER.md) | Capture sequencer (CapSeqID×phase two-level state machine), EnterCap gate, what must be injected to trigger capture deterministically |
| [RE_REVERIFY_BLOCKERS.md](RE_REVERIFY_BLOCKERS.md) | Re-verification ledger (2026-12-09): every prior "cannot/blocked/impossible" claim re-tested — 3 flipped, 3 narrowed to one input, 1 unchanged |
| [RE_RAW_DEVELOP.md](RE_RAW_DEVELOP.md) | RAW development passes, flag 22 bit 0x400 and the IDT engine; RAW-only stills in the CCNR model |
| [RE_EMULATOR_FIDELITY.md §20](RE_EMULATOR_FIDELITY.md#20-live-view-opd-results-and-exposure-limits-2026-12-15) | Experimental live-view OPD result moves P-mode exposure from 30 s to 1/4000 s. The tested lens properties leave the OSD at F1.0. |
| [RE_PLAYBACK_SWITCH.md](RE_PLAYBACK_SWITCH.md) | PLAY / AUTOREPAIR after camera stop: the Sgc1 line-latch spin |

## Display, GPU and OSD
| Report | One-line status |
|---|---|
| [RE_DISPLAY_GPU.md](RE_DISPLAY_GPU.md) | Graphics & display output (GPU / MA allocator / scan-out / HDMI / CEC) |
| [RE_DISPLAY_SCANOUT.md](RE_DISPLAY_SCANOUT.md) | Display scan-out (VPH, AIF DMA, vsync IRQs, Rigel → VDF). [Observed virtual LCD descriptor changes](RE_DISPLAY_SCANOUT.md#7-observed-virtual-lcd-descriptor-changes) |
| [RE_GPU_P3D_CMD.md](RE_GPU_P3D_CMD.md) | DMP SMAPH-S30 P3D command lists and fixed-function registers |
| [RE_GPU_P3D_SHADER.md](RE_GPU_P3D_SHADER.md) | DMP SMAPH-S30 shader unit (ISA, register files, upload) |
| [RE_HDMI.md](RE_HDMI.md) | HDMI output and CEC (TX core, HPD, DDC/EDID, VPH line output). S86 verifies 1080i, live 1080p and Auto output. S87 verifies paired native Right-key reception. MP4 playback advances across HDMI attach. The guarded replacement switches S86 output and returns to the LCD after verified SD reinsertion (§10). |
| [RE_UI_BRINGUP.md](RE_UI_BRINGUP.md) | What gates the first OSD frame: im.elf "a" → Rigel/EGL → VDF |

## Input, dial, clock, lens and audio
| Report | One-line status |
|---|---|
| [RE_INPUT_I2C_POWER.md](RE_INPUT_I2C_POWER.md) | Input / indicator / IR / I2C / sensors / NFC / RTC / power / backup modules |
| [RE_MODE_DIAL.md](RE_MODE_DIAL.md) | Shooting-mode "dial" and changing the mode in the emulator |
| [RE_WHEEL_ZOOM_DATE.md](RE_WHEEL_ZOOM_DATE.md) | Control-wheel rotation, zoom T/W mapping, blank Date/Time row |
| [RE_RTC.md](RE_RTC.md) | RTC and the stock zone-only write path (§10). The guarded Initialize wizard commits its clock through the native ModelClock force-settled state (§11). Stock and guarded S91 supply the edited day to Date Form and JPEG Exif (§12). S92 changes the local date in the native map and JPEG Exif through cold recall (§13). S91 Summer Time and Date Format reach the native editor and survive cold recall (§14). The replacement also restores the native clock zone from guarded Backup (§15). |
| [RE_HWTIMER.md](RE_HWTIMER.md) | `hwtimer_on` counter/expire warnings in the emulator |
| [RE_LENS_EMOUNT.md](RE_LENS_EMOUNT.md) | E-mount command and timing model. Section 17 verifies class-2 transport, S54 menu parity and guarded cold recall, and traces the native nonzero phase-field consumers. Archived wire captures omit the phase field, while the stock emulator's zero-valued fixture yields no focus target. |
| [RE_AUDIO.md](RE_AUDIO.md) | Microphone, speaker, system sounds and S80 playback volume. S80 verified all 16 six-bit speaker codec codes. S81 traced PIN arming and completion, preemption, and the AVIO SystemSound route with or without attached HDMI. The AVIO 48 kHz setting reaches the codec shadow independently of the packed PIN reader. The physical PIN cadence remains open. §7 decodes the packed system-sound format (32-byte shift/predictor records, mono) and maps the AudioIp interpolation filter and volume field statically. |
| [RE_NFC.md](RE_NFC.md) | NFC ("One-touch"): chip, firmware path, emulator model spec |

## Storage, USB, network and guest access
| Report | One-line status |
|---|---|
| [RE_STORAGE_USB.md](RE_STORAGE_USB.md) | Removable storage (SD / MS / SDIO Wi-Fi) and USB. Section 2.2 traces the active-high SD tab through native write and erase refusal. |
| [RE_SD_MEDIA_SERVICE.md](RE_SD_MEDIA_SERVICE.md) | SD card: §6 identifies the native AUTOREPAIR gate and confirms the unaccepted stock fresh-card prompt. §11 covers run-time insert, confirmation and return to shooting. §12 identifies the stock Android sender upstream of ScalarBoot and the interruption recovery view. §13 measures MP4 publication after physical Stop. |
| [RE_USB.md](RE_USB.md) | USB device side: controller, connection sequence, modelling plan |
| [RE_USB_DEVICE_CONTROLLER.md](RE_USB_DEVICE_CONTROLLER.md) | F_USB20HDC, HDMAC and VBUS glue: register-level device-mode spec |
| [RE_USB_HOST_PATH.md](RE_USB_HOST_PATH.md) | USB host path: userland, Sony-PMCA-RE tools, TCP cable for macOS |
| [RE_USB_APP_INSTALL.md](RE_USB_APP_INSTALL.md) | USB app install (`pmca-console install -f <apk>`) over the virtual cable |
| [RE_WIFI.md](RE_WIFI.md) | Wi-Fi (Atheros AR6003 on SDIO): RE and emulation spec |
| [RE_GUEST_SHELL.md](RE_GUEST_SHELL.md) | Guest root shell and file transfer while the stock UI runs |
| [RE_MOVIE_STANDBY.md](RE_MOVIE_STANDBY.md) | Why Movie standby was almost frozen: the mode dial photos made the LDEC model decode each stream many times and the virtual clock fell behind. First MENU 53 s → 5.5 s. Section 6: why recordings failed (event order, V period, SD write time, sound with Audio Recording Off) and the fixes. S31 stock Movie P metering control had the same dark shutter with On and Off (§6.10) §6.11 matches native MP4 Audio Recording On and Off, with silent AAC retained in Off. §6.13 traces the Movie P panel buffer in stock and guarded replacement. §6.14 resolves SPICA channel direction and locates the remaining IIB output handoff. The [Movie RC DMA diagnostic](RE_MOVIE_STANDBY.md#619-one-frame-movie-rc-dma-diagnostic) reached the final strip of the native frame. The [interrupted recording comparison](../../../packages/custom-firmware/docs/RUNG2_IMPLEMENTATION_SPEC.md#749149--native-interrupted-movie-recovery-after-sd-reinsertion) traces SD reinsertion, recovery and Format through the native controller. |
| [RE_SCENE_MODE_STILLS.md](RE_SCENE_MODE_STILLS.md) | Single-drive and lens fixes. Section 8: guarded release CFW saved stills in all 15 ordinary modes. All four Movie modes showed the same still-capture warning as stock. |

## Hardware / provenance references
| Report | One-line status |
|---|---|
| [HARDWARE.md](HARDWARE.md) | `sony-a5000` machine — hardware model & provenance |
| [NAND_PROTOCOL.md](NAND_PROTOCOL.md) | lld.ko ↔ ARM7 NAND sub-CPU / NAND controller protocol |
