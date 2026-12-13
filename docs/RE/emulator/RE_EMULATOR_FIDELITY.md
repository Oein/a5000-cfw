# Emulator timing fidelity: lost ticks, the SMP races, power-on kind (fw 1.10)

Scope: the defects that corrupted every emulator result in December 2026: jiffies running at about 64 % of real time,
the `liro.ko` suspend hang (`RE_LIRO_SUSPEND_RACE.md`), the boot-time `liro-kliro_113` oops under
`-accel tcg,thread=single` (`RE_ENGINE_OOPS.md`), the dead guest shell after boot, and the HOT / SS / COLD power-on
choice. Emulator only; the firmware is never patched.

Evidence:
* Static: `re/vmlinux.elf` (objdump; `do_timer`, `ext_timer_set_mode`, `tick_periodic`), av-cam.bin (capstone, base
  0x43541000), QEMU v10.1.0 sources (`accel/tcg/*`, `util/qemu-timer.c`, `system/cpus.c`).
* Real camera reference: `packages/data/re/device/interrupts.txt` (private): tick0 317715 vs `liro-98` (VD) 188506,
  hwtimer0 about 360/s, so on the camera jiffies follow real time.
* Dynamic: build `build-linux-fid` (QEMU worktree branch `fid`), pristine NAND clone per run, no SD, guest shell on
  UART2, host load average 5–14 (four other 4-vCPU VMs on 8 cores). Runs are named below (b*, m*, p*, s*, a*).
* Measurement helpers: jiffies_64 is at VA 0x40360240 = PA 0x80360240 (literal at `do_timer`+0x6a4); `jrate`
  compares its advance with host time over 10 s (HMP `xp`).

`[?]` = not proven. `[inferred]` = derived from the kernel side, the bootloader is not in the update package.

---------------------------------------------------------------------------------------------------------------------

## 0. Summary

| Defect | Root cause | Fix (model) | Result |
|---|---|---|---|
| jiffies at 0.63–0.66 of real time (MTTCG) | The kernel is periodic-tick only (CONFIG_HZ=100, no NO_HZ): one ext-timer match = one jiffy. QEMU timer callbacks run on the main loop under the BQL; the GPU model renders whole P3D lists inside an MMIO write under the BQL on a vCPU thread, and the host is oversubscribed. Callbacks came 10 µs late typically, 10 ms – 4 s in spikes; every period missed was merged into one match. | `cxd4115_timer.c`: reload matches are phase-locked to the channel's own time base (no drift from callback lateness), and periodic matches lost to host lateness are counted and slewed in after the acknowledge at 4× the tick rate (`catch-up`, default on; tick channels only, not the free-running hwtimers). | jiffies/real 0.994–1.000 under MTTCG at load 6–9 (m2, m4). |
| Suspend hang (`liro.ko` waker/waiter race) | A host-preempted vCPU thread inside a guest IRQs-off section (`RE_LIRO_SUSPEND_RACE.md` §3–§4). MTTCG cannot prevent it. | Deterministic SMP mode, §4: `-accel tcg,thread=single,rr-parallel=on,rr-irqoff-grace=4096 -icount shift=1,sleep=on`. | see §4.4 |
| `kliro_113` / `kliro_10` / `kliro_101` oopses with `thread=single` | Round-robin TCG runs one vCPU at a time; with `-icount shift=auto` the guest is CPU-starved and vCPU0 falls behind its siblings by whole slices, which re-opens the av-cam relative-progress races (`RE_ENGINE_OOPS.md` §3.2). | Parallel rounds (all vCPUs start a round at the same virtual time) + fixed shift + IRQs-off grace, §4. | 0 oopses in the stress runs of §4.4. |
| SCTLR fetch-delay disabled under icount | `translate.c` excluded `-icount` from the "MMU on takes effect for fetch at the next branch" rule, so every HOT resume in icount mode took a prefetch abort on the XN identity section (run p2: CPU0 in abort mode at 0xFFFF0010, SP 0). | Rule applied under icount too (§6). | HOT resume works in icount mode (p3). |
| Dead guest shell after boot | Not reproduced (§7) | — | 30/30 boots with a live shell (MTTCG), 0 dead shells in about 55 boots in total |
| SS power-on from the factory WBI | The `wbi-snapshot` machine option had been dropped by an overlay export (outer commit 67a19df). | Restored, and the HOT / SS / COLD choice now uses pm.sus_error (§5). | §5 |

---------------------------------------------------------------------------------------------------------------------

## 1. How the guest keeps time

* `vmlinux`: CONFIG_HZ = 100, periodic tick only (no `tick_nohz_*` / oneshot symbols). Each CPU has its own
  cxd4115 ext-timer channel as tick: tick0 = ch0 (IRQ 153), tick1 = ch2 (155), tick2 = ch3 (156), tick3 = ch4 (157).
  `ext_timer_set_mode` (periodic): CTRL = 0, CLR = 0x11, CTRL = 0x100, CMP = 0x2710 (10000 at 1 MHz), CTRL = 0x1102.
  CPU0's tick runs `do_timer(1)`: **one match = one jiffy**, nothing re-reads a clock to catch up.
* hwtimer0..3 = ch5..8, CTRL 0x1132 (free-running compare, re-armed by `hwtimer_on`).
* Clocksource: a free-running channel at 2 MHz (CTRL 0x1031), so `ktime` / `/proc/uptime` follow
  QEMU_CLOCK_VIRTUAL directly; only jiffies-based code (timeouts, `msleep`, APO counters in av-cam) depends on the
  tick count.

## 2. Why ticks were lost (MTTCG)

* QEMU_CLOCK_VIRTUAL timers are run by the main loop under the BQL. Trace `cxd4115_fire` (new, reports how late a
  match callback ran): typical lateness 10 µs, spikes of 10 ms – 4 s.
* gdb samples of the main thread and the vCPU threads (b1, own PID only): the main loop waited for the BQL while a
  vCPU thread held it in `smaph_write` → `p3d_run_list` → `p3d_triangle` → `dmp_shader_run` (the GPU model renders a
  whole command list inside the MMIO write). With four other VMs on 8 cores the threads are also simply descheduled.
* The old model re-armed a reload channel from "now" at each callback, so every late callback shifted the phase
  and every period that passed during a stall was merged into one match. Measured: jiffies/real 0.626 (b0), 0.657
  with phase locking alone (b1); tick IRQ rate 62–76 Hz.
* The real camera has no such loss (tick0 count matches uptime in `interrupts.txt`).

## 3. Timer model fix (`hw/timer/cxd4115_timer.c`)

1. **Phase-locked reload.** The next match is computed from the channel's own time base (`base_count` at
   `base_ns`), not from the callback time. A callback that runs late does not move later matches. [V: hardware
   counter semantics]
2. **Lost-match accounting.** A reload match that finds the flag still set, or a callback late by ≥ 1 period, is
   merged (as the hardware would merge an unacknowledged flag) and counted in `lost` / `catchup`.
3. **Slewed catch-up.** After the guest acknowledges a periodic reload channel (CLR bit 0), one counted lost match is
   re-delivered every quarter period until the count is zero (bounded to 200 = 2 s of 100 Hz ticks). This is
   QEMU's `LOST_TICK_POLICY_SLEW` idea. Only channels with RELOAD set and neither FREE nor ONESHOT (the four tick
   channels) are affected; a CTRL write clears the count. Property `catch-up=off`
   (`-global cxd4115-timer.catch-up=off`) restores plain merging. [emulator-only: on hardware a match cannot be
   late, so there is nothing to catch up]
   * First version re-delivered immediately after the acknowledge. That burst left the UI unresponsive (m2: MENU
     never opened at 60–90 s, three tries); `catch-up=off` (m3) and the slewed version (m4) open MENU normally.
4. Results under MTTCG, load 6–9: jiffies/real 0.999 / 0.994 / 1.000 (m2), 1.092 while catching up then 0.999 (m4).
   (`hwtimer_on` warnings are printed when a hwtimer match is late, `RE_HWTIMER.md`.)
5. Consequences checked: with the 10 s power-save setting the camera suspends 14–18 s (host time) after the previous
   wake under MTTCG (regression run, includes the resume itself), 11–14 s in the deterministic mode with the bounded
   auto shift and 17–23 s with `shift=1` (§4: the APO counts guest time); key holds are unaffected (300 ms holds work
   in both modes); `hwtimer_on: counter caught up` warnings: 0 in m2.

## 4. Deterministic SMP mode (closes the `liro.ko` and av-cam races)

### 4.1 Why MTTCG cannot be fixed by the timer model

Both firmware races are relative-progress races between CPUs:
* `liro.ko` suspend: the waker writes to the waiter's stack a few instructions after `wake_up_process`, with IRQs
  disabled (`RE_LIRO_SUSPEND_RACE.md` §3). On the camera those instructions cannot be delayed; under MTTCG the
  waker's host thread can be descheduled right there.
* av-cam task 113 `Sync_Kick_IDT`: a VD callback on one CPU must run before the sequence step on another
  (`RE_ENGINE_OOPS.md` §1–§3).
Reproduced again with the fixed timer (m4, MTTCG, load 9): the first APO after setting 10 s hung with CPU3 at
`R13 = 0xF3881BC0` (the runaway stack of `RE_LIRO_SUSPEND_RACE.md` §2), CPU0–2 idle in `cpu_v7_do_idle`, sub-micro
power-off request acknowledged but no p0.10 drop, shell dead.

### 4.2 Plain round-robin is worse

`-accel tcg,thread=single` (one host thread for all vCPUs) removes host preemption inside a slice, but:
* without `-icount`, virtual time is host time while only one vCPU runs at a time: each CPU gets ≤ 1/4 of the real
  time, the per-CPU slices are 10 ms of host time, so vCPU0 can be a whole slice behind; boot-time `kliro_113`
  oopses (`RE_LIRO_SUSPEND_RACE.md` §6).
* with `-icount shift=auto`: jiffies/real 0.99–1.00, but the guest is CPU-starved (shift rises; guest CPUs 64–82 %
  busy, mostly `sys`, b4) and the av-cam races fire: b2 `liro-kliro_10` NULL read at PC 0x43a2d4b2 (`ldrb r1,
  [r6,#5]`, r6 = 0) at a MENU press; b3 `kliro_113` (the `RE_ENGINE_OOPS` class) at about 50 s.
* In upstream RR+icount the vCPUs run one after another, each with a budget of `limit / n_cpus` from the *same*
  shared counter, so CPU k starts its slice where CPU k−1 ended: the CPUs are serialised in virtual time, not run
  in parallel.

### 4.3 What was built (QEMU accel, opt-in properties)

`-accel tcg,thread=single,rr-parallel=on,rr-quantum=<ns>,rr-irqoff-grace=<insns>` with `-icount shift=N,sleep=on`:

1. **Parallel rounds** (`rr-parallel=on`, `accel/tcg/icount-common.c`, `tcg-accel-ops-icount.c`,
   `tcg-accel-ops-rr.c`). At the start of each RR round every vCPU starts from the same published
   QEMU_CLOCK_VIRTUAL (`icount_parallel_round_begin`); while a vCPU runs, `icount_get_raw` returns *its own*
   position (round base + its executed instructions), and the published clock is the maximum reached. Each vCPU
   gets the whole round budget (not `/ n_cpus`), capped by `rr-quantum` (default `TCG_KICK_PERIOD`). So the four
   vCPUs advance in lock-step rounds of one quantum of virtual time, like four real cores, and no CPU can fall
   more than one quantum behind another.
2. **IRQs-off grace** (`rr-irqoff-grace=N`, new TCGCPUOps hook `cpu_irq_masked`, ARM: `PSTATE.I`). When a vCPU's
   slice ends while it has IRQs masked, it keeps running in steps of 64 instructions, up to N instructions, until
   it unmasks. A guest IRQs-off section is therefore never split across a vCPU switch (if it is shorter than N): the
   `liro.ko` waker always finishes its unlock store before the woken CPU runs. This is the model-level
   counterpart of "the camera finishes that write in a few instructions with interrupts disabled".
3. **Idle wait in the vCPU thread** (`rr_parallel_idle_wait`). With all vCPUs halted the RR thread waits for the
   next QEMU_CLOCK_VIRTUAL deadline itself (`qemu_cond_timedwait_bql_ns`, 1 ns timer slack) and then lets virtual
   time run by the real time that passed (`icount_parallel_advance`, in adaptive mode never ahead of real time) and
   fires the due timers. The upstream warp timer round trip through the main loop lost its wake-up latency on each
   of the thousands of idle periods per second (virtual time at 28–37 % of real time in s1a). Two other attempts
   were reverted: keeping `vm_clock_warp_start` set after the warp (virtual time crawled at 1.6 %), and starting
   the warp from the RR thread (crawled at 0–1 %).
4. **Fixed shift.** `shift=1` (2 ns per instruction = 500 MIPS per vCPU, the Cortex-A5 at ~500 MHz is in that
   range [?]). `shift=auto` lets QEMU raise the shift when the host falls behind, which starves the guest (§4.2).

Supporting change: `hw/display/dmp_shader.c` no longer copies the 2 × 4 KiB X/Y register files per pixel (only
registers 0–15 can be written; higher indices read the uniforms directly). The GPU model dominated the RR thread
(gdb: `memcpy` inside `dmp_shader_run`).

### 4.4 Results

All runs: load average 5–14 from four other 4-vCPU VMs on the 8-core host.

| Run | Mode | Result |
|---|---|---|
| m4 | MTTCG + timer fix | first APO after setting 10 s: **liro hang** (CPU3 SP 0xF3881BC0) |
| s1a | det, shift=1, upstream warp | 6 stress cycles (menu keys, half press), 0 oopses; virtual time 28–37 % of real |
| p1b | det, shift=1, idle wait | 10 stress cycles, 0 oopses; ratio 0.47–0.53 |
| p2 | det, shift=1, before the §6 fix | first APO + wake: prefetch abort in the resume path (§6) |
| p3 | det, shift=1, §6 fix | **24 APO suspend → HOT wake cycles OK** (suspend 17–23 s after the last input, shell 2–3 s after wake, uptime continuous); cycle 25: off-sequence stall (§4.5) |
| shift sweep | det, async GPU, fixed shift 1 / 2 / 3 | ratio 0.59–0.60 / 0.72–0.73 / 0.91–1.04 (shooting screen) |
| p6 | det, auto shift in [1, 3] | ratio 0.84–1.00 (0.84 with the menu open) |
| p7 | det, auto shift in [1, 4], async GPU | ratio 1.002 / 0.997 at the shooting screen; **3 APO cycles OK** (suspend 11–14 s after the last input), cycle 4: off-sequence stall (§4.5) |

* **`liro.ko` race: 0 hangs in 27 APO suspend/wake cycles** in the deterministic mode (p3 + p7), against a hang at the
  first APO under MTTCG at the same load (m4) and "one in three" in earlier reports.
* **No av-cam oops** (`kliro_113` / `_10` / `_101`) in any deterministic-mode run (s1a, p1b, p3, p6, p7, the shift
  sweep, the regression runs of §11).
* **Acceptance (≥ 30 consecutive cycles, zero hangs) is not met yet**, because of the different stall of §4.5 (3 in
  33 cycle attempts). It is not the `liro.ko` signature: the kernel is healthy and the shell answers.
* Boot time: shell at 8.7–10.9 s in both modes (MTTCG 8.5–10.6 s). The deterministic mode costs no boot time.

### 4.5 Open: the power-off sequence sometimes stops after the sub-micro ack

* Seen three times in the deterministic mode (p3 cycle 25, p7 cycle 4, the first APO of a final regression run):
  3 in 33 APO attempts. Under MTTCG only 4 APOs were tried in this work (one `liro.ko` hang, three clean), so
  whether the stall is specific to the deterministic mode is open.
* Board log: `sub-micro off data: factor 8, next 0x21 (off), warm` → `power-off request acknowledged (TLV 0x0a
  data[1] = 0x40)`, then nothing: no `UDIF: suspend start`, no p0.10 drop. The panel is black, the shell answers,
  `dmesg` ends with the previous resume, all four CPUs idle.
* gdb on the board state (p7): `poff_req` = 0x40 and the micro still acknowledges in every slot-B frame, so the ack
  is not lost; the CPU keeps requesting. The sub-micro link IRQs keep running; `liro-98` (VD) has stopped, as it
  does in a normal off sequence.
* So av-cam (or upm) stops between "micro acknowledged mode 0x0D20" and asking the kernel to suspend. Which task
  waits for what is not established [?]; a process/wchan snapshot of p3's stall is kept with the run data. The
  harness can recover with HMP `system_reset` (cold boot).

## 5. Power-on kind: HOT / SS / COLD (`hw/arm/sony_a5000.c`)

* **Regression found.** The SS boot (`-M wbi-snapshot=DIR`, `RE_WARM_RESUME.md` §8, `docs/RE/boot/0005`) was
  implemented in outer commits 3df36cd / a42801a and then silently dropped by the overlay export in 67a19df (a CXD SA
  logging change exported from a tree without it). `run.sh` still passed `wbi-snapshot=`, which the machine no longer
  knew. Restored from a42801a.
* **Decision** (`a5k_boot_reset`), from the inputs a bootloader has:

| Kind | Condition | Source of the rule |
|---|---|---|
| HOT | sub-micro off data +0x1B bit 0 (warm off) **and** `pm.sus_error` (hand-off +0x60) = 0 at the off **and** a valid resume vector at hand-off +0x54 | kernel side: `RE_WARM_RESUME.md` §2.1 (a)–(d), unchanged |
| SS | not HOT, a valid WBI is present (`wbi-snapshot=DIR` stands in for the nflasha5 `WBI1` header check), and `pm.sus_error` = 0 in the hand-off page of the previous run | [inferred] |
| COLD | otherwise: stage-1 loader, vmlinux + initrd; the loader presents boot mode 1 itself (`loader.sh`) | as before |

* `pm.sus_error` is read from DDR before anything is cleared (zero on the very first power-on). It is the kernel's
  flag for an off that must not be resumed; SWITCH_MODE (updater) offs set it (`RE_WARM_RESUME.md` §4 test 3), and
  they must reach stage 1, so it vetoes SS too [inferred].
* Backup 0x0051000F is an **output** of the decision, not an input: the bootloader writes the mode into the RAM copy
  of Backup.bin (HOT 2, now also SS 11; COLD 1 is written by the stage-1 loader) [inferred, `RE_WARM_RESUME.md`
  §2.1 (e)]. The value stored in NAND is not read by any modelled decision; whether the real bootloader reads it
  (e.g. to force COLD after an update) is unknown.
* Run ss1 (MTTCG, `A5K_WBI_SNAPSHOT=packages/data/re/wbi`): 1073 sections / 127 MB restored, MUMIN hand-off loaded,
  SS entry at 0x800523BC, `PM: resume of devices complete`, `Restarting tasks ... done.`, then the exception monitor
  (`vector exception (0x000)` = the `im.elf` abort of `RE_WARM_RESUME.md` §8 Blocker 2). The board could not
  present boot mode 11: no `BK4`/`BK2` RAM copy at a 64 KiB-aligned self-addressed page in the restored snapshot
  ("Backup RAM copy not found"); where the snapshot keeps it is not established [?].
* Not modelled: the WBI header/CRC check itself, re-creation of the WBI (Backup 0x510023 semantics), boot modes 10
  (WARM), 4/5/6/12.
* **How far SS gets**: unchanged from `RE_WARM_RESUME.md` §8 — kernel and the whole UDIF resume complete, then
  `im.elf` asserts in `SystemImpl::initialize_setting` (Backup 0x01700000 read short); the UI does not come up.

## 6. SCTLR fetch-delay under `-icount` (`target/arm/tcg/translate.c`)

* The board opt-in `sctlr-fetch-delay` (`RE_WARM_RESUME.md` §3.3) keeps fetching with the MMU off until the next
  branch after an SCTLR write that sets M, because `resume_turn_on_mmu` (PA 0x80052480) runs `mcr SCTLR; nop;
  mov pc, r1` from an XN identity section with no ISB.
* It was disabled under `CF_USE_ICOUNT`. In icount mode the TB therefore ended after the `mcr`, the `nop` was
  fetched with the MMU on from the XN section → prefetch abort before `cpu_init` had set the abort-mode stack →
  recursive abort. Run p2: after the first APO + `system_wakeup`, CPU0 in abort mode at the vector page
  (PC 0xFFFF0010, LR 0xFFFF028C, SP 0), CPU1–3 parked in the boot pen (PC 0x8004E738), shell dead.
* Fix: the rule applies under icount too. Cost: when the write does *not* set M, the early `exit_tb` leaves the
  rest of that TB charged but not executed (a few instructions per SCTLR write; rare). Residual [not seen]: a TB
  cut by the icount budget exactly after the `mcr` would still fetch the `nop` with the MMU on.
* Result: HOT resume works in icount mode (p3, 30 cycles, §4.4).

## 7. Dead guest shell after boot (P1c)

* **Not reproduced.** 30 / 30 consecutive MTTCG boots (scratch boot-loop harness: fresh NAND, shell within 120 s, shell still
  answering 20 s later; shell at 8.4–10.6 s), plus about 25 further boots in both modes during this work: 0 dead
  shells. The reports that counted it (boot/0026 §9: "dead guest shell after boot: 2 boots") ran emuNAND + UI
  configurations on the hot binary at load 5.5–7.6 and kept no evidence.
* **Candidate mechanisms** (not proven, kept so the next occurrence can be classified quickly):
  1. A boot-time `liro` / av-cam oops (`kliro_113` class): the exception monitor takes over the console, so the shell
     stops answering while the UI may still show. Signature: `Entering exception monitor` in `tools/klog.py`.
     Timing-dependent like §4; the timer fix and the deterministic mode both remove the known triggers.
  2. The Sony PL011 `TXRIS` / `TXFF` printk under the port lock (`RE_UART_RESUME.md`): deadlock if a printable
     message (level < `loglevel=4`) is queued from atomic context at the first TX interrupt. Signature: CPU0 spinning
     in `rt_spin_trylock` under `pl011_console_write`.
* For the next occurrence, save `info registers -a`, `tools/klog.py` and a screendump before quitting the VM; that
  is enough to tell the two apart (`tools/a5k_regress.sh -k` keeps the board log and screendumps).

## 8. SD card remove / insert at run time

* The slot's card switch is seen twice on the board: by the SoC as SYSCTL +0x10 bit 24 (active-low SD-in level,
  `mcmn_drv getmmccddata`) and by the sub-micro, which reports it in slot A byte 2 bit 4 (`RE_STORAGE_USB.md`,
  `RE_SUBMICRO_LINK.md`). Both were boot-time constants.
* New: machine property `sd-card` (`qom-set /machine sd-card on|off`) drives both; `cxd90014-sysctl` got a
  `card-in` property for the level. The medium itself is the `if=sd` drive: HMP `eject -f sd0` before removing,
  `change sd0 FILE raw` before inserting. `tools/a5kkey.py card out|in [IMAGE]` does both steps. Needs a card at
  boot (the SDHCI card device is created only when a drive exists).
* Result (MTTCG, `state/sd.img`): card out → the shooting screen shows **NO CARD**; card in → the stock dialog
  "image database file not found, create? (00:00:12)" appears, as on the camera with a card that has no database.
  Accepting it runs into the open AUTOREPAIR/Format issue (`RE_SD_MEDIA_SERVICE.md`), not tested further here.
* `info_report` from a property set via HMP prints to the monitor, not the board log (QEMU behaviour); scripts
  should check `qom-get /machine sd-card`.

## 9. Input map and helper

* `tools/a5kkey.py` maps every physical control the board models to its QEMU key (`a5kkey.py list`): wheel
  up/down/left/right/centre, wheel rotate CW/CCW (×1, ×4), DELETE, MENU, PLAY, MOVIE, power lever, shutter half
  and full press, zoom tele/wide slow/fast; plus `card out|in`, `hdmi on|off`, `wake`, `status`. Each hardware path is
  in `packages/emulator/README.md` "Keys".
* Hold times: HMP `sendkey KEY MS` holds for MS of host time. av-cam samples buttons about every 43 ms of guest
  time and input.ko debounces 4 × 10 ms; 300 ms is reliable in both modes (the deterministic mode runs guest time at
  0.84–1.0 × real time). For a true press / hold / release (half press held while the full press comes), QEMU's QMP
  `input-send-event` with `down: true/false` is the interface; not wrapped by the helper.
* "Keys during the APO wait open dialogs": not reproduced in this work (the APO runs sent no keys between the
  setting and the off). The menu sequence that sets the 10 s power save works unchanged in both modes.
* Not modelled as an input: the flash pop-up switch (P2h, open).

## 10. USB device model review (P1e, static)

A code review of `hw/usb/cxd90014_usbhdc.c` and `tools/pmca-socket/socket.py` (no MTP stress run yet in this work;
`tools/a5k_regress.sh` runs one `pmca-console info` per regression). Findings, all `[?]` until a stress run confirms:

| # | Where | Finding | Kind |
|---|---|---|---|
| 1 | `socket.py` CANCEL path | after a timeout the backend sends CANCEL, waits, then raises "timeout" even if the real IN_DONE / OUT_DONE (status OK) arrived meanwhile: IN data lost, an accepted OUT looks failed and is retried | host-side bug (certain) |
| 2 | `au_send` (`qemu_chr_fe_write_all` from MMIO) + `run_in` | a whole IN request is buffered and written with a blocking write under the BQL; a large GetObject freezes the guest until the host drains the socket; `_recvall` reassembles with `b += c` (quadratic) | timing hazard (certain mechanism) |
| 3 | `au_send`, chardev | header and payload are two writes, the socket has no `nodelay`: delayed-ACK latency per completion | host-timing dependence (likely) |
| 4 | `ep_in_take` | IN "endpoint empty" status bit 27 is set sticky and never cleared by BUFWR; the spec says it is a level | possible stalled IN (likely) |
| 5 | EPCMD INIT / STALL clear | data left in `left` after a cancelled IN survives the endpoint re-init; the next transaction reads stale bytes first | possible protocol error after a timeout (likely) |
| 6 | DMA OUT overflow | excess bytes are dropped while the host is told the full length was accepted | data loss (rare) |
| 7 | `kick` guard (100000 iterations) | exits with work possible and nothing re-kicks | theoretical stall |
| 8 | `au_receive` | a bad header magic loses frame sync for the rest of the connection | theoretical |
| H1 | `set_vbus` uses `qemu_irq_pulse` | a fast reconnect can hide the unplug edge from the firmware (GIC pulse while masked) | hypothesis |

Looks correct: header/payload reassembly, detach ordering (failures sent before DETACHED), EP0 control phases, bus
reset handshake, W0C masks, DMA arming, CANCEL keeping already-taken data in order.

## 11. Regression script (`tools/a5k_regress.sh`)

`a5k_regress.sh [-n CYCLES] [-m mttcg|det] [-q QEMU] [-s SD.img] [-k]` on one VM (ports `MONP`/`SHP`/`USBP`), fresh
NAND clone: (1) shell answers and the panel is not black, (2) jiffies/real over 10 s (≥ 0.99 MTTCG, ≥ 0.80 det),
(3) MENU opens and closes (frame hashes), (4) sets the 10 s power save through the stock menu and runs N APO
suspend → `system_wakeup` cycles (HOT: uptime must continue), (5) `pmca-console info -d socket` reports ILCE-5000
over the virtual cable (needs a Sony-PMCA-RE checkout and a Python with its requirements, `PMCA_PY`), (6) SD card in
and out at run time (`-s`; boots with `-M sd-card=off`), shell alive at the end, no kernel fault in the board log.

Measured on this host (load 5–7): MTTCG, 3 cycles, with SD: all checks pass except USB (that run had no PMCA Python),
234 s. Deterministic mode with USB: boot, jiffies 1.000, keys and USB pass in 92 s; the APO cycles take 14–20 s
each. Expected total: about 4 min + 20 s per cycle (5 cycles ≈ 6 min).

## 12. Menu-coverage items (P2) — state after this work

Only the items marked "this work" changed here; the rest is the state recorded in the named reports.

| Item | State | Where |
|---|---|---|
| Lens SELP1650 | `lens=ekit`: power, mount handshake, capability / lens-info / startup blocks, BL state 0x05, no detach. Periodic Info1/2 frames, AF drive, OSS, power zoom **not modelled**; F-number shows "F--" | `RE_LENS_EMOUNT.md` §9 |
| Sensor / live view | front end + YC to VPH ch51; synthetic content; AE loop partial | `RE_LIVEVIEW_PIPELINE.md`, `RE_SENSOR_ISP.md` |
| Half press AF/AE | key path works; AF needs the lens AF drive (open) | `RE_ENGINE_TICK.md` §12 |
| Still capture | RAW pass and OPD pass complete, stops at a trap in task 74 (result handling) | `RE_RAW_DEVELOP.md`, `RE_STILL_CAPTURE.md` |
| Playback / movie | playback switch analysed; movie start/stop not verified | `RE_PLAYBACK_SWITCH.md` |
| Flash pop-up | not modelled (open) | — |
| Wi-Fi / NFC | NFC tag + host phone protocol work; Wi-Fi peer partial | `RE_NFC.md`, `RE_WIFI.md` |
| HDMI | hot-pluggable TX + CEC, UI on console 1 | `RE_HDMI.md` |
| USB / charging / battery | USB MTP, app install, updater; charging and battery level not modelled beyond the fixed 98 % | `RE_USB*.md` |
| SD remove / insert | **this work**: run-time switch, NO CARD and the database dialog appear (§8) | §8 |
| RTC | host time via `-rtc`, menu date kept for the session | `RE_RTC.md` |
| Demo mode | greyed out in Setup page 2 when booted without a card (seen while setting the power save); not exercised | — |
| Inputs | **this work**: `tools/a5kkey.py` map + helper (§9); every modelled control reachable by HMP `sendkey` | §9 |
