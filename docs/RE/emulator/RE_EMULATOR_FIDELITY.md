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
| SS power-on from the factory WBI | The `wbi-snapshot` machine option had been dropped by an overlay export (outer commit 67a19df); once restored, SS skipped stage 1, so the RAM copy of Backup.bin was missing and `im.elf` asserted. | Restored; the HOT / SS / COLD choice uses pm.sus_error; SS now runs stage 1 (NAND work) first and loads the snapshot at its hand-over (§5). | Shooting screen by 40 s, MENU works, power save → HOT works after SS (3 runs). |
| Power-off stall after the sub-micro ack (det mode) | QEMU_CLOCK_VIRTUAL ran backwards across vCPUs in parallel rounds; a 1 ms utimer sleeper was scheduled 21 min ahead (§4.5). | Virtual clock monotonic for device models; `cxd4115` guards against a clock behind its time base. | 40/40 APO cycles, 16/16 lever cycles. |
| Lever-off power-off: task 74 divide-by-zero | OPD capture-mode result block missing (§13). | OPD result block. | Lever off works; still capture passes task 74. |
| USB model findings (§10) | See §10. | §15. | 0 transport stalls; a 2nd session right after a clean one waits on the firmware's mode switch (open, §15). |
| Lens init stopped after block 07 | With exact timers, a short body frame holds P5.4 high < 1 ms; the lens model's P0.5 "echo after 1 ms" swallowed the pulse, and av-cam polls its RX ring only on P0.5 edges (§16). | P0.5 delay line; reply streamed at 750 kbaud; FIFO tail + PL011 receive timeout on UART1. | All 8 startup blocks answered; next wall: detach 8.6 s later (§16). |
| HMP `xp` of the GIC distributor segfaulted QEMU | upstream `gic_get_current_cpu` with no current CPU | debug reads answer as CPU 0 (§14) | — |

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

5. **Interrupt hold** (`rr-irq-hold=1`, added later, §17.3). An interrupt that one vCPU raises at a vCPU that
   is behind it in the round becomes visible only when the target reaches the sender's position. Without it the
   target saw it at the start of its slice, up to a quantum before it was sent.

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

### 4.5 Resolved: the power-off stall after the sub-micro ack was a backwards virtual clock

* **Symptom.** Deterministic mode only, 1 in 4–25 APO cycles (p3 cycle 25, p7 cycle 4, acc1 cycle 4, s1 cycle 14).
  The board log reaches `power-off request acknowledged (TLV 0x0a data[1] = 0x40)` and stops. The shell still
  answers and all CPUs are idle.
* **Which task, waiting on what (s1, gdb + upm trace).** A gdb breakpoint on upm.ko's time-tag logger `sub_E1E4`
  (0x3F3281E4) shows the chain stopping at `OFF_CMP do liro_sus(inact)`: upm sent `UPM_CMD_OFF` (0x920143) to av-cam's
  LIRO_PMCB queue 0x920195 and got no `LIRO OFF_CMP`. Inside av-cam:
  * the PMCB callback `4358C548` starts task 8 (`act_tsk(8)` through liro.ko);
  * task 8 (`439B1A86`) stops its part and sets flag 0x10 bit 1, starts task 9, and waits in
    `twai_flg(0x10, 3, TWF_ANDW)`;
  * task 9 (`439BD6E2` → `439be886`) is a list of subsystem stops with progress records
    (`4358c6d4(1, 2, 0, line, id)`, last record at VA 0x43D3B018). Bit 2 is set only after the list returns.

  At the stall the last record was line 0x71 / id 0x126. Task 9 was inside the next step, the vfunc +0x20 of the
  singleton `4358fc58` (`43591554`), in its 1 ms poll `4358fca4` (OSAL delay service 0x910041, 1000 µs, poll counter
  6 at object +0x5C8). ps showed it in `utimer_res_sleep`.
* **Why it slept for 21 minutes.** Walking utimer.ko's sorted alarm list (`.data` + 0x8 in the live module) found
  task 9's wake-up 692 s in the future, behind entries a few ms ahead. utimer's clock is `base + hwtimer0 COUNT`
  (cxd4115 ch5 +0xC, 1 MHz, read through `hwtimer_read_clock_cpu(0)`). The 1 ms delay had been added to a COUNT read
  ≈ 1271 s ahead. That figure is the signature of a negative delta through `muldiv64`: (2^64 − d) · 10^6 / 10^9
  mod 2^32 = 0x4BC6A7EF ≈ 1271.3 s.
* **Root cause.** In parallel rounds (§4.3) a running vCPU read *its own* position as QEMU_CLOCK_VIRTUAL. A vCPU
  behind the one that had last written ch5 CTRL (`hwtimer_on` re-arms it on every alarm) read a "now" earlier than
  `base_ns`. On the camera all cores read one monotonic counter. Confirmed on the stalled VM: when the bogus wake-up
  time came, the off sequence finished by itself (`sub-micro power off (factor 8, warm)`, about 16 min after the
  stall).
* **Fix (accel, emulator-only).**
  * `icount_get_raw_locked` returns the published clock, i.e. the furthest vCPU, to every reader, so the clock never
    runs backwards.
  * `cxd4115_timer.c` refuses a backwards delta and warns once (`virtual clock behind channel`); it has never
    fired since.
  * The idle wait (§4.3 item 3) advances at most to the next timer deadline (`icount_parallel_lag`).

  Inner commit `fbc5fef`.
* **Only in det mode.** Under MTTCG QEMU_CLOCK_VIRTUAL is the host monotonic clock, so this stall cannot happen
  there. The MTTCG `liro.ko` hang (m4) is the different mechanism of §4.1.
* **Other symptoms.** Any utimer sleeper could be hit: input repeat, av-cam polls, the VD task. So "keys dead for
  minutes" in det mode had the same cause; it recovers when the bogus wake-up time passes. The lever-off failure
  was the different OPD defect of §13.
* **Acceptance (det mode, `A5K_DET=1`, load 5–9).**
  * a3: **40/40 APO suspend → HOT wake cycles**. Suspend 12–18 s after the last input, shell 2–3 s after the wake,
    uptime continuous. 0 clock warnings.
  * l3: **16/16 lever OFF → ON cycles** on a fresh VM. Off 4–5 s after the lever (factor 7, warm), HOT on, shell
    15–16 s after the lever, MENU opens afterwards. Needs the OPD fix of §13.
  * Real-time ratio (jiffies / host time, `jrate`): 1.000 in steady state (m6, m7: 4 × 25 s). During the first
    30 s after the UI comes up it is 1.07–1.14: virtual time catches up after falling behind during boot.
  * Boot: shell at 10.7–11.5 s, MENU responds at about 36 s.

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
* Run ss1 (MTTCG, `A5K_WBI_SNAPSHOT=packages/data/re/wbi`, direct SS without stage 1): 1073 sections / 127 MB
  restored, MUMIN hand-off loaded, SS entry at 0x800523BC, `PM: resume of devices complete`, `Restarting tasks ...
  done.`, then the exception monitor (`vector exception (0x000)` = the `im.elf` abort of `RE_WARM_RESUME.md` §8
  Blocker 2). The board could not present boot mode 11: there is no Backup RAM copy in the restored snapshot.
* **Why (static, map.tsv).** The snapshot leaves out exactly the regions the bootloader builds from the NAND: no
  section covers 0x80000000–0x80028000 (MUMIN hand-off) or the RAM copy of Backup.bin at PA 0x82EC0000. Without
  that copy, `backup.ko` has nothing to serve after the resume, so `Backup_nread(0x01700000)` returns short and
  `SystemImpl::initialize_setting` asserts.
* **Fix: SS after stage 1** (inner commit b58f602). On an SS power-on the board runs stage 1 (the loader does the NAND
  work from the current NAND: MUMIN hand-off, Backup RAM copy, wbimem preloads), and at stage 1's hand-over it loads
  the snapshot sections and enters the SS resume vector instead of vmlinux + initrd. The boot mode 11 is written
  into the RAM copy that stage 1 built (`SS: Backup 0x0051000f (loader boot mode) 1 -> 11`). `nand_lowmem.bin` is no
  longer needed (the direct path and `A5K_SS_LOWMEM` were removed).
* Runs ss2 / ss3 (det, fresh NAND, no card): shooting screen by 40 s (at 20 s it shows the "Shooting mode switch"
  overlay), MENU opens, half press works, no exception. ss1 with the new path: the camera ran 317 s, powered itself
  off (power save, factor 8, warm) and a MENU press made a HOT resume. SS has no ttyAM1 shell (the snapshot's
  `console=ttynull` and its init stand), so checks use screendumps.
* Not modelled: the WBI header/CRC check itself, re-creation of the WBI (Backup 0x510023 semantics), boot modes 10
  (WARM), 4/5/6/12.
* **How far SS gets**: to the shooting UI (above). The snapshot is a foreign camera's RAM, so anything it holds that
  does not match this NAND (settings, the image database) is the snapshot's. COLD stays the default.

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
* **Detector** (`tools/a5k_regress.sh`, `shell_diag`): when the shell does not answer, the script records the VM run
  state, the shell chardev and host socket state, UART2's FR / CR / IMSC / RIS (read over HMP `xp`), the last
  `klog.py` lines, and classifies the UART side: UART disabled, receiver disabled, RX interrupt masked (nobody
  reads ttyAM1), RX data unread (reader not scheduled, guest hang), TX FIFO full (printk under the port lock), or
  open and idle.
* **Det mode and the timer fix**: no dead shell in about 120 det boots and wake-ups in this work (acceptance runs a3,
  l3, m9–m11, us1, p2b, ln1–ln21, r1/r2). The first shell answer after a HOT wake takes 2–3 s.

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

(7, `-c`, needs `-s` and `A5K_LENS=ekit`; 2026-12-14) **capture → file → playback**. The VM boots with
`-M shoot-mode=m`. The card is inserted. A card without `AVF_INFO` opens the stock "Image database file not found.
Create?" dialog; the script confirms it, waits for the build and closes "Done.". Then:
- a full press (800 ms: S1 then S2; a 300 ms press ends before the release) must add a JPG to `DCIM/*MSDCF`
  (read host-side from the SD image). The JPG's size must be a multiple of 32 KiB and it must start with FFD8;
- the script waits until the card settles (JPG = ARW count, unchanged for 20 s): PLAY is not taken while the
  camera writes, and the NAND's continuous drive writes 2–3 pairs per press;
- PLAY (retried up to 3 times while VPH ch51 still reads the live-view buffer), then the middle line of the buffer VPH ch51 reads (`0xF3441220`) must be lit (> 50 % luma > 8);
- a half press returns to shooting.

Check 4 sets the power-save time to 10 s. After its APO cycles the script sets it back to the NAND's 5 min (MENU →
OK → OK → up ×3 → OK, verified by screendumps). The keys are MENU, OK reopens Setup page 2 on the item, and the
list cursor is on 10 s. If the camera is suspended anyway, the script wakes it (`system_wakeup`) before OK, the
shutter and PLAY. PLAY counts as taken when VPH ch51 moves to a playback display buffer (≥ 0x9D000000). The live
view cycles through three buffers (0x8CE00000, 0x8CF34000, 0x8D068000), so "ch51 changed" is not a test.

**Correction (2026-12-15): "PLAY is not taken after an APO HOT resume" was a harness artefact, not a camera bug.**
Traced with the stop-chain probes (`RE_PLAYBACK_SWITCH.md` §8):
- After a wake the camera restarts (selector request 0x3003, done about 8 s later). PLAY then works: ch51 moves
  to 0x9D400000 and request 0x3007 runs.
- With 10 s power save, the camera starts the next power-off (0x3007 stop, 0x300E) about 10 s after the last
  key. After a capture this is about 26 s after the press, because the writes count as activity.
- A key that arrives during that power-down sequence is dropped, and the camera then suspends.
- Check 7's PLAY fell into exactly that window. The ch51 test missed it because the live view rotates buffers.
- Keys that arrive while the camera is suspended wake it as modelled: S, MENU and PLAY after an idle off.

**Second correction (2026-12-15): the PLAY failure after the APO cycles had a second, real cause.** With the power-save
time restored, `-n 3 -c` still failed: the capture after the cycles never left path-selector state 0x3B. Cause: the
unmodelled face-detection pyramid unit (0xF3040000, IRQ 73) leaked one 833 KB DMM unit per live-view session until face
allocation failed (§19.1). Fixed in inner `eng` a1c673d; `-n 3 -c` then passes with 0 failed checks.

Why M: AE metering is not modelled. The auto modes and P settle on 30″ (with long-exposure NR), so one still takes
minutes. The NAND's M setting (1/640) writes the JPG about 5 s after the press. Results (0 failed checks with a
blank card and with a card holding captures): `RE_SA_JPEG.md` §7.6.

Measured on this host (load 5–7): MTTCG, 3 cycles, with SD: all checks pass except USB (that run had no PMCA Python),
234 s. Deterministic mode with USB: boot, jiffies 1.000, keys and USB pass in 92 s; the APO cycles take 14–20 s
each. Expected total: about 4 min + 20 s per cycle (5 cycles ≈ 6 min).

## 12. Menu-coverage items (P2) — state after this work

Only the items marked "this work" changed here; the rest is the state recorded in the named reports.

| Item | State | Where |
|---|---|---|
| Lens SELP1650 | **this work**: the startup sequence (01 07 0B 08 09 0D 10 0A) completes again after the exact-timer regression (§16). 8.6 s later the body cuts the supply and retries (`DETACH RETRY debug:0`, BL 0xF2 after 4); no type-1 periodic frame is ever requested. AF drive, OSS, power zoom, lens comp. not reachable; shutter and MOVIE show "check the lens" | §16, `RE_LENS_EMOUNT.md` §9–11 |
| Sensor / live view | front end + YC to VPH ch51; synthetic content; AE loop partial | `RE_LIVEVIEW_PIPELINE.md`, `RE_SENSOR_ISP.md` |
| Half press AF/AE | key path works; AF needs the lens AF drive (open) | `RE_ENGINE_TICK.md` §12 |
| Still capture | **Update 2026-12-14 (`RE_SA_JPEG.md`):** with `lens=ekit`, a full press runs the release handshake, exposure, read-out, develop, SPICA and the SA0 JPEG codec. It writes `DSC0xxxx.JPG` (synthetic picture, [H] HLE codec) and `.ARW` to the card. The Exif orientation was 3 (180°): the orientation ADC read full scale. Since `eng` 8756347 it reads level and the Exif orientation is 1 (`RE_SA_JPEG.md` §6). Before that (`RE_ENGINE_START.md` §2), it stopped in the SA DSP stage. Earlier: the task-74 trap is gone (OPD result block, §13). With no lens the full press shows "check the lens" (stock behaviour); with a card the repair model switch stalls (`RE_SD_MEDIA_SERVICE.md` §10), so no file is written yet | §13 |
| Playback / movie | Single-image playback, index navigation, zoom, Delete and return to shooting run on the pinned build. Its index thumbnails stay black. With the kit lens in M mode, MOVIE opens the REC display and can create a zero-byte MP4. The opt-in IRQ 99 candidate reaches encoder start and task-30 activation dispatch. A completed stop and playable file remain open. | `RE_SA_JPEG.md` §7 and movie/0003 |
| Flash pop-up | Key F flips CAkey1 bit 9 (FLASH_POPUP, active low) in the sub-micro frame. A cold pinned run with the kit lens in M and a seeded card logged both head transitions. The stock OSD showed no flash icon after raising the head. A full press with the head up saved two JPEG/ARW pairs. Both new JPEGs had Exif Flash `0x0010` (did not fire, compulsory suppression), matching the prior two JPEGs on the card. Charge remains unmodelled (power sub-board path, engine events 0x201D–0x201F). Artifacts: `packages/emulator/state/recovery/flash-cold/`. | `a5kkey.py flash` |
| Wi-Fi / NFC | NFC tag + host phone protocol work; Wi-Fi scan lists the model's "QEMU-AP"; peer partial | `RE_NFC.md`, `RE_WIFI.md` |
| HDMI | hot-pluggable TX + CEC, UI on console 1. **This work** (p2b): plugging switches the camera to playback ("no memory card" with no card), as the real camera does | `RE_HDMI.md` |
| USB / charging / battery | USB MTP, app install, updater; charging and battery level not modelled beyond the fixed 98 % | `RE_USB*.md` |
| SD remove / insert | **this work**: run-time switch, NO CARD and the database dialog appear (§8). Answering the dialog ends in the stuck repair model switch (`RE_SD_MEDIA_SERVICE.md` §10, open) | §8 |
| RTC | host time via `-rtc`, menu date kept for the session | `RE_RTC.md` |
| Demo mode | greyed out in Setup page 2 when booted without a card (seen while setting the power save); not exercised | — |
| Inputs | **this work**: `tools/a5kkey.py` map + helper (§9); every modelled control reachable by HMP `sendkey` | §9 |

## 13. OPD capture-mode result block: the lever-off power-off (`hw/misc/cxd90014_opd.c`)

* **Symptom.** In the first lever-off of a deterministic-mode run (q1L) the camera never powered off. Board log:
  av-cam oops `liro-kliro_74 PC 0x439b193e` (the divide-by-zero assert at 0x439B193C). This is the Gate-3 trap of
  `RE_CAPTURE_COMPLETION.md` §0.2–§0.3: the lever-off runs a RAW develop pass (task 74, `43973F50`, two frames).
  Its marshaller `437904F8` divides each zone's sumA by its count, and the counts were all 0.
* **Registers (V, gdb on the live pass):**

  | Register | Meaning |
  |---|---|
  | 0xF3031084 | mode: 0 in live view (START from lr 0x439758B3), 0x1100 in the capture pass `43973F50` |
  | 0xF3031098 | bus address of the zone descriptor: column bounds at +0x10 (12 bytes), row bounds at +0x1C (10 bytes). Live view double-buffers it at 0x11D49E80 / 0x11D49F00 |
  | 0xF303109C | bus address of the result block (0x11D4A000, also in the av-cam global 0x43E33058) |

  The CPU address is the bus address | 0x80000000.
* **Result block layout (V, from the consumers):**

  | Offset | Contents | Consumer |
  |---|---|---|
  | +0x000 | 99 cells `{u16 count, u16 pad, u32 sumA, u32 sumB}` (0x4A4 bytes) | memcpy'd into the capture grid by `439abe9c` |
  | +0x4A8 | 0x90 bytes | copied raw |
  | +0x538 | 99 × u16 | — |
  | +0x600 | 99 × u32 | — |
  | +0x78C | 99 × `{u32, s32 a, u32 n, s32 b}` | `439ac034` stores a·0x2000/n at +0xDBC |
  | +0xF48 | u16 kind | `439ac010` returns it; the grid is filled only when it is 0x1000 |

  Before this work the model wrote nothing: kind ≠ 0x1000 meant `4396a7c0` returned early, so the grid stayed as the
  per-frame memset left it (all 0), and the divide trapped.
* **Model.** When a pass ends with mode & 0x1000, the model writes the block through the system address space.
  For each zone: count = zone pixels / 64 (zone size from the descriptor; fallback 4 × 3), sumA = sumB = count ·
  0x200 (a uniform mid grey), +0x538 = 0x200, record `{count·0x200, count, count, count}`, kind = 0x1000.
  Provenance: the layout and the kind gate are V (consumers plus a gdb trace of the pass). The values are H: a flat
  scene, chosen so that no divide is by 0 and AE sees mid grey. Inner commit `12b3f37`.
* **Result.** l1: 3/3 lever OFF → ON cycles. Each powered off after 4–10 s (factor 7, warm), came back HOT, and
  MENU worked afterwards. The q1L oops is gone. The longer acceptance run is in §4.5.

## 14. USB after a HOT resume, and two harness traps

* **The kernel side (V, objdump + gdb).** `fusb_otg` keeps a control state at `g_fusb + 0x80`: 1 = stopped,
  2 = started.
  * `fusb_stop_control` (0x401D9884, ioctl from userland's `UsbControl` thread) disables GIC 232/233 and sets
    state 1. It runs early in every off sequence.
  * `fusb_otg_suspend` / `_resume` (UDIF channels 0–7) do nothing while the state is 1. So after a HOT resume the
    VBUS interrupt stays disabled until `UsbControl` calls `fusb_start_control` (0x401D9918) again.
  * Measured: about 1 s after the wake, `start_control` re-enables both IRQs and **samples otg+0x10 directly**
    (`fusb_notify_vbus(level)`). A cable that was plugged in meanwhile is therefore still seen.
* **Result (u6, det mode).** An APO HOT resume, then `pmca-console info` 3 s after the wake: `start_control` →
  `notify_vbus(present)` → enumeration → "ILCE-5000". USB works after HOT resume.
* **Harness trap 1: a 10 s power save racing a USB session.** With a 10 s power-save time, a USB session started
  ≥ 10 s after the last key lands in the off sequence (`stop_control` → VBUS IRQ disabled → the camera powers off
  under the client). That was every "USB after HOT" failure seen in this work (m8). Connect right after the wake,
  or use a longer power-save time.
* **HMP `xp` of the GIC distributor used to kill QEMU.** `xp` on 0xF8001000–0xF8001FFF segfaulted QEMU in upstream
  `gic_get_current_cpu`: the monitor thread has no `current_cpu` (core u1). Fixed: such debug reads now answer as
  CPU 0 (`hw/intc/arm_gic.c`).
* **gdb stub and `system_wakeup`.** Attaching gdb to a *suspended* VM makes HMP `system_wakeup` a no-op: the run
  state becomes debug. Attach after the wake.

## 15. USB model fixes (§10 findings) and the stress run

**Changes** (`hw/usb/cxd90014_usbhdc.c`, `tools/pmca-socket/socket.py`, chardev `nodelay=on`):

| §10 # | Fix |
|---|---|
| 1 | `socket.py`: after a CANCEL, a completion that crossed it on the wire with a status other than CANCELLED is returned as the result. |
| 2 | `au_send` queues the frame and writes it non-blocking. The rest goes out from a chardev watch (`G_IO_OUT`), so no write blocks the BQL. `_recvall` takes 1 MiB chunks into a bytearray. |
| 3 | `TCP_NODELAY` on both ends. |
| 4 | BUFWR on an IN endpoint clears status bit 27 (endpoint empty). |
| 5 | EPCMD INIT and STALL-clear drop the leftover IN bytes (`left`). |
| 6 | DMA OUT overflow: the rest of the packet stays in the endpoint buffer (full, ST26) instead of being dropped. |
| 7 | The kick guard logs when it is hit (0 times in the stress run). |
| 8 | A bad A5KU header is reported and the connection is dropped (the client reconnects in sync) instead of reading garbage. |
| H1 | A reconnect within 500 ms of guest time keeps VBUS off for that long, so the firmware's level-sampling VBUS handler sees the unplug. |

**Stress run us1** (det, `tools/…/usbstress.sh`, 5 rounds). Each round runs `info`, then `install -f` of a 0.3 MB APK,
then an install killed after 3–8 s (unplug mid-transfer), then `info` again.
* Transport: 0 bad headers, 0 kick-guard hits, no stall inside a session. Every session that the camera accepted
  completed. After every mid-transfer unplug, the next `info` succeeded (5/5).
* **Failures: the camera does not accept a second connection soon after a clean session** (round 1 install, rounds
  2–5 `info`).
  * Trace: VBUS on, the A5KU hello is answered, but the gadget never pulls up (`attached` never comes) for
    60–180 s.
  * The screen meanwhile shows "촬영 모드 전환" (*switching shooting mode*) or a half-drawn shooting OSD, and the
    power-save timer does not run (m11: no APO within 240 s after a USB session).
  * A session cut mid-transfer does not leave the camera in that state.
* **Diagnosis (not a USB-model defect).** Leaving USB mode makes the ModelManager switch from ModelUsbMtp back to
  the shooting tree. That switch needs the camera engine's mode change (`EE_STOP` / camera-mode sequencer,
  `RE_SD_MEDIA_SERVICE.md` §2, §10), which completes late or not at all in the emulator. The same stall blocks
  inserting a card without a database (repair model) and the power save after USB. **This is the largest open
  fidelity gap** found in this work. Next step: time the `EE_STOP_CMD` → `EE_STOP_CMP` path after a USB detach with
  the probe set of `RE_SD_MEDIA_SERVICE.md` §8.

## 16. Lens line: the startup handshake regression and the next wall

Files: `hw/misc/cxd90014_lens.c`, `hw/char/pl011.c` (`rx-timeout`), `hw/arm/sony_a5000.c` (UART1 wiring).
Run with `A5K_LENS=ekit` (det mode).

* **Symptom.** The body sent block 01 and block 07, got the 01 answer, and never took the 07 answer. After the sync
  timeout (about 1.9 s) it logged `[BL]DETACH RETRY count:1..4` and `FORCE LENS DETACH`, ending in BL state 0xF2
  (`xp 0x83D707C8`). The same happened in MTTCG mode, so it was not a det-mode effect.
* **Who reads the RX ring (gdb hbreak, ln14 / ln17).** `43993840` (RX poll: ch0 `+0x04` progress plus up to 16
  bytes read from the UART1 FIFO by PIO) is called only from `43a4a730`. That runs in the IRQ handler of
  **Linux IRQ 126**: the `irq_desc` at 0x403652A0 starts with 0x7E. IRQ 126 = GPIO P0.5 = the lens' "H1 echo"
  line (121 + 5, `RE_LENS_EMOUNT.md` §2). The GPIO model holds an edge interrupt for 1 ms, so each P0.5 edge gives
  about 1 ms of repeated polls.
* **Root cause.** The model drove P0.5 as "the level of P5.4 sampled 1 ms after its last edge". Before the timer fix,
  late one-shots kept P5.4 high for 2–3 ms per frame. With exact timers a short frame holds P5.4 high for its TX plus
  450 µs (block 07: 0.66 ms). The pulse was swallowed, P0.5 never moved, and nothing polled the ring.
* **Model now** (all delays `[hypothesis]`):
  * P0.5 is a delay line of P5.4 edges: 1 ms in the handshake, 50 µs in UART mode.
  * In UART mode the falling edge also waits until the reply and the UART receive timeout are over. An edge during a
    long reply (block 08: 210 bytes, 2.8 ms) handed the body a partial packet (DATASIZE_NG class).
  * The reply streams at 750 kbaud from 50 µs after P5.4 falls.
  * The RX DMA takes it in bursts of 8 bytes (UART1 IFLS = 0x12, RX 1/2), handed over at the body's `+0x04` reads.
    The last `len % 8` bytes go into the UART1 RX FIFO through its chardev.
  * UART1 is a PL011 with the new `rx-timeout=on` option and a 48 MHz UARTCLK (IBRD 4 / FBRD 0 is av-cam's 750 000
    baud setting). It raises RTIS 32 bit periods later. av-cam's `liro-151` handler clears it, and the poll reads
    the tail by PIO.
* **Result** (ln19–ln21): 01, 07, 0B, 08, 09, 0D, 10 and 0A are all answered first try, every power-up.
* **Next wall (open).** 8.6 s after block 0A, with no traffic in between, the body drops P2.11 and the lens supply
  (sub-micro TLV 0x0A data[1] 0x21 → 0x20) and starts again: `[BL]DETACH RETRY count:1 debug:0`, no SYNC TIMEOUT.
  After four tries: `FORCE LENS DETACH`, BL 0xF2. No type-1 frame (the periodic Info 5/6 traffic of §11.8) is ever
  requested.
  * So after the init the body waits for something the emulator does not produce. Candidates: the live-view VD-driven
    lens sync (`RE_LENS_EMOUNT.md` §11.8–11.10, AE control never started), or a lens-side line state after init (P0.5
    idle level) [?].
  * The screen keeps the shooting OSD. Shutter and MOVIE show the stock "check the lens" dialogs, as with no lens.
* **Regression checks.** No lens: shell 9.0 s, MENU, shell alive (r1). Lens: shell 9.2 s, shell alive (r2).
  UART0 / UART2 do not use `rx-timeout`.

## 17. The three "waits on the engine" stalls, root cause first (2026-12-14, det mode)

Coordinator's framing: three symptoms of one family (the firmware waits for events the model never produces). The
analysis split them. Two were not firmware waits. The third is a real engine wait, and it sits above the lens model.

| Symptom | Exact wait / cause | Who should produce it | State now |
|---|---|---|---|
| Run-time card insert ends in "cannot read the memory card, re-insert" / the repair model switch never finishes | **Harness, not firmware.** `a5kkey.py card out` runs `eject -f sd0`. `card in` without an IMAGE only switched the slot back on, with no medium in the socket. The host then saw CMD8 / CMD55 / CMD5 / CMD1 time out in a loop (`mmc_mmcp_detect_uhs err=-1024`, `trace sdhci_*`). | — | `card in` refuses to run without a medium (it prints "give the IMAGE"). Blank card at cold boot: "image database not found, create?" → OK → "Done" → OK → shooting screen. The same card out and in at run time: shooting screen. A second blank card at run time: the same create-database dialog → Done → shooting. |
| No shooting screen after a USB session | Not a stall. (USB after a power-save wake failed for another reason: the GIC lost the VBUS trigger type at the HOT power-on, fixed in §17.1.) After the session the camera opens **playback**: "no images in this view" with a card, "no memory card, cannot play" without. A half-press returns to shooting [stock behaviour is not confirmed on the device]. The real defect was a **reconnect within about 0.6 s** of the unplug: the VBUS IRQ saw it, but the USB service was still switching USB → playback and never started the gadget (no pull-up for 100 s). | USB service | Replug hold raised to 1.5 s of guest time (`AU_REPLUG_MIN_NS`, [H]: 1 s and more always enumerated). 6 back-to-back info sessions: ok. 5 sessions with a card plus 3 without: ok. usbstress 4 rounds: info and info-after 4/4; one install failed in round 1 (header None: the client got a proxy message shorter than its 8-byte common header, `Struct.unpack` → None; not reproduced in 4 more rounds with a logging client, §17.5). |
| No power save after a USB session (m11 `apo=NONE`) | Not a stall. The clean NAND's Power Save Start Time is **5 min** (stock menu, shown selected), not 1 min. The 240 s wait was too short. | — | The mixed session sets 1 min from the stock menu. |
| Lens detach 8.6 s after init (`A5K_LENS=ekit`) | BL sync state 5. A per-V callback (`436b57d0`, about 20 ms after VD, measured with the evsel counter against the VD time at `0x43D706E4`) compares the current SYSV VD count (`0xF3402098` low byte, via `43ab5486`) with the VD stamps of the last lens replies that carried **block 05** and **block 06** (Info1/Info2 answers; record indices `0x43ED7080` / `0x43ED7084`, stamp = record +0x0D, written at RX poll time). On a mismatch, `436b43bc` sets BL+0x4F. The type-0x0B counter (`436b50bc` table) then counts consecutive V. At the limit (`0x43CC5BC0` = 0xFF, capped at 0xEF = 239 V ≈ 8.0 s) it sets error 06/07 (`436b479c`). The BL main (`436b8b10`) then logs DETACH RETRY 1..4, then FORCE DETACH (BL 0xF2); LastLensError = 0000. | The body's per-V request of blocks 03 (Info1, 21 B) / 04 (Info2, 14 B), answered by the lens with 05 / 06. The only producer is `436b5188` (the send queue, event 7 `436b4e38`), and it is reached for these blocks only from the lens-control layer `436cfb70` ← `4380bd34` ← `4385ec74` / `4380cabc`. That is the AE-control unit, which never starts in the emulator (`RE_LENS_EMOUNT.md` §11.8–§11.10). After block 0A the body sends nothing (trace `a5k_lens_frame`, no P5.4 edge). | **Superseded (2026-12-14): it was a lens-model gap.** The block-01 capability bitmap lacked ids 2/3/4, so `436B5EC8` had empty Info buffers and sent nothing; with them declared the body sends 03/04 every V and no detach occurs (`RE_ENGINE_START.md` §0–§1). Original analysis: no faithful lens byte or line can make the body send. The next layer is the engine event that starts AE control (§11.10 "next layer"). The narrowest HLE that would keep the BL path honest is a lens that answers a body Info1/Info2 request; it already does for type 2, and type 1 would need the same handling once the body sends. |

Timing windows decoded on the way (for when the body does send). `436b54c0` checks that the Info1 reply arrives
8500–9500 and the Info2 reply 10000–11500 units after VD, where unit = (evsel `+0xE0` ticks) >> 1. Below the window
or at ≥ 0x411A it logs "VD Rap Detect"; above it, "Violation of rule". Both only log. With the model's 1 MHz evsel
clock the Info2 window falls after the 20 ms check. That suggests the real evsel counter runs at 2 MHz (the model
says 1 MHz [?]). The windows are then 8.5–9.5 ms and 10–11.5 ms after VD, both before the check. This is not
changed: it affects every evsel comparator.

Capture chain (item 3 of the brief), state measured here. No lens, card with a database, "Release w/o Lens" =
Enable (Custom tab p3, stock menu). A full press gives the shooting screen with the SteadyShot-off mark and a
30" shutter (black scene, AUTO). The remaining-shots count stays at 36 and no file is written. The av-cam log ring
then holds only the periodic `P2S Error:Last trans is not end. -50 0` / `Error : GetImagerTemperature` /
`int_LM_Send1st_Handler: EC_VD_Post had been still running` / `Sync_Kick_IDT: overflow` lines (about 1 per
second). The P2S model completes every start (20 starts / 20 done in 2 s). So the capture stops in the engine
layer, the same family as the AE-control start, and this pass did not get further.

### 17.1 USB after a power-save HOT resume: GIC trigger types lost at the HOT power-on (fixed)

`mix2.sh` (scratch harness; det, no lens) sets Power Save Start Time = 1 min from the stock menu. Each round then
does a USB info session, half-press, MENU, card out → in (odd rounds a fresh card through the create-database
dialog, even rounds the database card), half-press, power save, and `system_wakeup`. In the first run, round 1 was
fine and **the USB session after every wake failed** (VBUS on, the A5KU hello answered, no attach for 150 s), with
and without a card.

What the measurements showed:

* gdb on `fusb_stop_control` 0x401D9884, `fusb_start_control` 0x401D9918 and `fusb_notify_vbus` 0x401D91A0 (uh7,
  no card): 59.4 s `stop_control` (off sequence starts); 63.4 s `start_control` + `notify_vbus`, still inside the
  off sequence; about 73 s suspend; wake; plug 8 s later: no `notify_vbus`, no `start_control`.
* The in-sequence `start_control` is the kernel's own: its caller `lr 0x401DB1D4` is `transition_to_idle+0x1B4`
  (fusb state machine, kernel symbol table), not a userland ioctl. It re-arms VBUS detection for the off state.
  This is stock behaviour, not an aborted stop.
* GIC state read through the gdb stub (HMP `xp` of the distributor reads 0 from the monitor and is not usable):
  after the wake ISENABLER7 = 0x80000300, so **IRQ 232/233 are enabled**. ICFGR14 (IRQs 232..239) = 0x000A0000
  at boot (232/233 edge) but **0 after the wake** (level). The IPRIORITYR bytes were 0xA0 at boot, 0 after the
  wake. ISENABLER1..6 differ too (fewer sources enabled after the wake; not analysed further).
* A write watchpoint on ICFGR14 from power-on: the only writer is `gic_set_type+0xC8` (0x4004A9A0), twice at
  kernel 0.9 s (request_irq of 232, then 233). Sony's `gic_cxd90014_suspend` / `gic_cxd90014_resume`
  (0x4004F1C0 / 0x4004F214, disassembly) save and restore **only ISENABLER0..7 and GICC_PMR**, then set
  GICD_CTLR = GICC_CTLR = 1. Nothing writes ICFGR, IPRIORITYR or ITARGETSR on the resume path.
* The VBUS glue raises a pulse on a cable change (`qemu_irq_pulse`, nothing to acknowledge). With the line
  configured level-sensitive, the pulse leaves nothing pending, so the plug after the wake was never seen.

Root cause: the HOT power-on reset the whole GIC (a full `qemu_system_reset_request`), so trigger types,
priorities and targets went back to their power-on values. The stock kernel cannot survive that: it never
programs them again. **Fix** (`hw/arm/sony_a5000.c`, `a5k_gic_keep` at the wake decision and `a5k_gic_restore` in
the HOT branch of `a5k_boot_reset`, which runs after the GIC's own reset). The distributor keeps trigger type,
priority and target of every interrupt through the warm off. Enables, pending, active and the control registers
come up reset, as the kernel's restore expects. [H: a retention domain on the real SoC. That is the only state that
fits a resume path which restores nothing but the enables.] The boot stub still writes the bootloader's
ITARGETSR/ICFGR, and the kept values (the same ones, plus the kernel's `gic_set_type` changes) are put back on top.

Why §14 (u6) passed: the cable there was plugged while the kernel was resuming. `fusb_otg_resume` samples the VBUS
state itself (it calls `fusb_otg_resume_initial_set` and then `fusb_notify_vbus`, disassembly) and does not need the interrupt.
A plug *after* the resume needs the edge interrupt. So the order of plug and resume decided it, not the 1.5 s hold
and not the off-sequence timing [inferred from the call graph and the two measurements; no binary bisect was
needed once the GIC state was read].

Result (ga2, det, no card, 1-min power save): 4 cycles of power save → wake → USB info 4 s later: **4/4 ok**
(attach in 5–7 s). Before the fix (ga1): cycle 1 ok (no `start_control` before the first off), cycles 2 and 3
failed. Power save after a USB session plus half-press returns 61–63 s after the last key (1-min setting; the
clean-NAND default is 5 min, §17 table).

Second symptom: a cable plugged after the wake, never enumerated, followed by a power-off. The board reached "off
data factor 8 … power-off request acknowledged" and the off sequence never finished (black screen, no shell). It
was reproduced without any un-enumerated cable (ga1 cycle 2, right after a successful USB session). It is a
scheduler race made likely by the parallel rounds, not a USB wait (§17.3).

### 17.2 Regression run before the §17.1/§17.3 fixes (`a5k_regress.sh -n 2 -s <blank card>`, det, PMCA_PY = venv with pycryptodome)

The following checks passed:
* shell at 9 s;
* panel lit;
* jiffies/real 1.001;
* MENU;
* power save 2/2 (suspend 15 s / 21 s, HOT resume).

Three checks failed:
* **usb** fails because the USB check runs after the two power-save cycles, so it hits §17.1.
* **sd card in/out** fails.
* **end: shell dead** fails (`=> RX interrupt masked`). The camera went into its next power save with the
  un-enumerated cable still plugged and never finished the off sequence, which is the second symptom of §17.1.

Without a power save before it, USB works (§17 table, 5 + 3 + 6 sessions). So the open item that blocks the
mixed session is §17.1. `shell_diag` no longer uses gawk-only `and()`: on mawk it printed "function and never
defined".

### 17.3 Off-sequence stall in CPU hot-unplug: an IPI seen before it was sent (fixed: `rr-irq-hold`)

* **State in the stall** (ga1 cycle 2, frame-pointer backtraces through HMP, `kbt.py`). CPU1 and CPU2 are in
  `platform_cpu_die` (already offline). CPU0 is in `stop_machine_cpu_stop`. CPU3 runs `take_cpu_down` →
  `cpu_notify(CPU_DYING)` → `migration_call` → `migrate_tasks` and loops forever: `select_fallback_rq` →
  `__migrate_task` returns 0, then it picks the same task again.
* **The task**: `sync_unplug/3`, the PREEMPT_RT hotplug helper thread of the dying CPU. Its saved context is
  `do_exit` → `do_notify_parent` → `__wake_up_parent` → `rt_spin_lock` → `rt_spin_lock_slowlock` →
  `_raw_spin_unlock` → `preempt_schedule`. It was **preempted while exiting**, with `migrate_disable` = 3
  (task +0xA8 = 0x40000003, bit 30 = the scheduler's affinity-pinned flag). `__migrate_task` tests the destination
  against `tsk_cpus_allowed()`, which is `cpumask_of(task_cpu)` while migrate_disable ≠ 0. So it can never move,
  and `migrate_tasks` never ends.
* **The window**: `_cpu_down` (0x4027C3C4) calls `kthread_stop(sync_unplug)` and then `__stop_machine` right away.
  `kthread_stop` returns at the thread's `exited` completion, before `exit_notify`. The stopper's wake-up IPI to
  the dying CPU must not arrive while the thread is still inside `exit_notify`'s migrate-disabled locks.
* **Why the emulator widens it**: in a parallel round (§4.3) every vCPU starts its slice at the round base. CPU0
  sends the IPI at its position P in the round. CPU3 runs after CPU0 in host order, but starts at the round base,
  so it saw the IPI at the very start of its slice: up to one quantum (100 µs) **before** it was sent. The exiting
  thread lost the rest of its time, and the race fired.
* **Fix** (`accel/tcg`, new property `rr-irq-hold`, opt-in; `run.sh` turns it on in det mode,
  `A5K_IRQHOLD=` leaves it out). An external interrupt (`CPU_INTERRUPT_HARD`/FIQ/virtual lines) raised by a running
  vCPU at a vCPU that is behind it in the round is held (`CPUState.irq_held`, `irq_held_pos`,
  `icount_handle_interrupt`). In its turn the target runs up to the sender's position (an idle target's clock jumps
  there, `icount_parallel_cpu_idle_to`), then the held bits are delivered and the rest of the slice runs
  (`rr_run_slice`). A lowered line drops its held bit (`cpu_reset_interrupt`). Whatever is still held at the end of
  the round is delivered then (`rr_irq_flush`). Device timers between slices are not affected.
* **Measurement** (shell CPU hotplug stress: offline cpu1..3, online cpu1..3, repeated; det, no card):
  without the hold, **hang within the first 5 rounds** (hp0: `sync_unplug/1`, same `migrate_tasks` loop); with
  the hold, **210 rounds = 630 unplugs, no hang** (hp1 150 rounds in 96 s, plus 60 rounds in 34 s). APO + USB
  cycles with both fixes: 4/4 (ga2). Boot time unchanged (shell 10.7–11.0 s), jiffies/real 1.001.
* Real camera: the same kernel has the same window, but there CPU3 finishes `exit_notify` (a few µs) while CPU0
  is still setting up stop_machine. Not confirmed on the device [?].

### 17.4 The `-gdb` boot that stopped at kernel 1.9 s

uh1 (one boot with `-gdb unix:…,server=on,wait=off`) stopped at kernel 1.9 s: jiffies frozen at 4294937491, log
ending at "stage 1". Reproduction: **12 det boots with the same gdb socket, no client attached: 12/12 reach the
shell** (8.7–11.3 s; gb1..gb12), plus every det boot of this pass (ga2, ih1, ip0/ip1, hp0/hp1, us3, mx3, regress).
Not reproduced. The most likely cause is the harness: a gdb client (`bpwatch.py`) attached during boot and left the
VM in the debug stop [?, not proven]. A det boot that hangs on its own was not seen.

### 17.5 Acceptance after the §17.1 and §17.3 fixes (inner `fid` 9d2b176, 0940d82, 3afcd23)

* **Mixed session** (`mix2.sh` mx3, det, blank card at boot through the create-database dialog, 1-min power save
  from the stock menu): **12/12 rounds**. Every round has USB info ok, shell ok and MENU ok. The card goes out and
  back in: rounds 1, 3, 5, 7, 9 and 11 get a fresh card through the dialog → Done → shooting, the other rounds the
  database card. Each round has a half-press. Rounds 4, 8 and 12 also do lever off (suspend after 5–9 s) and lever
  on (shell back). Power save came 56–63 s after the last key (39–42 s after a lever cycle). **0 oopses, 0 stalls,
  0 "virtual clock behind"**, and the shell is alive at the end.
* **`a5k_regress.sh -n 2 -s <blank card>`**: first set rg1..rg3: run 1 failed only "panel black (0.008 lit)", runs
  2 and 3 were fully green. The panel check took one sample 45 s after the shell. Five probe boots (pn1..pn3 with
  the hold, pn0a/pn0b without) show the same timeline either way: black up to about 45 samples, then 0.3–1.6 %
  lit boot screens for about 10 samples, then the shooting screen (4.7–6.3 %). The single sample sat on that
  edge. The check now polls for up to 60 s (harness fix, `tools/a5k_regress.sh`). Second set after the fix
  (rg4..rg6, consecutive): **3/3 fully green, 0 failed checks**. Each run: shell at 11–12 s, panel lit 5.4–6.3 %
  at 52–53 s, jiffies/real 0.999–1.000, MENU, power save 2/2 (suspend after 15–19 s, HOT resume), USB MTP info
  after the power saves, card in/out with the shell alive, end shell alive. Runtime 225–228 s.
* **USB stress** (us3, no card, `usbstress.sh` 4 rounds: info, install of the launcher APK, an install cut at
  2–9 s, info): **4/4 for every step**. The round-1 install failure of us2 (`'NoneType' object has no attribute
  'size'`) did not come back. The client (`pmca/usb/sony.py` `receive`) got a SONY_MSG_Common proxy message whose
  body was shorter than `CommonMsgHeader` (8 bytes). The scratch client now logs the raw message (`A5KDBG`) if it
  happens again. Open, 1 in 8 installs so far [?].
* **`-gdb` boot**: §17.4, 12/12.

Not confirmed against the real camera (the emulator's behaviour, kept for the record):
* After a USB session the camera opens playback ("no images" / "no memory card"), and a half-press returns to
  shooting.
* The USB replug hold of 1.5 s (`AU_REPLUG_MIN_NS`). The real USB service's tolerance for a fast reconnect is
  unknown.
* The GIC configuration retention through a warm off (§17.1): the hardware mechanism is inferred from the kernel's
  resume code.
* The `sync_unplug` window (§17.3) on real cores.
* The lens timing: P0.5 delay line, 750 kbaud reply start 50 µs after P5.4 (§16).
* The evsel counter clock (1 MHz in the model, the lens windows suggest 2 MHz; §17).

## 18. The early-boot hang: a livelock the camera's watchdog would have reset (2026-12-14, inner `eng` 8a4cf8c)

**Symptom.** About 1 det boot in 30–40 hung with the kernel log stopped near 1 s and the VM running at 100 % CPU
(previous pass: 2 in 80; this pass: 1 in 33 with the old binary).

**Where.** Caught with a boot loop that keeps the hung VM and reads every vCPU over the gdb stub (frame-pointer
backtraces, task structs). The hang is in **stage 1**, in the loader's final `reboot -f`
(`provision/loader.sh`): `sys_reboot` → `kernel_restart` → `disable_nonboot_cpus` → `_cpu_down(1)`. CPUs 0, 2
and 3 sit in `stop_machine_cpu_stop` with interrupts off. CPU 1 runs `take_cpu_down` → `migration_call`
(CPU_DYING) → `migrate_tasks`, and loops for ever. It picks the same task each time: `sync_unplug/1` (flags
0x90208044, PF_EXITING set, state 0). `select_fallback_rq` and `__migrate_task(1 → 0)` never move it. The task's
saved stack is `__schedule ← preempt_schedule ← __migrate_enable ← free_pid ← __change_pid ← detach_pid ←
release_task ← do_exit ← kthread`. The stopper preempted it while it was migrate-disabled inside `do_exit`.
`kthread_stop` returns at `mm_release`, before the thread has left CPU 1. This is the same PREEMPT_RT
`sync_unplug` window as §17.3 (there in suspend, here in the reboot path). It is a guest kernel race. The
emulator's interleaving makes it more likely, but it is not an emulator bug.

**Why it hung for ever.** On the camera this state cannot last. `__boottime_wdt_init` (4033BB90) arms the SoC
watchdog (`cxd4115` channel at 0xF2402000: CTRL 0x80000012 setup, CMP = 1001 × 500 = 500500 ticks = 0.5 s at
1 MHz, start 0x80001012). It also arms the per-CPU MPCore watchdogs and requests IRQ 254 "rstreq". The watchdog is
fed by `watchdog_tick` from CPU 0's timer tick. With CPU 0 stuck in stop_machine with interrupts off, nothing
feeds it, and the SoC resets after 0.5 s. The function arms all this only if `wdt.mode` is on the command line
(it is: `wdt.timeout=500 wdt.mode=1`) **and sysctl 0xF2915000 +0x30 bit 0 reads 1**. The model returned 0. The
emulated camera therefore ran without a watchdog. In the hang dump the WDT registers were all 0.

**Evidence that the camera has it armed.** The real camera's `/proc/interrupts` (private dump
`packages/data/re/device/interrupts.txt`) lists `254: rstreq`, and only `__boottime_wdt_init` requests that IRQ.
Nothing else in the kernel reads sysctl +0x30. [V by inference; the register itself was never dumped.]

**Fix (`hw/misc/cxd90014_sysctl.c`, `hw/timer/cxd4115_timer.c`).**
* sysctl +0x30 resets to 1 [V by inference, above].
* An expiry is reported with `warn_report("cxd4115-wdt: watchdog expired, SoC reset")`. The exception is a reset
  that is already pending. `cxd90014_reset` writes sysctl +0x44 = 0x11 and spins in `b .` until the main loop
  resets, and an expiry in that window is the same reset. (Without this, 3 of the first 3 boots printed a
  harmless expiry 0.2 ms after the stage-1 reset request.)
* Not modelled: the MPCore per-CPU watchdog mode (QEMU's `arm_mptimer` has no watchdog half). The SoC WDT
  alone covers the observed case, because CPU 0 is one of the stopped CPUs.

**Measured (binary 6bf6e9d3… and later).**
* Normal boot: `/proc/interrupts` shows `254: … GIC rstreq`; `xp 0xF2402000` = `0x80001012 0 0x0007a314 …`.
* Forced livelock: CPU 0 set to `b .` (0x4004E988) with I/F masked through the gdb stub at a running shell. The
  board log shows `watchdog expired, SoC reset`, then stage 1, stage 2, and the shell again (uptime 7 s = fresh
  boot).
* 60 det boots in a row (`b1/bootloop.sh`, plugin probes on `cxd90014_reset` and `cpu_down`): **60/60 reach the
  shell** (7–37 s). None of them hit the livelock, so the natural recovery was not seen in this sample. The
  forced test above shows the path.
* The hang is now bounded by a reset (about 0.5 s of guest time plus a stage-1 reboot) instead of hanging the
  VM. The underlying race is still in the guest kernel. A loader that ends with `echo b > /proc/sysrq-trigger`
  instead of `reboot -f` would skip the CPU unplug entirely (`provision/loader.sh`, not changed here).


## 19. Capture dead after a few power-save wakes: the face-detection pyramid unit, and the 7 s lens delay after a HOT wake (2026-12-15)

**Symptom.** With `a5k_regress.sh -n 3 -c` (three APO suspend / wake cycles, then check 7) the full press wrote its
files, but the camera never left the capture: the path selector (PA 0x83DC70E0, `RE_PLAYBACK_SWITCH.md` §8) stayed at
request 0x3015 (S2), state 0x3B, so PLAY and a second press were not taken. The guest log had about 1000 lines of
"Face Memory Alloc Error :%d" (string 0x43BF138D, logged by `4354770E` after 0x3C failed allocations in a row). The
correction in §11 (the 10 s power-save window) was right about its own case, but this is a second, real stall.

### 19.1 One 833 KB DMM unit lost per live-view session

* `/proc/udm/dmm_units`: each live-view session, the cold boot's first one included, keeps one more unit of type
  0x00030700 (0xCB700 bytes) for good. After about four sessions the pool has no room. Face allocations fail and
  the next still capture stalls in state 0x3B [V, traced handles: 0x481, 0x180C, 0xD07F in three sessions].
* Trace (a5ktrace probes on AllocNew `438954D8` / OK `43895506`, DmmFree `43895024`, free wrapper `43A96FB2`, frame
  cleanup `437DC86C`): for every face frame, task 101 allocates the unit into the frame object (+0x94), copies the
  object into a pooled job object and posts it. One of the Sequence_Face worker tasks (74, 75, 76, 115) releases the
  job about 1 ms later, which frees the unit. Only the first frame of each session was never released.
* Static (av-cam.bin):
  * EE stage `43546E40` (task 101) allocates (`435476F4`), copies (`437DC938`) and posts the job with functor
    **`437E02D8` "Sequence_Face"** to msgq 0x25 (dispatcher 0x43D8955C). Five tasks serve that queue: 0x49..0x4C
    and 0x73 (73, 74, 75, 76, 115).
  * `437E02D8` uses two globals as a one-in-flight lock (msgq id 0x43DD2C74, message 0x43DD2C88). If they are set
    it returns at once and the job (and its unit) is released. This is the 1 ms pattern above.
  * Otherwise it opens the RC resize unit and the **unit at 0xF3040000**. It arms that unit (`436ADF34`, callback
    `437E02C1`) and starts it (+0x110 bit 0), then **waits on the queue with no timeout** (`437E0656`).
  * Only the IRQ 73 handler `436ADFEC` sends that message. It reads +0x004 & 0xF and, with bit 1 set, calls the
    callback and writes the status back (W1C).
  * The model had no device at 0xF3040000 and no IRQ 73 source (`RE_AVCAM_IRQ_BOOT.md` lists the ISR). The first
    job therefore parked task 73 for good, holding the unit and the unit semaphore 0x20. The live-view stop steps
    release the RC / 0xF3040000 units only if `twai_sem(0x20, 0)` succeeds, so that release was skipped too.
* Not explained in detail: why the lock is free again at the next session (one leak per session, not one per boot).
  The fix makes the question moot.

**Fix (inner `eng`, `hw/misc/cxd90014_pyr.c`).** A model of the 0xF3040000 unit (the live-view image pyramid for
face detection; input AIF ch21, output ch22, both in the existing AIF group 0xF3041000):
* +0x004 status [3:0] W1C, +0x008 enable, +0x100 power, +0x110 bit 0 START [V, driver accessors `436AE068`..`436AE180`].
* A START completes after 1 ms [H]. START then reads 0, status bit 1 sets, and GIC 73 = status & enable.
* Every other register reads back as written. No image data is written: the planes keep what was in memory, so
  face detection finds nothing [H: real completion time and plane content].

### 19.2 Live view 7 s late after every HOT wake

* After a wake the mode sequencer (`0x43DC7104`) waited about 7 s at step 21 (live-view step array 0x43B709C6) for
  module id 0x0C (the lens): target 0x0C01, actual 0x0C00. Live view came back 7.5 s after the wake (cold boot: the
  lens is ready 2.3 s after BL init).
* Cause: the lens BL state (`0x43D707C8`, state 0xF0) waits for two sub-micro slot-B exchanges before it requests
  lens power (`436B79EC(1)`). The p0.12 strobes for slot B come from the board's sub-micro tick, which every reset
  (HOT included) re-armed **8 s** after power-on. That is a bring-up value for the cold boot.
* First attempt: start the tick 50 ms after a HOT power-on. Every wake then ended in a watchdog reset. A p0.12 edge
  reached av-cam's sub-micro link before it had re-initialised, and its assert (`439B193C`) oopsed task 99 (stack in
  `4369C691` / `4369C84D`; captured with a CPU dump at WDT expiry and a DDR `pmemsave` of the kernel log).
* Fix (`hw/arm/sony_a5000.c`): after a HOT power-on the tick waits for the CPU. It starts 1 ms after the CPU clocks
  its first slot-A frame (`a5k_submicro_xfer`), the point where the CPU side of the link is up again. Cold / SS
  power-on keeps the 8 s start. [H: that the real micro waits for the CPU's first frame. It is the event that makes
  both the early-strobe oops and the 7 s delay disappear.]
* Measured (3 cycles): selector 0x3003 to sequencer done in **0.8 s** after each wake (before: about 7 s). Lens
  power was requested at once, with no oops and no watchdog reset.

### 19.3 Measured (inner `eng` a1c673d, binary `f3a657b4…`, `A5K_DET=1`, `A5K_LENS=ekit`)

| Run | Result |
|---|---|
| Before (binary `a5c6cbcc…` = §19.2 only), `a5k_regress.sh -n 3 -c` | APO 3/3, USB, card in/out, capture pass; PLAY not taken 3×, selector request 0x3015 state 0x3B |
| 3 APO cycles, `dmm_units` after each wake | no 0x30700 unit held (before: one more per session); 0 "Face Memory Alloc Error"; 8912 pyramid completions |
| `a5k_regress.sh -n 3 -c -s <cc card>` | **0 failed checks**: APO 3/3 (16–24 s), USB, card in/out, capture 5 s, PLAY ch51 0x9D400000 100 % lit |
| Pinned `build-linux-acc/qemu-system-arm.a1c673d` (MD5 `2d614e6b5b59f5fa326985d1f21e8d06`), `a5k_regress.sh -n 3 -c -s <cc card>` | **0 failed checks** in 423 s: APO 3/3 (17–24 s), MTP reports ILCE-5000, card in/out, first new JPEG after 5 s, 5 JPEG and 5 ARW after the burst (3 of each at the start), PLAY ch51 `0x9D400000` 100 % lit, shell alive at the end. |
| Post-reboot repeat on the same pinned binary | The 461 s run passed APO 3/3, five-minute timeout restoration, SD insertion and removal, and capture from a fresh card. The first JPEG appeared in 5 s, the card settled at 2 JPEG and 2 ARW files, and PLAY buffer `0x9d400000` had a fully lit middle line. The shell answered at the end. This run counted one failure because PMCA could not import `axmlparserpy`. After installing PMCA's requirements, a separate pinned `-n 0` run reported ILCE-5000 over MTP and finished with zero failed checks. |
| Post-reboot integrated repeat on the same pinned binary with PMCA dependencies installed | **0 failed checks** in 425 s. APO 3/3 (19–23 s), five-minute timeout restoration, MTP reported ILCE-5000, and SD insertion/removal passed. Card-in and card-out frames had the same hash, while the HMP slot/block state confirmed both transitions and the shell remained reachable. The first JPEG appeared in 5 s, the fresh card settled at 2 JPEG and 2 ARW files, and playback buffer `0x9D400000` had a fully lit middle line. The shell answered at the end. |
| 10 APO cycles, card in at boot (`wk19`) | 10/10 suspend, 10–23 s each |
| 10 APO cycles, slot switch open at boot (`wk20`) | 10/10 suspend, 10–27 s, two cycles took 52 s |
| Pinned binary (MD5 `2d614e6b5b59f5fa326985d1f21e8d06`), 10 APO cycles with kit lens and lens traces | 10/10 hot resumes in one VM. Suspend plus shell recovery took 17–23 s per cycle. Guest uptime increased from 171 s at the first wake to 370 s at the tenth. No cycle reached the 60 s lens diagnostic. |
| Same pinned binary, `a5k_regress.sh -n 30 -c -k` with kit lens, lens traces and SD slot switch open at boot | 30/30 hot resumes in one VM by 994 s of harness wall time. Final guest uptime was 929 s. No cycle reached the 60 s lens diagnostic. |
| Same pinned binary, three cycles with HMP wake logging and verified SD attachment | **0 failed checks** in 468 s. Three hot resumes, verified five-minute timer restoration, MTP, SD removal and reinsertion, two JPEG/ARW pairs, and a live final shell. The replay buffer was `0x9D400000` with a fully lit middle line. Both new JPEGs decoded from the FAT image. |

The 30-wake run subsequently timed out during the MTP query and
failed the SD reinsert check. The capture preflight then found
the VM suspended again. The harness had sent the keys intended
to restore the five-minute power-save timeout without reading
the setting back. The post-wake failures need a repeat that
verifies Backup `0x01070030` before running those checks.
The same run recorded zero new JPEGs and stayed on the live-view
channel after three PLAY requests. An in-place harness edit during
execution also caused a parse error after those checks. The final
shell check has no result for this run.

A subsequent pinned 30-cycle run with a freshly formatted
4 GiB card passed the first eight hot resumes. On the ninth
wake request, the board entered HOT with DDR retained.
The board log then recorded a watchdog expiry and the firmware
restarted from stage 1. The guest uptime check caught the cold
boot, and the attempted timer restoration still read ten
seconds. The run also measured jiffies advancing at 1.315
times wall time before the wake loop. The next focused trace
records timer writes and expiry alongside the lens events to
locate the sequence preceding the watchdog reset. The original
run finished with five failed checks in 732 s. MTP, SD removal
and reinsertion, and capture of two JPEG/ARW pairs passed
after the reset. Playback never selected its buffer, and the
final shell check failed while the ten-second timeout was
still configured. Those results do not satisfy the post-wake
acceptance gate.

The timer-traced repeat measured jiffies at 1.000 times wall
time and completed 27 hot resumes. Wake 28 again entered HOT,
then the watchdog reset the board. Between the last watchdog
feed write and the first expiry, timer channel 0 matched 50
times with no acknowledge. Channels 2, 3 and 4 each matched
and were acknowledged 50 times. The lens trace logged no
events in that interval. The expiry callback ran about 66 μs
late. The trace points to CPU 0's timer interrupt or its
handler as the next boundary to inspect. It does not identify
why CPU 0 stopped acknowledging. Local diagnostic commit
`2fc7af3` adds vCPU register dumps to the branch that requests
a reset on watchdog expiry. The repeat with that build is queued.
The timer-traced run finished with three failed checks in
1,080 s: the cold restart, the still-short power-save timer,
and playback. MTP, SD removal/reinsertion, capture of two
JPEG/ARW pairs and the final shell check passed.

The later three-cycle run verified the ten-second setting before
the loop. The first two hot resumes passed at 18 s and 26 s.
The third attempt reached the shell deadline with HMP reporting
`paused (suspended)` and the UART RX interrupt masked. A further
wake attempt restored the shell, and Backup `0x01070030` then
confirmed a successful five-minute restore. The third cycle
retains its failure verdict. The first HMP wake response was
discarded by the runner, so this run cannot establish whether
the command reached the monitor or the guest returned to sleep.
MTP and SD insertion/removal passed after the verified restore.
Capture added no JPEG, the three PLAY attempts did not yield a
playback buffer, and the final shell check failed. The old
runner printed a playback pass after the last ch51 read returned
no address. It interpreted the missing address as zero in the
memory-dump calculation and sampled unrelated RAM. The runner
now requires ch51 to point into the playback range and checks
the length of the luma dump before scoring it.

**Open: an intermittent post-wake stall of the power-off.** One `-n 3 -c` run with this binary did not suspend after
the first wake (600 s). Its state: selector request 0x300E (power-off), sequencer target for module 0x0C (lens)
0x0C06, actual 0x0C07, and USB, capture and PLAY failed after it. The same symptom in a milder form: a 3-cycle trace
run had suspend times of 181 s (timeout), 114 s and 181 s, and two of the 20 `wk19`/`wk20` cycles took 52 s instead
of about 15 s. Not reproduced in the 20 traced cycles, so the cause is not known. Next step: run `wk20`-style cycles
with the lens traces (`a5k_lens_state`, `a5k_lens_block`) and on a cycle that does not suspend within 60 s dump BL
Info (PA 0x83D707C8) and the sequencer; compare with the power-off sequence of §14.1 (block 16, P2.10).
The regression harness now logs those physical RAM reads once when an APO cycle remains awake for
60 s. It keeps waiting for auto power-off and retains the normal suspend and wake criteria.

The order-preserving CCNR build with the option off reached the same
C06/C07 wait in one run and passed the next run. Two passing C06
cycles armed channel 10 with 30,000 counts and consumed event
`0xFF` before selecting lens state A. In the stalled snapshot the
channel was idle with compare `0x012C`, the value the native UART
transmit-tail path uses on that same channel. The shared timer wrapper
ignores setup and start return codes, including the busy return
`-3`. The next passive capture will correlate both native setup
callers, return values, timer writes and matches, and IRQ dispatch.
The snapshot leaves the first missing edge unresolved. See
`ccnr-300e-timer-plan/` and `ccnr-overlay-default-shutter-diagnostic/`.

**Likely cause (static analysis of a later C06/C02 specimen).** The
30,000-count arm was reached while the 300 us transmit tail still
owned channel 10, and the refusal was ignored. The refused call has
not been traced. See "Why the power-off stalls at BL 7/00 or 7/0E"
in [RE_LENS_EMOUNT.md](RE_LENS_EMOUNT.md).

**Resolved (2026-12-22, traced wake loops).** The refused call is now
traced. On `66ac86f` (50 us block 16 answer) a lever loop stalled on
its fifth power-off: the 30,000-count arm at `436B97CE` was followed
by both busy exits of the channel 10 wrapper (`439193F4`, `4391944E`)
with the BL callback `0x43A4A861`, and the samples matched the
specimen (BL 7/7/0/0, selector `0x300E`, `0x0C06`/`0x0C07`, channel
10 compare `0x012C` with START clear). A diagnostic build of the
pinned model with a 1 us answer stalled 3 times in 10 power-offs, each
with the busy exits. The pinned `567fceb` (549 ms answer, one-shot
end at the match) passed 65 of 65 traced power-offs, 63 after a HOT
wake, with no busy exit; the 95 % upper bound is 4.5 %. All 4 stalls
came after a wake, but nothing in the model carries over one, so the
wake is probably not a separate cause. Statically, the handshake
waits for the 0A and 16 replies (no timeout), P2.10 low and an idle
channel 10, and the HLE meets all four across a wake. Details in
[RE_INTERMITTENT_FAULTS.md](RE_INTERMITTENT_FAULTS.md) §5.

After the pinned 10-wake run, MTP identified the camera, SD insertion/removal passed, a new JPEG
appeared after 6 s, and playback ch51 at `0x9D400000` had a fully lit middle line. The card settled
at 7 JPEG and 7 ARW files. The added MOVIE probe showed red REC without an elapsed timer 16 s
after the first press. REC was still visible 12 s after the second press. The card contained
no MP4 or MTS before or after the probe, and the shell stayed alive. The clip probe returned 1
separately from the base regression, which reported zero failures.


The vCPU-probe build `2fc7af3` passed four hot resumes and
reset on the fifth. CPU 0 was at `0x401B2EF0` in
`ambauart_console_read`, in the loop waiting for the RX FIFO,
while CPUs 1–3 were in `cpu_v7_do_idle`. The retained kernel
log recorded a NULL write at `0x439B193E` at guest time
0.157733 s in `liro-kliro_99`. Its saved stack includes
`0x4369C691` and `0x4369C84D`, and its stack page matches
CPU 0 at watchdog expiry. The log records the exception
monitor entering before the reset. This run reproduced the
early sub-micro assert from §19.2 even with the first-slot-A
gate. The 500 ms guard after the first slot-A exchange in
candidate `2e2672f` passed 30 of 30 hot resumes, restored the
five-minute power-save timer, and passed MTP, SD removal and
reinsertion, JPEG/ARW capture, playback and the final shell check.
The original harness reported two failures: a missing boot panel
capture labelled as a black panel, and a jiffies ratio of 1.301
before the wake loop. A three-wake rerun with the current harness
read a lit boot panel (0.055), measured a jiffies ratio of
0.994075–1.006665 and passed the MENU frame check. The rerun
then passed all three HOT resumes, timeout restoration, MTP, SD,
JPEG/ARW capture, playback and the final shell check. It finished
with zero failed checks.

The combined Image Index, HDMI, HOT guard and AC model candidate
`ab6a319` completed `a5k_regress.sh -n 30 -c` with zero failed
checks and exit status 0. It passed the boot panel and MENU
frame checks, measured a jiffies ratio of 0.993912–1.006691,
and completed 30 HOT resumes. It restored the five-minute timer,
reported ILCE-5000 via MTP, handled SD removal and reinsertion,
recorded two JPEGs and two ARWs, replayed a lit image and
answered the final shell probe. SD insertion and removal had
identical sampled frames. The media state and shell checks
passed. The tested binary is
`build-linux-acc/qemu-system-arm.ab6a319` (MD5
`9683de7968befc214499b2f0b275e1ab`).

#### Boot readiness under concurrent regression load

A stock `893ee48` run used a clean NAND clone, the indexed
`rotate-stock.img` clone and deterministic SMP with no USB
host. The shell replied at 114 host seconds while all
640 × 480 boot and MENU samples remained black. At a later
monitor checkpoint, HMP reported a running VM with ch53
pointing to `0x8f758000` and zero panel video control and ch51
pointer (`0xf3440140`, `0xf3441220`). The scripted MENU
sequence left Backup `01070030` at five minutes. It reached
no APO or HOT wake.

The virtual SD switch and block insert/eject checks passed.
After the shot-counter wait expired at 682 host seconds,
the physical shutter path saved a new JPEG at 703 seconds.
The final offline check found two new complete JPEG/ARW
pairs and verified both FAT32 copies and all four seed files.
Both new JPEGs decoded at 5456 × 3064 and both ARWs unpacked
at 5504 × 3656. Scripts that start menu input as soon as the
shell responds can miss native readiness under load. A
concurrent edit interrupted the running harness at its final
check, so the terminal exit code cannot score the full suite.
Captures and monitor samples are under
`emulator-re-wake-untraced/` in local recovery.

#### Physical lever HOT followed by stock capture

A separate stock `8928368` guest used deterministic SMP, M,
the electronic kit lens, the clean NAND clone and the same
indexed FAT32 seed. The shutter ran only after a lit stock
shooting frame and a mounted SD inventory. The cold release
saved two pairs at `100MSDCF/_DSC6488` and `_DSC6489`.

The first two physical lever-off requests arrived as native
factor 7 and took 32 and 86 host seconds to reach suspend.
Both reported `sus_error=0` with DDR retained. Physical ON
entered the native HOT vector both times and guest uptime
advanced from 220 to 244 seconds and from 340 to 354 seconds.
The first wake's serial shell arrived before the next
inventory query could complete. After the inventory returned,
a physical full press saved `_DSC6490` and `_DSC6491` pairs.
The second wake's full press after the inventory produced no
additional files by guest uptime 549. A subsequent idle
off reported factor 8 and retained DDR. After that wake, an
inventory and nonzero ch51 surface alone still did not
establish a successful shutter release. The final retry
overlapped another native APO and has no independent shutter
verdict.

The late snapshot from the 86-second off needed care. It
captured zero lens BL and sequencer regions while HMP still
reported running, followed by real suspension. It cannot
identify the earlier C06/C07 timer contention or establish
that contention was absent. The observable gap is between
post-wake serial and scanout readiness and successful still
release. Evidence is in `emulator-re-wake-lever/`.

The final native factor-8 suspension and QEMU quit had the
same stock NAND hash. Offline audit verified all four seeded
media files and both FAT32 copies. The four new pairs
decoded at 5456 × 3064 (JPEG) and unpacked at 5504 × 3656
(ARW). The test leaves the cause of the missed post-wake
release open.

#### Stock readiness replay with an extended panel timeout

An immutable copy of the current harness ran stock `8928368`
(QEMU SHA-256 `d5c3b1c30a85…`) with deterministic SMP, M mode,
the electronic kit lens, the clean NAND clone and the same
indexed card. It requested one APO cycle and a 600-second
panel window (`-b 600`). The shell answered at +11 host
seconds. Screen dumps were unavailable at +87 and +111.
Two readable lit panel samples passed the gate at +171,
160 seconds after the shell. Both MENU transitions passed
at +207. The separate bracketed jiffies/real check failed
at +190 with a range of 1.352791–1.596510, against
the 0.80–1.02 acceptance band.

The harness verified the native ten-second APO setting before
waiting for suspend. Its late sample at +339 still showed
lens BL state `05`, with sequencer target `0000` and
actual `0c00` at module `0x0c`. The first factor-8 off
request was acknowledged, then the CXD4115 watchdog expired
before suspension. The board logged a SoC reset and ran the
cold stage-1 loader and stage-2 kernel again. A second
factor-8 request reached native suspend with `sus_error=0`
and retained DDR. HMP woke that guest through the HOT vector
`0x800523cc` at +460. The board log has no later watchdog
expiry or loader/kernel boot sequence.

At +465 the harness compared the post-HOT uptime against
the baseline read before the APO menu sequence. That
comparison spans the confirmed pre-suspend watchdog reboot.
It fails continuity of the original guest and leaves
continuity of the second guest across HOT unmeasured. The
remaining diagnostic is what made the watchdog expire
between the first power-off acknowledgment and native
suspend.

The native five-minute APO setting was restored. The
ordinary SD insert/eject checks and final shell probe
passed. The USB client and capture stages were omitted.
The harness finished with two failed checks in 524 host
seconds and quit QEMU through HMP. Local logs are under
`emulator-re-readiness-live/`.

#### Stock APO with watchdog and timer tracing

One focused repeat used the same stock `8928368` binary (QEMU
SHA-256 `d5c3b1c30a85…`), deterministic SMP, M mode, kit lens
and disposable copies of the clean NAND and indexed SD image.
Before changing APO through Setup, HMP enabled the existing
CXD4115 write and match traces. An MMIO read at `0xf2402000`
sampled WDT CTRL `0x80001012` and CMP `0x0007a314` (500500
ticks at 1 MHz, or 0.5005 virtual seconds).

The panel passed at +56 host seconds and both MENU transitions
passed at +83. The readiness sample put jiffies/real between
0.994121 and 1.006683. The verified ten-second setup led to a
single factor-8 suspend. The board kept DDR with `sus_error=0`,
then entered the HOT vector `0x800523cc` at +180. The shell
returned with uptime 169 seconds at +184, satisfying continuity
against the original guest. Setup restored the five-minute
timeout. The focused run finished with zero failed checks in
213 seconds. USB, card and capture checks were outside this run.

The stock board took 12.593 host seconds between acknowledging
the power-off request and lowering GPIO p0.10. The trace recorded
388 CPU0 timer matches, 388 acknowledgments and 388 watchdog
feed writes in that window. The longest host gap between feeds
was 7.060 seconds. Channels 2, 3 and 4 each matched once near
the start of that gap, then all traced timers were silent for
7.052 host seconds until the next channel 0 match, acknowledged
and followed by a feed. The watchdog did not expire. HOT
rearmed CTRL and CMP to their original values. The host interval
alone therefore cannot identify a missed deadline on the modeled
virtual clock. The earlier pre-suspend expiry did not recur,
and its cause remains unresolved. Local logs are under
`emulator-re-wdt-focus/`.

#### Repeated stock stills after a factor-7 watchdog recovery

The public emulator overlay at `d736ec2` was relinked with
the published QEMU 10.1 patch. The executable SHA-256 was
`ad400c915d804e85952ea61503115c18a59aefeefde97e79784dc1a95a733e77`.
The stock M fixture used deterministic SMP, the electronic
kit lens and a continuously inserted indexed FAT32 RAW+JPEG
card. It waited for two fresh shooting frames and mounted
media before each physical half/full press. No USB session
or card reinsert was used.

Cold capture saved two matching pairs. After the files had
settled and the card sync returned, the physical OFF yielded
native factor 7 and the sub-micro acknowledged the firmware's
power-off request. The watchdog expired before QEMU entered suspend.
The first run detected the reset 20 host seconds after the
OFF input and recorded another cold loader and kernel. No HOT
or subsequent shutter was attempted in the original epoch.

The same QEMU process kept the lever OFF through that reset.
The second cold epoch sent another native factor-7 request and
suspended with `sus_error=0` and DDR retained. The tail after
enabling timer tracing had 574 logged CPU0 timer matches and
574 corresponding watchdog feed writes, with no expiry. The
first failed ACK window had no timer trace and the later
successful feed sequence does not identify its missing edge.

Physical ON of the recovered epoch entered `0x800523cc` and
advanced retained guest jiffies by 16,350 before the first
capture. That HOT and two further factor-7 physical lever
resumes saved respectively two, two and three JPEG/ARW pairs.
The last two resumes continued the same boot ID and advanced
uptime from 335.26 to 377.61 seconds and 446.40 to 472.79
seconds. All four shutter phases sampled active-low S1 and
S2 in firmware GPIO reads, produced fresh rising CA S2REQ
from 0, and reached SA0 5456 × 3064 primary encodes. The
native final lever reached factor-7 suspension with DDR
retained and QEMU quit through the monitor. All nine saved
JPEG/ARW pairs decoded at 5456 × 3064 and 5504 × 3656
respectively. Both FAT32 copies and the eight seeded files
were preserved.

The regression capture gate now verifies Mode 2, a running
guest, the 516-row shooting plane and two fresh frames with
the remaining-shot count and exposure row. The earlier
white-pixel count alone admitted archived PLAY frames. A host
replay rejected PLAY, review, boot, missing and truncated
frames; the readiness timeout reached the final shell check
without sending a shutter or playback key. See
`goal-emure-hot-still-current/` in recovery for per-wake
inventory, board and GPIO/CA/SA traces, and the host gate replay.

#### Factor-7 suspend on a shared virtual clock

A follow-up stock M replay used the same current emulator
overlay and indexed RAW+JPEG fixture. Private instrumentation
distinguished the CPU0 timer at `0xF2403000` from the SoC
watchdog at `0xF2402000`. It logged the actual armed deadline
after watchdog writes, the slot-B power-off ACK and the p0.10
fall on `QEMU_CLOCK_VIRTUAL`. Both timer models kept their
existing behavior. The observer executable SHA-256 was
`59dcba7b3a64d86f7176339bd5e9cd1ef6cc082513bcf4d875d3cbe389b74fb7`.

The cold capture and both native HOT captures produced two
JPEG/ARW pairs each. The same guest boot ID continued after
both HOT resumes and uptime advanced from 191.34 to 291.07
seconds and 372.95 to 431.48 seconds, respectively. Each
phase observed Mode 2, a running 516-row panel with two fresh
stock shots/exposure frames and the mounted FuFsys volume.
The shipped `card_ready` function also accepted the recorded
monitor and screenshot inputs from all three phases. All six
JPEG/ARW pairs decoded at 5456 × 3064 and 5504 × 3656
respectively. The eight seeded files and both FAT32 copies
matched and the NAND hash was stable across final suspend
and monitor quit.

| Physical OFF | ACK to p0.10, virtual ms | CPU0 matches / active ACKs / WDT feeds | Largest interval between logged feeds, virtual ms | Final feed to p0.10, virtual ms |
| --- | ---: | ---: | ---: | ---: |
| After cold capture | 8527.526 | 853 / 853 / 853 | 10.402 | 4.669 |
| After first HOT capture | 5981.445 | 598 / 598 / 598 | 10.278 | 3.095 |
| After second HOT capture | 3110.271 | 311 / 311 / 311 | 10.239 | 5.214 |

The watchdog's native compare interval was 500.500 ms in
all three windows. CPU0 stopped its ordinary timer 0.209,
0.209 and 0.105 virtual ms before the corresponding p0.10
fall. For the last two OFF requests the passive guest trace
also observed the native mode `0x0D20` commit at `4369D880`,
the LIRO callback at `4358C548` and kernel suspend entry,
UDIF prepare, non-boot CPU disable, platform entry and the
IRAM instruction at `0xC00200C8`. Plugin output was enabled
after the first OFF. All three factor-7 shutdowns retained
DDR with `sus_error=0` and reached native suspension.

The prior watchdog failure was outside this instrumented
replay. Its first missing native checkpoint remains unknown.
The closer evidence indicates where to compare a future
expiry on the virtual clock. See `goal-emure-factor7-focus/`
in recovery, including `analysis-final.log`, the native
checkpoint trace and per-wake capture checkpoints.

## 20. Live-view OPD results and exposure limits (2026-12-15)

Built inner WIP `6a37955` in a separate checkout. Each run cold-booted a fresh copy of the same clean
NAND in P mode with the kit lens, deterministic SMP, no card, and the stock shooting display. The
clean NAND selects MF. Read shutter and aperture from the settled stock OSD.

| `cxd90014-opd.lv-luma` | Lens properties | Stock OSD |
|---|---|---|
| 0 (live-view result disabled) | defaults | 30 s, F1.0 |
| 512 | defaults | 1/4000 s, F1.0 |
| 16 | defaults | 1/4000 s, F1.0 |
| 16 | `aperture=350`, `focal-length=16` | 1/4000 s, F1.0; same settled frame as the default-lens run |

Enabling the experimental result changes P-mode shutter selection from the long limit to the short
limit. The property enables the entire result, including the `0x1000` kind at `+0xF48`, so these runs
do not isolate the effect of the luma at `+0x600`. Both nonzero settings hit the same limit. The stock
OSD still reports F1.0 with the experimental lens blocks enabled. AF drive was outside these runs.

Two more cold runs separated result publication from luma. With a full result enabled and every
`+0x600` luma word zero, a half-press displayed **1/4000 s, F1.0**. A full result with every luma word
set to one produced a byte-identical half-press screenshot. The short-limit result therefore also
occurs with zero luma. `439ABEF8` copies 0x18C bytes from `+0x600`; `439AC034` separately computes the
two per-zone ratios from the records at `+0x78C`. The luma copy at `439ABF2C–439ABF3A` is
conditional: the selector must be 1 and both output pointers must be present. The ratio calculation
runs first. A zone with denominator zero writes `0xFFFF` for both ratio outputs
(`439AC0A0–439AC0B6`); nonzero denominators produce rounded and clamped ratios.

The marker-only trial kept the stock P-mode half-press at **30 s, F1.0**. An HMP dump of the full
`0xF4A`-byte live-view result at the address read from OPD `+0x109C` contained only one nonzero
byte, `0x10` at offset `0xF49`, encoding kind `0x1000`. The short-limit result therefore requires
some of the populated grid fields in this setup.

Two cold-boot follow-ups used a separate WIP binary to publish the exposure
cells and color-ratio records independently. The memory checks verified that
only the selected data region was populated in each run. The cells-only run
showed **1/4000 s, F1.0** both before and during half-press. The ratios-only
run showed **30 s, F1.0** in both frames. Exposure cells are sufficient to
trigger the short limit with zero luma in this setup. The cell fields and
values needed for a resolved exposure, and the aperture reporting issue,
remain open.

Two further cold runs split the exposure cells. One populated only the 99
count and sum records at `+0x000` and displayed **1/4000 s, F1.0** during
half-press. The other populated only the 99 means at `+0x538` and displayed
**30 s, F1.0**. Both `0xF4A`-byte OPD dumps verified the selected region. The
count and sum records alone can drive the shutter to its short limit in this
setup. The mean-array-only half-press screenshot was byte-identical to the
ratios-only screenshot.

Five more cold boots varied the two sums in each grid record while
leaving the count calculation unchanged. The HMP result checks verified
all 99 records in every run. Each sum was the record's count times the
specified value. The separate mean, luma and color-ratio regions were
zero.

| First sum/count | Second sum/count | Numeric exposure visible in a sampled frame |
|---:|---:|---|
| 0 | 0 | Shutter and aperture fields blank |
| 1 | 1 | 25 s, F1.0 |
| 16 | 16 | 1/4000 s, F1.0 |
| 512 | 0 | 30 s, F1.0 during half-press |
| 0 | 512 | 1/4000 s, F1.0 before and during half-press |

The asymmetric pair shows that raising the second sum can drive the
short limit with the first sum held at zero. Raising the first sum
alone left the half-press at the long limit. Numeric fields were
intermittently absent across the sampled frames, so the 0/0 sample
cannot establish a shutter value. The intermediate 25 s reading
changes both inputs and does not yet establish the second sum's
response between the limits. The first follow-up held the first
sum/count at zero and set the second to 1. The settled P-mode frame
again showed 25 s, F1.0. All 99 result records matched the inputs.
Together with the 0/512 run, this demonstrates two shutter readings
with only the second sum varied. A second-sum/count value of 4 showed
6 s, F1.0 before half-press. At 16, the shutter bar reached its fast
end, but the numeric shutter and aperture fields were blank in all
three samples. All three additional runs passed the 99-record checks.


### 20.1 AF-S half-press trace

> **Correction (2026-12-19, [focus/0003](<../focus/0003. af-search-start-and-evaluation-inputs.md>) section 10).** Byte
> `0x43D78A03` is an AF-done latch. The `MarioAfcState*` methods belong to AF-C, and block `0x22` is the AF-C path. Neither
> is a checkpoint for AF-S. Declaring only block `0x1D` is not enough. Section 20.13 has the working AF-S model.

In the separate kit-lens build with the experimental aperture and focal-length properties enabled,
the stock Focus Mode menu changed MF to AF-S and Backup `0x010700AF` read `02`. A 5 s half-press
reached `4375B4D0` and `43A5BB06` on both edges (`0x8301`/1, then `0x8302`/0).
The latter probe was originally labelled AFAEStart. Its normal branch writes the requested state
to the controller at offset `+0x124`, and the two diagnostic strings on that branch identify
AE trigger on/off. Those hits therefore do not establish that the AF search started.

Type-1 lens traffic continued during the half-press. The run recorded no hit on the probed
focus-drive send or peak-search functions and no block `0x1D` drive event in the lens model.
Across the captured trace, all 6,563 Info2 frames beginning with block `0x04` were 22 bytes
long. A frame with a five-byte drive block appended needs at least 27 bytes in the experimental
lens parser. The 6,563 Info1 frames began with block `0x03` and were 29 bytes long. The
missing drive was therefore already absent from the captured body-to-lens wire frames.
The next trace should capture the received camera-engine message words and the AF-specific
path alongside the confirmed AE trigger.

The follow-up measured Backup `0x010700AF = 02` before a 5 s half-press.
It recorded request `0x0102` at press and `0x0103` at release, correcting the
earlier AF-start label on the latter. The 6,599 Info2 frames were all 22 bytes
long, with zero drive events and zero hits on the probed peak search and drive
send routines. The next branch to trace is the press-side `0x0102` handler at
`0x4375B5A8`.

The follow-up verified AF-S again before the half-press. Request
`0x0102` reached `0x4375B5A8` with request word `+0x0C = 1`.
The controller query returned 1, and the request entered the
general path at `0x4375B5DA`. Its transition helper called the
`0x3012` synchronous request path and returned 0. The wrapper
returns 0 after passing the request to the selector, so the
return alone gives no AF completion evidence. All 6,588 Info2
frames were 22 bytes and the focus-drive and peak-search probes
recorded zero hits.

Disassembly separates the synchronous request gate from completion.
`0x4375C920` first calls `0x437D8538`, which checks whether the
current state and requested ID appear as a pair in a 16-byte-entry
table (`0x43A70F4A`). A miss returns `-1`. On a match, the wrapper
stores the requested ID at context `+4`, calls `0x437D8560` and
`0x43A5B62E`, then returns 0. The selector has a pending-state
branch that posts `0xF002` and a separate branch that records a
new pending state. The observed 0 establishes that the request
passed the table gate. The selector branch taken at runtime and
its subsequent effect on lens drive remain open.

The next AF-S run checked all 99 OPD records while holding the first
and second sum/count values at 1 and 4. During the half-press the
trace recorded accepted requests `0x3012`, `0x3015` and `0x3026`.
For all three, the selector at `0x437D8560` and notifier at
`0x43A5B62E` ran. The Info1 consumer's field-0 copy also received
the experimental word `0x139D139D`, confirming that the model's
bytes reached firmware. All 6,607 Info2 wire frames still had
length 22. No focus-drive or peak-search hit was recorded, so the
populated grid and the accepted sequence did not produce AF drive.

The selector's pending flag resolves to `0x43E717EC`.
With that flag clear, `0x437D8560` compares the request
with the pending ID at `0x43DC7100` and checks the
transition table at `0x43DC70E8` against the current
state word at `0x43DC70FC`. On acceptance it writes the
pending ID and sets the flag at `0x437D85B8..0x437D85BA`.
With the flag already set, it instead asks the dispatcher
to post `0xF002`. The consumer at `0x437D85D8` checks
the same flag and resolves a transition through
`0x43A70F76`. Separately, the notifier `0x43A5B62E`
queues a four-byte request value as message type 3 via
`0x4375BB38`. A notifier entry hit alone establishes
neither successful enqueue nor consumption of the
pending transition. The next trace can distinguish the
pending-ID store, the enqueue result and the consumer.

A follow-up used the same experimental firmware model,
read AF-S (`0x010700AF = 02`), and verified all 99 OPD
records before a five-second half-press. For requests
`0x3012`, `0x3015`, and `0x3026`, the selector
stored the pending ID, the four-byte type-3 enqueue
returned zero, and the consumer's transition lookup
returned 1. The state writes were `0x02 → 0x11
→ 0x3B → 0x02`. The flag and pending ID were zero
before and after the half-press. This confirms that
the accepted requests advanced and completed the
observed state sequence. There was still no focus-drive
or peak-search hit, and all 7,616 captured Info2 frames
had length 22. The remaining issue is downstream of
the observed queue and transition handling.

#### AF request routing and focus-module checkpoints

The stock message-name table identifies `0x0102` as
`REQ_AF_START` and `0x0103` as `REQ_AF_STOP`
(`av-cam:0x43EAF4B4` and `0x43EAF4C0`).
The observed `0x3012` path uses table row `0x43EC6650`
from state 2. Its resolver `0x437D9900` may return
intermediate states `0x0F` and `0x29` before `0x11`.
The existing cold AF-S flash comparison also traced the
resolver. With the head up, both tests returned zero and
the resolver returned `0x43B71B78`, a one-step path to
`0x11`. This identifies the direct branch for that control.

The direct state pair `2 → 0x11` uses sequencer array
`0x43B70688`, which requests focus-module word `0x0211`.
The optional intermediates request `0x022A`. The focus
dispatcher has separate branches for those requests.
The `0x0211` arm at `0x43705C84` calls `0x4370531C`.
Its return and the following byte test at `0x43705C8E`
gate the local state update in that dispatcher arm.
Sequencer advancement alone does not establish entry
into a lens scan. The separate message `0x0202` has a
scan-eligibility branch at `0x4375B96E`. That branch
does not belong to the observed `0x0102` dispatcher arm.

Useful read-only checkpoints are the path pointer at
`0x43A70F94`, the copied focus-module request at
`0x4376D32E`, and the focus-module gate return at
`0x43705C88`. The stock RTTI vtables identify separate
scan and search handlers. Candidate probes in those
vtables are `0x4374C238` and `0x4374C5F0` for
`MarioAfcStateScan`, and `0x4374C300` and
`0x4374C4F4` for `MarioAfcStateSearch`. In the scan
handler, the arm through `0x4374C26A` calls
`0x4371B8A0` to record a position value before the
wire-command layer.

A bounded trace on a separate cold clone of the slot-B
model verified Backup `0x010700AF = 02` and sampled
three stock half presses. The direct `0x3012 → 0x11`
route and the `0x0211` focus dispatcher both ran. Task
80 took the early-return branch at `0x43705382` after
reading the nonzero byte at `0x43D7896C + 0x97`. The
gate returned 1. The sampled scan/search vtable methods
and position queue had no hits. All 1,896 captured Info2
frames were 22 bytes long. No focus-drive event appeared.

The preceding focus-module branch explains how the byte
was set. Task 80 saw return zero at `0x437139A2`, then
took the zero arm of the byte test at `0x437139D8`
(`0x43D780D0 + 0x1D0`). That arm selects code
`0x22` at `0x43713A48` and writes 1 to the
`+0x97` byte at `0x43713A78`. The alternate
arm at `0x437139DC` calls the search-controller
routines. The post-test RAM sample still held 0 and 1
respectively at these two byte addresses. The earlier
producer of the scan input at `0x43707EE6` combines
several predicates. Which input kept it zero remains
open.

This control used the slot-B binary without the OPD
trial properties. A separate run with the old OPD
candidate had read Backup but had not initialized the
shooting view when stopped, so this comparison has no
matching OPD-candidate trace. The control log was
455,182 bytes. See `af-s-first-event/` under emulator
recovery.

#### First scan eligibility rejection

A cold AF-S control with the same slot-B model traced the
producer of focus-context byte `+0x1D0` during a five-second
half press. This time the trace followed the intermediate
value in the actual task-80 path. At `0x43707B88`, the
firmware incremented the initialized zero candidate to 1.
The intervening `0x43708E18` check returned zero and left
the candidate set. The lens classification at `0x436BB3E0`
then returned zero. The branch at `0x43707C42) took
`0x43707CFA`, which copies that return to the candidate.
The later sampled override was clear, and the first
post-store read at `0x43707EEA` reported `+0x1D0 = 0`
with no value change logged. The scan handler then took
the same zero path as the prior control.

The classifier returned mount type 1 and followed a
non-null record pointer. In that arm it returns
`lens_record[0x4E] & 0x0F`. The live pointer was
`0x43CC5C30` and the byte at `0x43CC5C7E`
was zero. The trace confirms that classification resets
the candidate before scan evaluation and lens-drive
generation. It did not sample the preceding conditional
clear at `0x43707C38`. A separate static path copies field
`0x40` from Info2 into the periodic ring at `+0x2F`.
`0x436BFEA6` can then copy bit 3 from that ring byte to
`+0x4E` of the common record at `0x43D722EC`. Both
bytes sampled zero. The trace has not established that
this common record supplies the classifier's distinct
live record at `0x43CC5C30`.

Backup `0x010700AF` read `02`. The control used no card
or state overrides and shut down after a 131,880-byte
trace. See `af-eligibility/` under emulator recovery.

#### Startup source of the live lens classification byte

A cold replay watched stores overlapping the classifier's
pointer and byte, and the distinct common-record byte.
`0x436CC676` published the live pointer
`0x43CC5C30` at `0x43D70698`. The classifier sampled
`0x14` in early startup. The store at `0x4394AB00`
then wrote a zero word at `0x43CC5C7C`, covering the
classification byte at `0x43CC5C7E`. At the stock AF-S
half press, task 80 read zero from the same live record.
The common-record writer `0x436BFEA6` separately wrote
zero to `0x43D7233A`.

The startup substate 17 handler obtains block `0x08`,
loads the live pointer and adds `0x44` at
`0x436B9362`. The copy wrapper `0x43A4A8D0`
looks up the block length and copies to that destination.
The watched store is the unaligned-source copy's ARM
multiword instruction. The live record began with block
ID `08` at `+0x44` and had zero at `+0x4E`.
The input is therefore block `0x08` offset `0x0A`
with the ID byte included, or data offset `0x09`.
Periodic Info2 field `0x40` feeds the separate common
record. The correct startup value for a real kit lens
has yet to be verified.

The read-only trace used a cloned NAND and confirmed
Backup `0x010700AF = 02`. See
`af-live-record/` under emulator recovery.

#### Matched startup-class diagnostic

Two stock cold clones used the same `cf0594a` kit-lens diagnostic
build, NAND seed, bars input, 16 mm aperture/focal profile and
advertised block `0x1D` capability. Both switched from MF to AF-S
with the physical Focus Mode picker and read back P (`01070009=01`)
and AF-S (`010700AF=02`) before one five-second half press. The
selected AF-S screen and the return-to-shooting screen matched
byte for byte. An optional lens property varied only startup
block `0x08` byte `+0x0A` from 0 to 1. The source for value 1
is a checksum-verified public startup capture of an unidentified
lens, so its value on a real SELP1650 remains unverified.

Both arms received native AF start `0x0102`. The live class byte
at `0x43CC5C7E` matched the supplied value. With class 0, task 80
kept eligibility at `+0x1D0 = 0` and the skip latch at `+0x97 = 1`.
With class 1, the post-store read saw `+0x1D0 = 1`, the alternate
arm at `0x437139DC` ran, and `0x43705C88` reported two initial
focus-dispatch gate returns of zero. The final latch was zero.
Neither arm reached the sampled scan/search vtable methods or
the `0x1D` formatter. All 367 control and 368 reference Info2
frames were checksum-valid, 22 bytes long and carried no drive.
The next boundary is the controller-state test after the
singleton lookup at `0x437139DC`. The helper at `0x43A58B8E`
allows further work only when the controller's first word is
2, and the reset path through `0x43A58BA0` also tests its
`+4` byte. The live values and branch outcomes remain unmeasured.
See `af-native-motor-frontier/` under emulator recovery for the
paired traces, build inputs and wire audit.

The subsequent class-1 replay repeated the physical AF-S selection
and recorded the controller at `0x43D774D4`. Both its state word
and enable byte were zero at the sampled lookup. The state-2
predicate returned zero on all 20 sampled calls, and the promotion
entry at `0x4374CB0A` read enable byte zero on all 20 sampled
calls. The arm writer and state-2 store had no hits in this window.
All 323 checksummed Info2 frames were the ordinary 22 bytes.

The arm path starts at `0x4375B5FE` in the native `0x0102` handler
and passes the request word at message `+0x0C` to `0x437038A4`,
whose accepted value is 1. The later `0x4374CAD0` writer also
checks the mounted-lens descriptor and scan eligibility. Its
first helper compares a constant 2. The second checks descriptor
value 4, which the class-1 **power** initialization can publish
from block `0x07`. This is separate from the diagnostic startup
AF class in block `0x08`. The native arm call and its request
argument need a separate trace to distinguish an early skipped
call from an unmet descriptor or eligibility check.

The controller-origin replay confirmed the early rejection. On cold
boot `0x436B486C` wrote descriptor 0, then wrote 4 from the block-07
power-class path. At the physical S1 request, `0x4375B5FE` passed
argument 1 to `0x437038A4`. The first gate at `0x437038B4`
compared value 1 and returned before the global mode, descriptor
and eligibility checks. The live GOT slot `0x43EDDB50` pointed
to `0x43E3AAFE`, whose byte `+0x6E` read 1 at boot and during S1.
In the same replay the alternate branch repeatedly entered the
reset helper at `0x43A58B58`. No drive formatter ran, and all 367
checksummed Info2 frames were 22 bytes long.

A physical-address watch then caught the initial zero and the
write of 1. CPU 0 wrote zero to PA `0x83E3AB6C` via VA
`0x04987B6C` at `__copy_to_user+0x60` (`0x4017A8E0`). CPU 3
wrote 1 to the same physical byte via its eventual VA
`0x43E3AB6C` at `memcpy+0x244` (`0x4017C464`). Both were
four-byte stores. The second writer runs outside the av-cam text
range used by the initial probe.

A targeted repeat captured the source cursor at the same
`memcpy` instruction. The two-byte-unaligned copy loop maps the
published flag to source VA `0x42EEBCF2` (PA `0x82EEBCF2`).
This is byte `+0x6E` of the 256-byte Backup property
`0x0003005F`. The complete live source payload matched the
archived stock Backup property byte for byte. The live destination
retained the flag value 1. The copy loop uses LR as a data
register, so its observed LR does not identify the caller.
The promotion routine carries Sony's source filename
`StillContrastAF/lc_PreReadAF.cpp`, which identifies this
controller as the pre-read AF path. In the sampled firmware,
value 1 rejects pre-read AF arm at `0x437038B4`. The mounted
lens descriptor, eligibility and other native checks also
gate that arm. Both archived `Backup.bin` and `Backup.bak`
contain the same payload with value 1. This does not establish
that enabling pre-read AF is required for ordinary AF-S or
that the user's Pre-AF menu setting writes this field.

#### Contrast scan lens-position command

The native `0x0211` focus request and eligibility check provide
the upstream checkpoints for a separate contrast scan replay.
After the eligibility arm, `0x43713A28` tests the context's
`+0x1CC` control word. The zero arm calls `0x4374B1B0`, then
both arms proceed to the focus status update at `0x43713A2E`.
In the stock P/AF-S half-press replay, the word read zero before
the AF start and 1 during the hold. Calls through the zero arm
were observed before and after the hold. The shared
`0x0211`/`0x024B` dispatcher gate returned zero twice during
the hold. No sampled Scan or Search vtable entry ran.

The `MarioAfcStateScan` handler at `0x4374C238` calls the
position-request branch at `0x4374C26A` when its argument's
`+8` word is zero. The call to `0x4371B8A0` records the
position and tail-calls `0x436BC158` via `0x43AE21FE`.
That routine packs a **block `0x22`** ID followed by a
little-endian two-byte position. This path uses a different
queue from `0x1D`. `0x436BC120` stores the request pointer and
the periodic worker selects it at `0x436BC86A` for a three-byte
copy to `0x43E6366A`. The existing lens model knows the block
length and its type-1 sync handler has no `0x22` motion logic.
The bounded `ordinary-af-followup.fn` replay reached the shared
periodic queue with block IDs `0x2F`, `0x1F`, `0x2F` and
`0x1C`. The `0x22` formatter and staging probes had no hits.
All 367 Info1 frames were 29 bytes and all 367 Info2 frames were
22 bytes with valid checksums and no appended command data.

The next stock S1 replay captured the exact active focus payload
`0x0211` at `0x43714356`. Its first `0x437145A2` check
returned zero, and `0x43740000` read zero and entered the initial
position branch. The helper at `0x4374AC22` read validity byte
`0x43D7DCAE = 0` and returned zero at `0x437400C2`, skipping
that position request. The routine continued through its separate
`0x2F` lens request. No `0x22` or `0x1D` command was observed.

Static analysis shows `0x4374B1B0` clears that validity byte
at `0x4374B220` and can set it in later candidate-selection
branches. The same routine reads offsets `+0x6C` and
`+0x7B` of stock Backup property `0x0003005F`. Both values
were zero in the measured live profile. A follow-up stock replay
captured both zero loads and the exit through `0x4374B2B8`
to `0x4374BB76`, before candidate assembly. The preceding
threshold, focus-mode and lens calibration checks passed on
the sampled calls. The last such exit was about 189 ms after
AF start, and the zero validity read at the position gate
followed about 3 ms later. This identifies the stock early exit
of the initial-target solver. The normal focus fallback after
that exit remains open.

### 20.2 Live aperture field consumption

The earlier AF lens WIP was cherry-picked onto the Auto Review
candidate in isolated branch `eng-af-lens-trace` at `e51a286`.
Two cold P-mode boots used the kit lens without an SD card.
The first command supplied properties under the wrong class name
(`cxd90014-lens`). QEMU warned and left the fields at their
defaults. Its 80 sampled field-0 copies were all zero. The corrected
run used `a5k-lens.aperture=350` and `a5k-lens.focal-length=16`.
The parser returned eight field-0 bytes and `0x436CF38E`
copied `9D 13 9D 13 00 28 00 00` into the live ring on
all 80 sampled calls.

The configured run reached both lens-record writes at
`0x436CEAB0` and `0x436CEABA`. Each wrote `0x139D`
to offsets `+0x38` and `+0x3A`, respectively, on all 80
sampled calls. This is the test code for f/3.5 under the
formula used by the WIP. The configured half-press display
still read **30 s, F1.0**. Changing lens wire bytes alone
does not update the shooting display in this setup. The
field consumer at `0x436CF33C` is called by
`0x436F54A6`. Its output record is then copied as
`0x45A` bytes by `0x436C7570`. A follow-up trace read
the source bytes at the copy call (`0x436C757C`) and
confirmed the result in its destination at `0x43E354B8`.
The configured record held `0x15F0` at `+0x30`, zeros
at `+0x34/+0x36`, and `0x139D` at `+0x38/+0x3A`.
The half-press screen in this repeat showed F1.0.

The field-`0x0E` parser copies the model's constant
`0x11` to the ring at `0x43E64A15` through `0x436CF5C6`.
The builder at `0x436CE9EA` reads one ring entry and
calculates `0x1A00 - 4*256 - (1*256)/16 = 0x15F0`
before storing `+0x30`. The class gate at `0x436CE27C`
returned 1 (class 4, readiness value 5). In that branch
`+0x34` comes from the capability word at
`0x43E647A0`, and `+0x36` adds the word at `0x43E64789`
with conditional rounding. Both input words read zero.
This identifies populated periodic fields and empty
capability fields at the final record copy. Their effect
on the shooting display remains open. Artifacts:
`packages/emulator/state/recovery/lens-aperture-consumer/` and
`packages/emulator/state/recovery/lens-aperture-configured/`,
with the copy trace and memory reads in
`packages/emulator/state/recovery/lens-aperture-engine-record/`.

### 20.3 Readers of the copied lens record

A passive load trace on the configured f/3.5 P-mode boot
observed 17 distinct instruction/address pairs reading the
aperture region of the shared record. The firmware loads
`+0x30/+0x34/+0x36` at `0x4377F6AC/BA/C0` and copies
them to offsets `+0x546/+0x54A/+0x54C` of an engine
object. It copies `+0x38` to that object's `+0x572`
at `0x4377F738` and to another record's `+0x164`
at `0x436C08A0`. The first object packs `+0x572`
into the low halfword of the value passed to the
`0x0303` notification at `0x4377F9E2`.

The trace also recorded readers at
`0x436C6DCE` and `0x43810A0A`. The latter compares
the reported `+0x38` value with `[r8 + 0x17E]` and
uses the `+0x3C` status byte. A match or a status of
at most 1 advances the job at `0x43810A18`. The
observed readers establish that the periodic value
reaches the engine's aperture checks. The comparison
does not identify the writer of the displayed F-number.
Artifacts: `packages/emulator/state/recovery/lens-aperture-readers/`.

The f/5.6 P-mode repeat changed the periodic word to
`0x14F9`. The trace followed that value from the shared
record to `0x43D99246` and `0x43D72450`. It was read
back at `0x4377F9C0` and `0x436C09F2`; the firmware
called the `0x0303` notification with payload
`0x000514F9`. The calculated word stayed `0x15F0` at
`0x43D9921A`, and the capability words stayed zero.
The f/3.5 half-press and f/5.6 idle screenshots showed
30 s and F1.0. The f/5.6 half-press sample did not show
the exposure row. At `0x4372A3A8` all 30 sampled calls
tested zero and took the early return. The read at
`0x43E3AB01` also returned zero. The entry probe at
`0x4372A38C` counts entry into a focus routine (see
§20.4). Artifacts:
`packages/emulator/state/recovery/lens-aperture-relay/`.

An A-mode cold repeat kept the f/5.6 lens response.
The idle frame and all seven one-second samples around
the 6.5-second half-press showed F1.0. The aperture job
compared `0x14F9` against `0x0000`, read status zero,
and advanced at `0x43810A18`. The exposure-copy function
at `0x437737D4` ran. Thirty sampled calls to the focus
routine tested a zero gate, and there were no observed
hits at its body entry or at the module-C handlers
`0x43A89734`, `0x43A89824`, and `0x43A898A6`. The
gate byte was still zero in both monitor snapshots.
This places the current A-mode failure beyond the
reported lens value and the aperture job's comparison.
Artifacts: `packages/emulator/state/recovery/lens-aperture-a-mode/`.

### 20.4 Focus calibration gate control

Thumb disassembly of `0x4372A38C` resolves its debug
strings to `calibration_fc_pos`, `agus_debug_dmaf_fc_pos_set`,
and `fc_depth >> 1:%d, afspd_unit:%d, fno:%d`.
The last logger loads the F-number argument from
`[r3 + 0x6A]` at `0x4372A77E`. This function consumes
the F-number in focus calibration. Older traces labelled
the address as an AE float helper based on that string.

A diagnostic A-mode boot with the f/5.6 model changed
the focus gate at `0x43E3AB01` from zero to one in the
disposable VM, after the stock screen appeared. The
probe observed 30 body entries at `0x4372A3AC`. The
module-C handlers and `0x4385EC74` had zero sampled
entries. The 64×34 aperture region at `(222,436)` was
byte-identical in the baseline, enabled, half-press, and
restored frames, and displayed F1.0 in all four. The
monitor confirmed the byte sequence `00 → 01 → 00`.
This control exercises the first gate and shows that
opening it alone leaves the displayed aperture unchanged.
Artifacts: `packages/emulator/state/recovery/lens-aperture-gate-control/`.

### 20.5 Capture exposure application call sites

The two direct calls to the job starter `0x4385BDB8`
are at `0x4385BEBA` and `0x43A8D27C`. Their parent
handlers start at `0x4385BE60` and `0x43A8D230`.
Both call the helpers `0x4385BB3C` and `0x4385BAE0`
in `Stage_Orientation.cpp` before deciding whether
to start the job. The job step at `0x43853DA8` calls
`0x4385EC74`, which prepares arguments and tail-calls
the aperture driver. The separate function at
`0x4385ECA4` prepares the CAIF `EXP_READY` notification
and logs send failures. These addresses provide probes
for a full shutter trial.

A separate unmodified A-mode boot with the f/5.6 lens
recorded the periodic notification, an aperture comparison
before the scripted half-press, and 30 capped entries into
`SyncYCOut` at `0x437737D4`. Neither parent handler, the
job starter, nor the aperture wrapper was entered during
the observed no-card boot and half-press. The camInfo
initialization and diagnostic dump probes also had no hits.
Artifacts: `packages/emulator/state/recovery/lens-aperture-apply-trace/`.

The cold still-capture regression passed in 210 seconds
with zero failed checks, including playback and the final
shell probe. It used the same experimental binary and
f/5.6 reply with an SD card. The harness selects M.
It logged two capture workers, each followed by the job step
at `0x43853DA8`, the aperture wrapper `0x4385EC74`, and the
aperture driver `0x4380C5A8`. Both job-step entries came
through the `0x43A89734` handler, as indicated by the
handler pointer `0x43A89735` in the trace. The two
orientation handlers each ran twice, with zero hits at their
calls to `0x4385BDB8`. This establishes a working entrance to
the capture-time exposure path through the still-capture job.
The trace establishes entry to the aperture driver. The
live-view F-number writer remains open.
The SD image contained two new JPEG/ARW pairs and matched
the seed hashes for the two original pairs. Both new JPEGs
decoded, and both reported Exif `FNumber = 10/10`,
`MaxApertureValue = 0/256`, and `FocalLength = 0/10`.
The saved files therefore also retain the F1.0 value despite
the f/5.6 lens reply.
Artifacts: `packages/emulator/state/recovery/lens-aperture-capture-trace/`.

### 20.6 Startup source of the capability words

The initializer at `0x436CE154` passes the capability
buffer at `0x43E64786` to `0x436CFEFC`. In its
type-1 lens branch, `0x436CFF1C` tail-calls the copy
veneer with length `0xCA` and source
`*(*(0x43EDC860)) + 0x44`. Monitor reads resolved that
source to `0x43CC5C74`. Both source and destination
dumped the same 202 bytes, starting with block ID `08`.
The payload was all zero in the configured kit-lens
model. The inputs used by the `+0x34/+0x36` fields
come from raw block offsets `0x1A..0x1B` and `0x03..0x04`.
The latter word is added in the `+0x36` calculation.
The correct kit-lens values and the effect of filling
those specific fields still need validation. Artifacts:
`packages/emulator/state/recovery/lens-aperture-capture-trace/block08-*.bin`.

### 20.7 Block 08 field controls

An isolated model variant supplied `0x016E` at block
offset `0x03` and `0x039D` at `0x1A`, both little-endian.
These are synthetic diagnostic values. The source record
copy contained `+0x34 = 0x039D` and `+0x36 = 0x0500`,
consistent with the 12-bit mask and the rounding of
`0x039D + 0x016E = 0x050B` down to the next multiple of
`0x20`. The monitor read the same pair at `0x43D9921E`
and `0x43D99220`. The periodic f/5.6 test word stayed
`0x14F9` at `+0x38/+0x3A`.

In A mode the idle frame and seven one-second frames
during and after a 6.5-second half-press all rendered
F1.0. The 64×34 aperture region at `(222,436)` matched
the preceding A-mode control for all eight frames.
The two fields therefore reach the engine's limit record,
while this input pair leaves the current aperture display
unchanged. Artifacts:
`packages/emulator/state/recovery/lens-block08-control/`.

The M-mode capture repeat temporarily reset the lens record
during the media checks. The copy trace recorded the
configured limits and f/5.6 value again before the shutter
request. At `0x43785E1C` the limit reader passed `0x0500`
into the conversion routine for inputs including `0x1000`
and `0x050B`, confirming that this field clamps the request.
Both capture jobs took the aperture driver's enabled branch
and the `EXP_READY` function called `0x43753224` twice,
returning zero both times. The full regression passed in
210 seconds with zero failed checks. Both new JPEGs decoded and the
two seed pairs retained their hashes. The new files still
reported Exif F-number `10/10`, maximum aperture `0/256`,
and focal length `0/10`. Artifacts:
`packages/emulator/state/recovery/lens-block08-capture/`.

A second field pair was taken from the public
[LexOptical startup capture](https://github.com/LexOptical/E-Mount-Traffic-Samples/blob/master/fullinit.txt#L111).
The frame length is 210 bytes including framing, and the
recorded and calculated checksums are both `0x1A9F`.
Its block offset `0x03` contains `0x1455` and `0x1A`
contains `0x04AB`. These are a reference input pair.
The capture provides no kit-lens identification. Under
the firmware calculation this pair predicts `+0x34 =
0x04AB` and `+0x36 = 0x1900`.

The isolated variant supplying that pair produced the
predicted record values. `0x43785DE6` loaded `0x1900`
as the aperture limit with request values including
`0x11BF` and `0x15AE`. The periodic record still carried
`0x14F9` in both current-value slots. The A-mode idle
frame and all seven half-press samples now displayed
**F1.7**. Their aperture crops were byte-identical to one
another and different from the F1.0 crops in both the
zero-field control and the synthetic-pair control. This
demonstrates a display response to the two startup fields.
The model still needs the correct kit-lens field values
and a matching current aperture. Artifacts:
`packages/emulator/state/recovery/lens-block08-public-pair/`.

The same reference pair also changed the M-mode live
display and captured metadata. Four seconds after SD
reinsertion the monitor still showed the default lens
record. The copy trace subsequently showed the reference
limits restored, but the initial scripted shutter had
produced no file. A repeat of the same half- and full-press
inputs after confirming lens recovery started two capture
jobs. The firmware conversion at `0x437855C6` returned
170 during this run, and the shooting OSD showed F1.7.
Both new JPEGs decoded and reported Exif F-number
`17/10`, matching the display. Maximum-aperture and
focal-length metadata still reported `0/256` and `0/10`.
Both RAW companions were present and the seed hashes
matched. Playback and the final shell check passed.
The harness returned zero after 265 seconds, including
the manual shutter retry during its capture polling window.
The initial scripted input remains an inconclusive capture
attempt. Artifacts:
`packages/emulator/state/recovery/lens-block08-public-capture/`.

The conversion routine at `0x437855A4` searches a table
at `0x43B4AAFA` whose entries are an encoded Av threshold
and F-number scaled by 100. It returns 100 below `0x1030`,
170 at `0x1190` through `0x11CF`, and 560 at `0x14D0`
through `0x152F`. This matches the intermediate F1.7
conversion. The current periodic lens value `0x14F9`
by itself would select 560 if passed to this converter.

Static inspection of `libObj.so` identifies the host-side
attribute `0x951B`. At RVA `0x873998` the publisher reads
the current F-number from packet offsets `+8/+9` on
the `0x2023` branch and publishes it at `0x8739B2`.
The consumer at `0x3BA20E` reads `0x951B` before
storing the current F-number at object offset `+0x220`,
confirmed by the diagnostic label. A separate path at
`0x884A92` explicitly supplies 100 for the same attribute.
These are static routes. The late object probes in the
public-pair run did not observe a publication or read,
so the route responsible for the F1.7 frame still needs
live confirmation.

The one-field control supplied the reference word
`0x1455` at block offset `0x03` and left offset `0x1A`
zero. The resulting record contained `+0x34 = 0x0000`
and `+0x36 = 0x1455`. The periodic f/5.6 test word
remained `0x14F9`. During startup `libObj.so` first
published the default current F-number 100. The live
notification handler then received current 450, minimum
100, and maximum 450. A subsequent notification received
current 170 with the same limits. The `0x951B` consumer
stored current 450 and then 170 at object offset `+0x220`,
with the validity byte set to 1 on both calls. This verifies
the packet and host storage path for the changing F-number.
The idle frame and all seven half-press samples displayed
F1.7, with the same aperture-region hash as the two-field
reference run. The samples after the clockwise and reverse
wheel inputs also displayed F1.7. The trace does not establish
whether the firmware accepted those wheel inputs as aperture
changes. Populating offset `0x03` alone reproduced the F1.7
display response in A mode.
Artifacts:
`packages/emulator/state/recovery/lens-block08-public-03-only/`.

### 20.8 Stock aperture wheel

The [ILCE-5000 Aperture Priority guide](https://helpguide.sony.net/gbmig/44879441/v1/en/contents/TP0000301843.html)
specifies the control wheel as the aperture control. An
A-mode repeat used the one-field block 08 model. The first
attempt stopped because the stock BusyBox build lacks `od`.
The repeat captured the wheel register and camera screen,
and downloaded the guest event file directly.

The jog counter at `0xF2404014` advanced through
`0 → 1 → 5 → 1 → 0`. The trace captured signed dial
deltas at `0x435A6690` and subsequent `InfraDial` callbacks
in `libObj.so`. Stock `viewUnified2.so` RVA `0x187D38`
received `+1` and `-1` and called model command `0x2D`
after setting key `0x1A7`. The screen read F1.7 at idle,
F2.0 at the clockwise ×4 sample, and F1.7 at the reverse
sample. The `/dev/input/event0` capture was empty in this
run. The firmware and host callbacks supply the positive
input-path evidence. Artifacts:
`packages/emulator/state/recovery/lens-aperture-wheel-retry/`.

A separate M-mode run booted with the seed SD image already
inserted. It followed the [ILCE-5000 Manual Exposure guide](https://helpguide.sony.net/gbmig/44879441/v1/en/contents/TP0000301844.html)
by using the bottom of the wheel to switch the selected
exposure axis from Tv to Av. The clockwise input moved
the wheel counter to 4 and changed the screen from F1.7
to F2.0. The pre-shutter sample still showed F2.0 and
1/640 s after half-press. Capture entered the aperture
driver for both frames. The original two JPEG/ARW pairs
retained their hashes, two new pairs appeared, and both
new JPEGs decoded and reported Exif `FNumber = 20/10`
and `ExposureTime = 1/640`. The reported periodic lens
word stayed at `0x14F9` during the physical wheel sequence.
The first host probe connection targeted the wrong shell
port. The corrected attachment was too late to establish
the initial M-mode wheel message, so the positive M-mode
evidence is the captured display, counter, capture job,
and file metadata. Artifacts:
`packages/emulator/state/recovery/lens-aperture-wheel-capture/`.

### 20.9 Body iris request and lens readback

A frame trace captured two consecutive M-mode shutter
holds with the one-field startup fixture. It logged the
complete checksum-valid body frames after power-on. While
the screen showed F1.7, both little-endian words at frame
offsets `9..10` and `11..12` of Info1 (`0x03`) were
`0x11BF`. After the wheel selected F2.0 they became
`0x1200`. Both holds reached the aperture driver and its
submission call at `0x436CFB58`, whose request template
at `0x43EDA4CB` starts with `0x1B`. The observed periodic
wire carries the targets inside Info1. The capture did not
contain a separate `0x1B` body frame. The Info1 fields
agree with the independently documented aperture words
on a later Sony body. [E-mount protocol notes, message 0x03](https://github.com/weiziqian/E-mount-protocol-RE/blob/main/docs/msg_0x03.md#the-aperture-pair).

The fixed-response control kept its periodic lens record
at `0x14F9`. Both original seed pairs retained their
hashes and all four new JPEGs decoded. The first two
reported Exif F1.7 and the second two F2.0. Artifacts:
`packages/emulator/state/recovery/lens-iris-wire-compare/`.

A second isolated binary applied equal Info1 targets on
the next lens status poll with no simulated travel time.
It used the same startup capability fixture, so the values
are diagnostic lens settings. The trace recorded the
model transition `0x11BF → 0x1200` and the body record
readback at `+0x38/+0x3A` became `0x1200/0x1200`.
Both seed pairs remained byte-identical. The first hold
produced two JPEG/ARW pairs with Exif F1.7. The second
produced three pairs with Exif F2.0. All five new JPEGs
decoded. This verifies the simulated command and readback
cycle for both selected apertures. It leaves lens travel
timing and optical response unverified. Artifacts:
`packages/emulator/state/recovery/lens-iris-response-control/`.

### 20.10 SELP1650 wide-end fixture

Candidate `09888e2` combines the iris response test with
a 16 mm startup fixture. It uses `0x13BD` as the wide
target and clamps the reported opening at `0x13DB`, the
values reported for the kit lens in the public protocol
notes. It encodes the nominal f/22 narrow limit as
`0x1900` and supplies the published BCD focal-length and
wide-aperture descriptors. The startup block is a partial
fixture derived from these fields. A full SELP1650 startup
packet from an ILCE-5000 still needs verification.
[Body aperture target](https://github.com/weiziqian/E-mount-protocol-RE/blob/main/docs/msg_0x03.md#the-aperture-pair).
[Reported aperture](https://github.com/weiziqian/E-mount-protocol-RE/blob/main/docs/aperture_value.md).
[Descriptor fields](https://github.com/weiziqian/E-mount-protocol-RE/blob/main/docs/msg_0x08.md#focal-length-and-maximum-aperture--pl1621).
[Sony lens specifications](https://www.sony.com/electronics/support/lenses-e-mount-lenses/selp1650/specifications).

The A-mode boot displayed F3.5 with the returned word
`0x13DB` in the body record. A stock clockwise wheel
input changed the display to F4.0. The trace observed
the lens model applying `0x1400`, and both body readback
words became `0x1400`. The later scheduled samples were
taken after this wheel input. The candidate is pinned at
`build-linux-acc/qemu-system-arm.09888e2` with MD5
`4fd6724d954eb5849514bcc97ff5d600`. The source commit
is on local branch `eng-selp1650-16mm` in `qemu-s74-src`.
Artifacts: `packages/emulator/state/recovery/lens-selp1650-16mm-control/`.

The pinned M-mode repeat displayed F3.5 and recorded
`0x13DB` in both lens-record words. Selecting Av with the
stock Down key and turning the wheel clockwise moved
the display to F4.0. The lens model applied `0x1400`
and both record words reflected it. The initial shutter
produced two JPEG/ARW pairs and the changed shutter
produced two more. JPEG Exif FNumber was `35/10` for
`_DSC6488` and `_DSC6489` and `40/10` for `_DSC6490`
and `_DSC6491`. All four JPEGs decoded, had
MaxApertureValue `926/256` (APEX, approximately F3.5),
and retained FocalLength `0/10`. Seed media hashes were
unchanged. The screens, lens trace and card audit are
in `packages/emulator/state/recovery/lens-selp1650-16mm-capture/`.

### 20.11 Exposure-time focal length

Candidate `cf0594a` advertises block `0x28` when both
fixture overrides are set and returns the paired focal
words at reply payload offsets 4 and 6 in tenths of a
millimeter. The field layout follows the published
[exposure-time lens state reference](https://github.com/weiziqian/E-mount-protocol-RE/blob/main/docs/msg_0x28.md).
The a5000 requested this block seven times during the
two M-mode shutter sequences. The same SD seed and
keys produced four new JPEG/ARW pairs with unchanged
seed hashes. All new JPEGs decoded and recorded
FocalLength `160/10`, MaxApertureValue `926/256` and
FNumber `35/10` or `40/10` according to the selected
aperture. The previous `09888e2` capture with periodic
focal words alone recorded FocalLength `0/10`.

The tested executable is
`build-linux-acc/qemu-system-arm.cf0594a` with MD5
`8fa403166af95d12c0580c2c006cb875`. The source is on
the local `eng-selp1650-exposure-focal` branch in
`qemu-s74-src`. The trace, card audit and configuration
are in `packages/emulator/state/recovery/lens-selp1650-exposure-focal/`.
This fixed-position fixture verifies 16 mm still
metadata. Zoom tracking and AF remain open.

### 20.12 Closed live metering loop (2026-12-19)

Section 20 showed that the engine's exposure follows the
second sum of the 99 metering cells. A fixed sum cannot
settle: the engine keeps lowering the exposure because
the picture never gets darker. The overlay can now make
the sum depend on the exposure the engine asked for.

**Open-loop response (stock, P, manual focus, ISO 250
shown).** With count n and second sum n × level in every
cell the shown shutter was 30 s for level 0, 25 s for 1,
13 s for 2, 6 s for 4 and 3.2 s for 8. At 16 and above the
engine started to reduce the sensor exposure and ran to
the limit. The first sum stayed 0 in these runs.

**Sensor writes.** The serialiser payload (112 bytes) is a
list of runs `81 LEN 81 REG DATA…`, where LEN counts from
the second `81`. These registers moved with the metering:

| Register | Meaning | Basis |
|---|---|---|
| `0x02` | frame length − 1 in 1/30 s units | send period 200, 133, 67 and 33 ms for 5, 3, 1 and 0 |
| `0x04` | whole units skipped before the exposure starts | moves with `0x02` and `0x06`, meaning inferred |
| `0x06` u16 LE | lines skipped after that | wraps between 543 and 562, so a unit is taken as 562 lines (inferred) |
| `0x36` u16 LE | gain code g, gain = 4096 / (4096 − g) | inferred from the value range, `0xDFF` = 8× |

**Model.** `cxd90014-p2s` keeps these registers and reports
time × gain. `cxd90014-opd.live-metering=N` sets the level of
each cell to scene luma / 118 × N × iris × exposure. N is the code
of a mid-grey scene at 1/30 s, unity gain and an open iris.
It can be changed in a running VM with `qom-set` on
`x-live-metering`. The value is a scene brightness chosen by
the tester. It is not a calibrated sensor response. The
exposure used is the one sent two packets earlier
(`x-exposure-latency`). Values 0 to 3 gave the same result.

**The lens is needed.** Without aperture data the program
line had nothing to work with: the shown shutter jumped
between about 1/160 and 1/2500 at the same brightness while
the sensor exposure was steady. The SELP1650 fixture of
20.10 and 20.11 is now part of the overlay, enabled by
`a5k-lens.aperture=350` and `a5k-lens.focal-length=16`.
Its iris position also dims the metered light. When it did
not, a change of two stops in the scene moved the exposure
by about five.

Stock in P mode, five half presses per brightness. The
table gives the settled value:

| N | Shown exposure | Ev (Av + Tv) |
|---|---|---|
| 5 | 1/60 F3.5 | 9.5 |
| 20 | 1/125 F5.6 | 11.9 |
| 80 | 1/250 F8.0 | 14.0 |
| 320 | 1/800 F8.0 | 15.6 |
| 1280 | 1/2000 F11 | 17.9 |
| 80 again | 1/250 F8.0 | 14.0 |

Eight stops of scene brightness moved the exposure by 8.4
stops, and returning to 80 returned to the same exposure.
The first half press after a change sometimes still showed
the old value. One press at 320 showed 1/1000.

With both options off the new build shows 30 s F1.0 like
the previous pinned binary. On both builds some half presses
show no values at all.

**Center and Spot.** These two modes stayed at 30 s F3.5
until the model also wrote the eight window sums behind
register `+0x108C` ([imaging/0015](<../imaging/0015. center-and-spot-metering-inputs.md>)).
The second sum of a grid cell is now a level and no longer
grows with the count, as the same report requires. Stock,
P mode, N = 80, a scene that is bright in the middle and
dark at the edges, modes set by physical keys, three half
presses each:

| Mode | Backup `0x01070058` | Shown exposure |
|---|---|---|
| Multi | 01 | 1/125 F5.6 twice, 1/160 F5.6 once |
| Center | 03 | 1/320 F8.0 three times |
| Spot | 04 | 1/500 F8.0 three times |

**Guarded CFW (2026-12-19).** The same scene and N, modes set in our
menu, three half presses each. All three modes match stock:

| Mode | Backup `0x01070058` | Shown exposure |
|---|---|---|
| Multi | 01 | 1/160 F5.6 twice, 1/125 F5.6 once |
| Center | 03 | 1/320 F8 three times |
| Spot | 04 | 1/500 F8 three times |

The order is the expected one, because the smaller the
metered area, the brighter it is. The table of brightness
steps above was measured before this change.

Open: AE lock and the exposure time in the saved files. The
focus drive is in 20.13.

### 20.13 AF-S in the model (2026-12-19)

`a5k-lens.autofocus=on` declares AF class 1 and the focus
blocks, answers them, moves the focus group and reports the
drive status. `cxd90014-afe` returns a single-peak contrast
curve for all windows at `0xF3021000`, with the peak at
`x-subject` ([focus/0003](<../focus/0003. af-search-start-and-evaluation-inputs.md>)).
The options are off by default.

With AF-S selected, a stock half press now runs the whole
search: one or two scans with block `0x1F`, then one absolute
move with block `0x1D`. One fresh boot, five 5 s half presses,
a different subject position for each. Positions are in lens
units, and one step unit is 20:

| Subject | Final `0x1D` target | Error |
|---|---|---|
| `0x4400` | `0x4365` | −155 |
| `0x4B00` | `0x4B1F` | +31 |
| `0x4E00` | `0x4E15` | +21 |
| `0x4300` | `0x42DA` | −38 |
| `0x4800` | `0x4827` | +39 |

The first row is the first press after boot. After that move
the body started one more scan, stopped it and left the lens
at `0x43CD`, 51 units from the subject. The green dot and
green AF frames were on screen 3 s into the press for
`0x4B00`. For `0x4300` the search took 3.2 s and the screen was
taken before it ended.

Three model details were needed:

1. `1F 00` means that the scan has finished. Sent at command
   time it made the body abort after three or four samples.
2. Each drive status is held for two V, because the body
   evaluates contrast every 66 ms and exchanges with the lens
   every 33 ms.
3. The contrast belongs to the lens position two V earlier
   (exposure, then readout). Without this delay all targets
   were 123 to 219 units behind the direction of the scan.

The curve, its width and the values of the contrast words are
test inputs, not measurements. The contrast does not depend on
the picture, so this shows the control path and not optical
focus.

Open: the guarded CFW comparison, AF-C, the focus areas and
the AF class of a real SELP1650.

### 20.14 Exposure time in the file, kit-lens zoom (2026-12-22)

Model commit `a1f1f72` on local branch `eng-exif-zoom`, on top of the
pinned `8928368`. Build:
`packages/emulator/state/recovery/exif-zoom.g1DYmT/src/build/qemu-system-arm`
(SHA-256 `76d0d7273735876d…`). All new options are off by default. A
default-off run with the §20 fixture (`aperture=350`, `focal-length=16`,
`live-metering=80`, bars) gave a JPEG whose 220 ExifTool tags match the
pinned build's, except the counters and dates.

**Exif ExposureTime and FNumber were already right.** The engine sends
the micro CaptureSettingNotfy (CAIF command 1, 22 bytes) at each
release. Bytes 2..3 are Tv and bytes 4..5 are Av, both u16 LE:

- Tv: time = 2^(16 − v/256) s.
- Av: F = 2^((v/256 − 16)/2), the lens Info1 aperture code.

Over 14 stock releases on the pinned build, and the releases on the new
build below, Exif ExposureTime was the nominal value of the Tv code, and
MakerNote 0x9405 SonyExposureTime2 (rec+0x118E) was its exact value:

| Mode | Tv code | Exif ExposureTime | SonyExposureTime2 |
|---|---|---|---|
| M | `0x1955` | 1/640 | 1/644 |
| M | `0x0F56` | 1.6 | 1.6 |
| P, metering 80 | `0x177C` | 1/160 | 1/179 |
| P, metering 20 | `0x166B` | 1/80 | |
| P, metering 320 | `0x18DF` | 1/500 | |
| P, metering 1280 | `0x1A6C` | 1/1250 | |

In M mode the half-press OSD matched Exif at 1/640, 1/400, 1/200, 1/50,
1/5 and 0.8 s. In P mode it matched at metering 20, 80, 320 and 1280.

Below about 1/8 s (metering 5) the live loop of §20.12 does not settle.
The OSD swings between 1/8 and 0.5 s with `x-exposure-latency` 2, and
between 1/4 and 1/6 with latency 1 and 3. Each file still records the Tv
in effect at the release: two repeats gave 1/8 (`0x12D7`) and 1/4
(`0x1205`), each matching the OSD just before the press. This is AE
hunting in the model, not a file error.

**MakerNote 0x9050 was empty.** In 0x9050, bytes 0x00..0xFF were all
zero, so ExifTool showed SonyExposureTime "Bulb", SonyFNumber 0.0 and
Shutter "Silent / Electronic (0 0 0)". The path:

1. The CAIF receive handler `0x43753340` stores the CaptureDataComm
   payload (micro → CPU command 5, 0x608 bytes) at ctx+0x30.
2. `0x4380CF44` passes it to `0x43A7D228`.
3. `0x43A7D228` copies 0x100 bytes from payload + 0x50 (`0x43A3DC2A`
   returns 0x50) into the 0x9050 buffer. av-cam's own writes to 0x9050
   start at +0x100.

So the first 0x100 bytes of 0x9050 are micro data, and the HLE sends
zeros. The A5KF probe hit `0x43A7D228` once per frame of each release.

- **`-M ca-exposure-data=on`** copies the setting's Tv and Av into the
  payload at 0x50 + 0x3A and 0x50 + 0x3C. These are ExifTool's Tag9050a
  SonyExposureTime and SonyFNumber, in the same units. They then equal
  the body's own 0x9405 values:

  | Release | SonyExposureTime | SonyFNumber |
  |---|---|---|
  | M 1/640 | 1/644 | 3.7 for F3.5 |
  | M 1.6 s | 1.6 | |
  | P | 1/179, 1/201, 1/60 | 6.7, 6.3, 3.7 |

  This is an echo [H]: what the real micro measures is not known.

  The Av in the setting is the body's request, not the lens result. At
  50 mm, with F3.5 still selected in M, the request stayed `0x13BD`
  while Exif FNumber read 5.6. Shutter type, ShutterCount, flash status
  and the other 0x9050 words stay zero, because no source for them is
  known.

- **`-M ca-exposure-hold=on`** holds the exposure for the requested Tv
  (+2 ms, capped at 64 s) instead of a fixed 10 ms. A 1.6 s release
  measured 2.48 s of host time between exposure steps 1 and 2. A5K_DET
  runs `icount shift=auto`, so guest time runs slower than host time.

**Kit-lens startup fields.** The status of each field, and what it
feeds in the body:

| Field | Before | Now | Effect in the file / body |
|---|---|---|---|
| Block 07 lens ID (pl[9..10]) | 0 | `lens-id=32793` (0x8019) | LensType2 "Unknown E-mount lens" → "Sony E PZ 16-50mm F3.5-5.6 OSS" |
| Block 07 protocol pl[2..3], pl[8] | 0 | 0x0120, 0xA0 with `lens-id` | none seen |
| Block 07 pl[1] UART speeds | 0 | 0 (kept) | 1.5 Mbaud switch not modelled |
| Block 06 +0x0C zoom position | SEL2870 constant `0x3F05` | 0..0x4000 with `zoom=on` | rec+0x3218 → SHD zoom word; LensZoomPosition |
| Blocks 05 / 0x28 focal length | fixed `focal-length` | follows `x-focal-length` | Exif FocalLength, 35 mm equivalent |
| Open aperture vs zoom | fixed `0x13DB` | f/3.5 → f/5.6 (`0x150B`) along the zoom | MaxApertureValue, iris clamp, P program |
| Block 05 second focal word (pl[26..27], 160 vs 165 at 16 mm in the public capture) | = first | = first | none seen |
| Block 05 / 06 other optical slots (pl[32..43], pl[83..94], block 06 pl[4..5]) | SEL2870 capture | same | unknown |
| Block 08 aperture/focal descriptors | §20.10 fixture | same | LensSpec "16-50mm F3.5-5.6" |
| Power-zoom flag / command | none | none | lever = digital zoom |

The zoom field was found by a store watch on the capture record:
`0x437ACC0C` writes rec+0x3218. With the fixture and no `zoom` option
the value is `0x3F05`, which is block 06 +0x0C of the SEL2870 capture
used as the template (taken near 70 mm). That is why the old fixture
showed LensZoomPosition 98 % at "16 mm". The public SELP1650 reference
has 0 there at 16 mm.

`a5k-lens.zoom=on` maps `x-focal-length` (mm × 10, 160..500, writable
at run time with `qom-set`) linearly to 0..0x4000 [H: the real cam curve
is not known]. One M-mode sweep (lens ID on, 1/640, F3.5 selected; each
step a qom-set and one release, two JPEGs per release):

| x-focal-length | FocalLength | 35 mm | LensZoomPosition | rec+0x3218 | SHD ctx+0x56 | FNumber / MaxAperture |
|---|---|---|---|---|---|---|
| 160 | 16.0 mm | 24 mm | 0 % | `0x0000` | `0x000` | 3.5 / 3.5 |
| 250 | 25.0 mm | 37 mm | 26 % | `0x10F0` | `0x10F` | 3.5 / 3.5 |
| 350 | 35.0 mm | 52 mm | 56 % | `0x23C3` | `0x23C` | 3.5 / 3.5 |
| 500 | 50.0 mm | 75 mm | 100 % | `0x4000` | `0x400` | 5.6 / 5.6 |

`0x43828EC4` reads rec+0x3218. `0x4387A940` reads the SHD context word
+0x56, which is rec+0x3218 >> 4. The live OSD showed F5.6 at 50 mm. In
P mode at 50 mm the program used F6.3 1/200 at metering 80 and dropped
to F5.6 1/60 at metering 20. At 16 mm it used F6.3 1/160.

The SHD body table index does not move, because descriptor D on the
a5000 is 1×1×1×1; only the zoom word changes.

DistortionCorrParams stay zero because Distortion Comp. is Off
(DistortionCorrectionSetting "Off"). Vignetting and chromatic-aberration
parameters were the same with and without the lens ID, so the lens ID
did not change those tables in these files.

**Zoom lever.** With `zoom=on` and the lens ID set, holding T
(`sendkey t`) opened "This operation or setting is unavailable because
of: Quality RAW+JPEG". The body handled the lever as digital zoom, so it
does not see a power-zoom lens. The block or capability bit that marks
PZ, and the zoom-drive command, are not identified. The public protocol
notes document neither.

Overlay files a future export touches: `qemu-overlay/hw/arm/sony_a5000.c`
(merge by hand, because the overlay differs from `8928368`) and
`qemu-overlay/hw/misc/cxd90014_lens.c` (identical to `8928368`, so the
diff applies directly), plus the regenerated
`patches/qemu-v10.1.0-sony-a5000.patch`.

Open:
- What the real micro returns in CaptureDataComm (0x9050 shutter words
  and counters).
- AE settling below 1/8 s.
- The real zoom cam curve and the open aperture between the ends.
- The second focal word and the remaining optical slots.
- The power-zoom flag and command.

Evidence is in `packages/emulator/state/recovery/exif-zoom.g1DYmT/`
(runs A–H: crops, audits, traces, JPEGs). The NAND, card images, ARW
files and screendumps were deleted.

### 20.15 Power zoom for the kit lens (2026-12-23)

Model commit `0d699a3` on local inner branch `eng-power-zoom`, on top of
`sony-a5000-integ-20261222` (`6080f78`). Build:
`packages/emulator/state/recovery/power-zoom.oMBM4u/src/build/qemu-system-arm`
(SHA-256 `080527d091dba466…`). One new option, off by default:
`-global a5k-lens.power-zoom=on`. It implies `zoom=on`, lens ID 0x8019,
f/3.5 and 16 mm. The §20.14 gap "lever = digital zoom" is closed for
this fixture.

**What marks a power zoom lens (static, av-cam).** Block 08 byte 9
(lensInfo +0x4D, the public notes' pl[8]) carries the zoom type in its
low nibble. `0x436BAD48` turns it into a zoom status:

| Condition | Status |
|---|---|
| no lens | 2 |
| drive type (`0x436B4878`) not 4 or 5, or `0x436B4810()` < 2 | 3 |
| low nibble 1 | 0 (power zoom, body drive) |
| low nibble 2 | 1, decided further by `0x436BB6FC` |
| otherwise: tele focal word (block 08 bytes 0x13..0x14) non-zero / zero | 2 / 3 |

`0x4374E3D0` builds NID_LENS_ZOOM_INFO `0x206A` (handler
`0x4375F58D`): bytes 8..11 are ZoomStatus, ZoomFromBody_Support,
ZoomSpeedAdjustable_Support and SmoothMovieRec_Support, `0,0,0,0` for
status 0. libObj `0x86E048` maps status 0/1/2 to
PARAMID_LENS_ZOOM_STATUS `0x995C` = `0x422`/`0x423`/`0x424` (POWER,
MANUAL, INVALID). The UI reads it as `@M00B` 155 / `0x403` = 0, which
display/0016 row 16 already names as "power zoom lens". The §20.14
fixture left the nibble at 0 with a tele focal word, so it fell into
the zoom-without-body-drive case.

**The drive command (static, then observed).** The lens must declare
block 0x1E in the block 01 bitmap. The public SELP1650 bitmap does, and
the SEL55210 bitmap does not. The body sends, after block 04 of each
Info2 exchange:

    1E | u16 target | u16 speed          (block table A = 5, B = 2)

- Builder: `0x436BC528`, which queues the block through `0x43A4AAE8`
  and marks it sent in the command table at `0x43EA84B0`.
- Caller: `0x436BE8AC(target, speed)`, from the lever job at
  `0x436D7284` once per V.
- Target: 0xFFFF toward tele, 0 toward wide. Speed 0 means stop.
- Speed: lower + (upper − lower) × level / 7. Upper is block 07
  pl[19..20] (lensInfo +0x35), lower is pl[21..22] (+0x37). The public
  notes read the same two words as the record-1E operand bounds. When
  the lever struct's speed-type byte (+0x84) is set, the ratio of +0x88
  and +0x8C is used instead. These are probably the fixed numerator and
  denominator of message `0x40DD` (stored at +0x384..+0x38C) [H].
- End check: before sending, `0x436BE8AC` compares the block 05 second
  focal word (pl[26..27], at `0x43D71474` + 0x12) with the wide and
  tele ends that come from the block 08 descriptors. At the end in the
  lever's direction it sends nothing.

The lever path from the UI:

1. libObj ExeZoomDrive (`+0x3D312C`) sends MSGID_SYNC_ZOOM_DRIVE_CMD.
   While the lever is held, it repeats about every 0.25 s.
2. The converter `+0x86D5C0` packs it as av-cam message `0x4003`:
   byte 8 is the direction, 9 the speed level, 10 the trigger.
3. av-cam `0x43760010` stores these at `0x43D800B4` + 0x2B4, 0x2B8 and
   0x2BC.
4. `0x43709F4C` copies them into the lever struct `0x43D10478` through
   the setters `0x436C3F00` (direction) and `0x436C3F5C` (speed).

The zoom-assign message `0x40DC` (`+0x380`) with value 1 or 2 forces
direction 0 and speed 0, so optical drive stops. It read 0 throughout.

The body never marks a lens answer to 1E: the command table's "answered"
setter `0x436BC58C` is called only for 0x1D and 0x1F. The model answers
a stop with `1E 00` [H]. A run with `x-pz-ack=off` behaved the same.

**Model.**

| Field | Value |
|---|---|
| Block 08 byte 9 | `0x01` |
| Block 01 bitmap | 0x1E added |
| Block 07 speed bounds | upper `0x0100`, lower `0x0040` [H] |
| Zoom position | 0..0x4000; drives block 06 +0x0C and pl[4..5] = position + 0x1000 (the relation in the Sony captures), and the focal length of blocks 05 / 0x28 (linear 16..50 mm [H], as in §20.14) |
| Travel time, virtual clock | 1.6 s for the full range at the upper bound [H] |
| `x-focal-length` | still writable at run time; the drive continues from the new position |

At these bounds the slow T band (level 0) sends speed `0x40`, a 6.4 s
full sweep. The fast band (Shift, level 1) sends `0x5B`, 4.5 s.

**Stock results.** These are P mode runs with the §20 fixture flags
and `power-zoom=on`.

- **Live view (RAW+JPEG, run A).** Holding T sent `1E FFFF speed` in
  every V and the release sent `1E 0000 0000`. The stock OSD showed the
  power-zoom bar "W ▮▮ T" with the focal length (16, 19, 29, 33, 37,
  50 mm). The lens stopped at 0x4000. At the tele end the body sent no
  more 1E. W drove it back to 16 mm. No RAW+JPEG caution appeared.
- **Files (run A).** Exif FocalLength was 16.0 / 39.5 / 50.0 mm. Sony
  LensZoomPosition was 0 / 69 / 100 %. MaxApertureValue was 3.5 at
  16 mm and 5.6 at 50 mm. LensType2 read "Sony E PZ 16-50mm F3.5-5.6
  OSS".
- **Fine JPEG + Digital Zoom (run F).** Settings were `01070013` and
  `01070AA9` = 00 and `0107000B` = 05, written with `bk.elf w`, then
  power lever off and reboot. A `bk.elf` write followed by a hard quit
  does not persist.
  - Optical first: at 50 mm the OSD showed "50mm" with the bar's
    optical half full.
  - Then Clear Image Zoom: "C ×1.2 … ×1.9", with an electronic segment
    in the bar.
  - W went back through C to optical and to 16 mm.

  | Release | FocalLength | 35 mm | LensZoomPosition | DigitalZoomRatio |
  |---|---|---|---|---|
  | wide | 16.0 mm | 24 mm | 0 % | 1 |
  | mid | 24.1 mm | 36 mm | 24 % | 1 |
  | tele, lever just past the end | 50.0 mm | 75 mm | 100 % | 1.3125 |
  | beyond tele | 50.0 mm | 75 mm | 100 % | 1.875 |

  Digital enlargement started only at the optical end. The live view
  showed F4.5 1/80 halfway through the zoom. The "D" range (above 2×)
  was not reached in this run.
- **Movie (run F).** Pressing R started REC. T during recording showed
  "W ▮ T 19mm → 29mm" and drove the lens (`1E … 0000 0000` on release).
  Live view is black while recording in this fixture.
- **Default off (run H).** The §20.14 fixture (`zoom=on`, `lens-id`,
  no `power-zoom`) still opened the "RAW+JPEG" caution on T and sent no
  1E.

**Guarded Card CFW (run G3).** The card was built from git HEAD
`981c4db` with `mkcard.py` (UI `a5kinproc.so` `25eae504…`, resync
`b664de66…`, no usbx). The fresh card first needs the stock "create
image database" confirmation. The launcher returned 0, the guard was UP
and "uicore UI running" was logged.

- T, Shift+T and Shift+W under our UI drove the lens: 16 → 26.7 → 50 →
  16 mm.
- Our panel showed its W–T bar with the marker moving over the optical
  half: the middle at 50 mm, as `0x10F` / 31 → 500 ‰. It also showed
  the open aperture moving F3.5 → F5.6 on the exposure scale. The bar
  hid when idle.
- **CFW gap:** the panel has no focal-length readout. The stock OSD shows
  "16mm … 50mm" next to the bar.
- The NAND SHA-256 was `f06e1eff…` at pre-launch, guard-up, after the
  zoom, at suspend and after quit, all identical.

**Method note: the input backlog.** Several early runs looked as if the
lever "latched" after an end: W or T seemed ignored for minutes. That
was not firmware behaviour. HMP `sendkey` holds are queued and timed on
the guest clock. Under `-icount shift=1` (and slower still with a TCG
plugin) the guest clock runs well behind the host, so key holds issued
seconds apart pile up. They then execute late and in order. The QEMU log
file is also buffered. Read the lens state (`qom-get … x-focal-length`)
and wait until it starts moving and settles before the next input.

Open:
- The real SELP1650 speed bounds (block 07 pl[19..22]), the travel time
  and the cam curve.
- The lens's real answer to 1E (B = 2), and the meaning of block 08
  byte 9 nibble 2 and of the high nibble (Lens Information `0x2053`
  byte 10).
- The SmoothMovieRec and speed-adjustable bits (all 0 for status 0),
  and the stock zoom-speed setting path through `0x40DD`.

Evidence is in `packages/emulator/state/recovery/power-zoom.oMBM4u/`.
Runs A (RAW+JPEG), E (no ack), F (Fine + Digital Zoom, Movie), G3
(guarded CFW) and H (default off) have screen sheets, key logs, lens
timelines and Exif audits. NAND and card images were deleted.

### 20.16 CaptureDataComm contents, kit-lens optics and low-light AE (2026-12-23)

Static work on av-cam 1.10 used the full decompile and objdump. Ghidra and
IDA were not reachable from this session. Public sources: the ExifTool Sony
tables (Tag9050a, Tag9406), github weiziqian/E-mount-protocol-RE
(`docs/optical_data.md`, `msg_0x05.md`, `msg_0x06.md`, `msg_0x28.md`) and the
archived the-digital-picture.com SELP1650 review. Inner branch
`eng-lens-optics` from `sony-a5000-integ-20261222` at `5be016b`:

| Commit | Change |
|---|---|
| `ef527e9` | a5k-lens: published open-aperture curve; opt-in `optics` |
| `0943287` | `ca-exposure-data` fills CaptureDataComm from the modelled state |
| `e4c1e79` | trace events `cxd_p2s_reg`, `cxd_p2s_exposure`, `cxd_opd_live` |

Binary `qemu-system-arm` SHA-256 `ece9f7f9970bc5f4…3ba77044`. The base
build from `5be016b` was `b397def2…afa91908d`.

#### 20.16.1 What the body reads from CaptureDataComm

The CAIF handler stores the 0x608-byte payload pointer at ctx4968+0x30.
The readers are:

| Payload | Reader | Use |
|---|---|---|
| +0x10..0x13 | `0x43A6333E` | AF points 0x2020/0x2022. Read only when the lens-system word `0x43EA84A4` (`FUN_436BA680`) is 2. It is 1 for the native E-mount lens |
| +0x17 bits 0..2, +0x18/+0x1A/+0x1C u16, +0x1E, +0x1F | `0x4380CF44` (capture job stage 6) | Copied to 0x43E7222A..C, 0x43E4DF72..76, 0x43E72230 and ctx+0x29F. `0x4380BDD0` moves them into the 0x60-byte EC record at 0x43DD9324 (+0x40..), which goes to `0x4380E9BC`, `0x4380F578` and `0x4380E82C`. This is exposure-control feedback for the next release. Its meaning is not known. Zero is accepted |
| +0x20, 0x30 bytes | `0x43A91560` (thunk `0x43A859A0`) | MakerNote 0x9406 = `02` + these bytes. In ExifTool's Tag9406, byte 5 is battery temperature, bytes 6/8 are the grip and byte 7 is the battery level. It needs byte 0 = 1 or 2 and byte 2 = 2 or 3. The source is unknown |
| +0x20, 0x4B0 bytes | `0x43A6377E` | MakerNote 0x940E. Only when the lens-system word is 2 |
| +0x50, 0x100 bytes | `0x43A7D228` (offset getter `0x43A3DC2A`) | MakerNote 0x9050 bytes 0..0xFF verbatim. av-cam's own part starts at 0x9050+0x100 (`0x43A5FF6E`) |

The micro's part of 0x9050 (ExifTool Tag9050a, ILCE-5000 offsets) is:
0x20 Shutter int16u[3], 0x31 FlashStatus, 0x32 ShutterCount, 0x3A
SonyExposureTime, 0x3C SonyFNumber, 0x3F ReleaseMode2, 0x4C ShutterCount2,
0x51 SonyDateTime2 (binary yy mm dd hh mm ss, UTC), 0x67 ReleaseMode2 and
0x7C InternalSerialNumber.

CaptureSettingNotfy (cmd 1, 22 bytes, built by `0x4385E73C`) gives the
model several of these:

- Byte 7 is the engine shot type (engine+0x1C8). Its codes are the same
  as ExifTool's ReleaseMode2: 0x13 continuous speed priority, 9 HDR with
  byte 14 = frame 1..3, 0 normal.
- Bytes 2..3 are Tv and bytes 4..5 are Av, in the setting units.
- Byte 12 is the continuity class.
- Byte 14 is the frame index.

**Model (`-M ca-exposure-data=on`, still opt-in).**

| 0x9050 | Source | Basis |
|---|---|---|
| 0x31 FlashStatus | 0x40 with `flash-prefire` (built-in class, the same bit as CaptureStartRes byte 1), +1 when the setting's fire bits 0x14 are set | [H] mapping |
| 0x32, 0x4C ShutterCount(2) | exposures the micro ran in this session (step 2) | [H] the real count lives in the micro |
| 0x3A SonyExposureTime | the setting's Tv (unchanged) | echo |
| 0x3C SonyFNumber | `a5k_lens_av()`: the Av code the lens reports now. It falls back to the setting's Av | the lens answer, not the request |
| 0x3F, 0x67 ReleaseMode2 | setting byte 7 | [V] same codes as the body's own ReleaseMode2 |
| 0x51 SonyDateTime2 | `a5k_rtc_now()` at the release | micro clock, UTC |

The shutter words (0x20), the serial (0x7C), the 0x9406 battery bytes and
the +0x17..+0x1F EC feedback stay zero, because no source is known. Off,
the payload is all zero as before.

Result in stock P and M runs (C, D, E): ShutterCount and ShutterCount2
counted 1..20 over 20 JPEGs. Each release wrote two JPEGs, one per exposure.
ReleaseMode2 read "Continuous - Speed/Advance Priority" in all six places.
SonyDateTime2 was the release time in UTC. FlashStatus was "No Flash
present", because prefire was off. SonyFNumber followed the lens: 3.8 at
16 mm (`0x13DB`), 4.0 at 18 mm, 4.5 at 23 mm, 5.0 at 28–29 mm and 5.7
at 35–50 mm.

ExifTool converts the lens code exactly. At 16 mm the lens code `0x13DB` is
f/3.8, which the body shows as F3.5. The setting's F3.5 request `0x13BD` is
f/3.7.

#### 20.16.2 Kit-lens optical slots (block 05 / 06 / 0x28)

The body's lens record (`0x436CF33C`, record 0x43D73BE8) takes the
block 05 fields as follows:

| Block 05 field | Record |
|---|---|
| field 0 | +0x1E0 |
| field 1 bits | +0x1E8..0x1EA |
| field 2 | +0x1EC..0x1F2 |
| field 3 | +0x1F4/0x1F6/0x1F7 |
| field 5: pl[30..31] | +0x1F8 |
| field 5: slot A | +0x1FA..0x1FF |
| field 5: slot B | +0x200..0x205 |
| field 5: pl[44..52] | +0x206..0x20E |
| field 0B: pl[77..80] | +0x20F..0x212 |
| slot C | +0x213 |
| slot D | +0x219 |
| field 0E: pl[95] | +0x22B |
| fields 0F, 10, 11 | +0x21F, +0x225, +0x228 |

The Exif evidence from the earlier files fixes what the rows become. The
public decoder of the A7 IV (12-bit outermost point, deltas subtracted
inward, signed exponent nibble) reproduces the MakerNote exactly:

| Row | MakerNote |
|---|---|
| slot A | VignettingCorrParams |
| row 0x15 | DistortionCorrParams |
| rows 0x16 / 0x17 | the two halves of ChromaticAberrationCorrParams |

The SEL2870 template sends only row 0x17. That is why the first half of
the CA parameters and all of the distortion parameters were zero before.

**Model (`-global a5k-lens.optics=on`, default off).** It sends the public
SELP1650 16 mm capture:

- Block 05:
  - slot A `a0 ea 70 49 1e 0f`;
  - slot B alternating type 0 `14 0a e0 fe 18 04` and type 1 `e1 b9 12 a6 e1 f6`;
  - slots C/D from a row table (0x13..0x17), chosen by the body's 2F request
    in the Info1 frames and echoed two cycles later in pl[77..78]. Before any
    request the lens sends `00 00` and then its own `13 14`;
  - pl[80] from the 14-entry lookup on pl[78];
  - pl[5] = 0x1E, pl[22] = 0x98, pl[28..29] = 0x0100 (0.25 m),
    pl[30..31] = 0 and pl[95] = 0x11;
  - the first focal word pl[24..25] = focal × 33/32 (165 at 16 mm [V];
    the scale elsewhere [H]; the SEL55210 public values 552 @55 / 2032 @210
    show that the ratio is not constant).
- Block 06: pl[15..19] = `14 47 47 eb 08`, pl[24] = 0x27 and
  pl[26..27] = 510.
- Block 0x28: the distance fields and slots A/B (type 0).
- Block 01 declares 2F.

The focus fields stay the AF model's. Every focal length uses the 16 mm
rows [H], because only those are public.

Result (runs C, D, E, F; every JPEG at every focal length):

| Tag | Value | Public decode |
|---|---|---|
| VignettingCorrParams | 0 64 256 640 1216 1920 3136 5120 7808 11072 14976 | 0 256 1216 3136 7808 14976 at the even points |
| DistortionCorrParams | 80 −8 −144 −296 −504 −728 −1000 −1272 −1568 −1856 −2160 | 80 −144 −504 −1000 −1568 −2160 (row 0x15) |
| ChromaticAberrationCorrParams | 96 16 −8 40 144 312 552 872 1224 1592 1944, then 1288 1384 1384 1288 1096 768 424 216 −32 −408 −1040 | rows 0x16 and 0x17 |

So the body files all three requested rows (0x15, 0x16, 0x17) through the
2F echo. The odd points are the body's own cubic interpolation.

**The meanings that remain unknown** are pl[5], pl[22] bits 0–5, pl[95],
block 06 pl[15..19], pl[24] and pl[26..27], slot B type 1, and the
first-focal-word consumer. No reader of the first focal word was found:
the decompile's function boundaries are unreliable around `0x436BF270`.
Exif FocalLength followed the second word.

#### 20.16.3 Open aperture between 16 and 50 mm

The published review reads these 1/3-stop maximum apertures in the kit
lens's Exif: 16–17 mm f/3.5, 18–22 mm f/4.0, 23–28 mm f/4.5, 29–34 mm
f/5.0 and 35–50 mm f/5.6. The SELP1650 has no public intermediate Av code.

`lens_av_open()` now goes through the knots 160 → `0x13DB`, 180 → `0x1401`,
230 → `0x1456`, 290 → `0x14AB`, 350 → `0x1501` and 500 → `0x150B`. Between
the knots it is log2 in the focal length. The knots are one code above
each 1/3-stop grid value at the first focal length of its range [H: that
the body floors the code to the grid]. The curve applies only with
`zoom=on` or `power-zoom=on`. At the 16 mm default the code is unchanged.
The zoom cam (focal → position) stays linear [H].

**The body does not take its open F from this code.** In three sweeps the
lens reported the curve, and SonyFNumber (micro) showed it:

- C: P, `zoom=on`, qom-set;
- D: M with F3.5, `power-zoom` and `lens-id`;
- E: P, driven by the T lever through 1E.

Even so, Exif FNumber, MaxApertureValue and the half-press OSD stayed F3.5
at every focal length below the tele end. They read F5.6 only at exactly
50.0 mm. Run F: 49.5 and 49.9 mm gave 3.5, and 50.0 gave 5.6.

So the body uses the wide or tele value of the lens description and makes
an equality test with the tele end. It ignores the block 05 Av words for
this purpose. Block 05 pl[44..57] (the second aperture encoding) is zero on
every native lens. The field that carries the intermediate open aperture on
a real lens is not identified. The §20.15 "F4.5 halfway" was a program
choice at metering 80, not the open aperture.

The P program does see the light loss, because the iris transmission uses
the reported code. Tv lengthened from 1/60 at 16 mm to 1/4 at 35 mm at the
same scene.

#### 20.16.4 Low-light AE

Traces of the live loop (`cxd_p2s_exposure`, `cxd_opd_live`, stock P,
`live-metering` N set at run time, `x-exposure-latency` 2 unless noted)
showed the following:

- **The sensor timing unit is one engine V (1/60 s).** Packets came every
  33 ms with register 0x02 = 1 and every 67 ms with 0x02 = 3. The frame is
  therefore (0x02 + 1) V. This corrects the "1/30 s units" of §20.12. The
  exposure formula is unchanged, because it counts in units.
- **The loop settles in many regimes.**

  | N | Frame (0x02) | Integration | Gain | Result |
  |---|---|---|---|---|
  | 10 | 1 | 286 lines (0.51 V) | `0xD3E` | settled |
  | 3 | 1 | full V | `0xDFF` | settled |
  | 1 | 3 | 2.9 V | `0xDFF` | settled, OSD steady at 1.3 s |

  The old "does not settle below 1/8 s" is wrong as a limit.
- **It hunts when the needed exposure falls between two of the body's
  sensor steps while the gain is pinned at `0xDFF`.**
  - At N = 2 the body alternated 1 V and 2 V within a 2-V frame, with one
    packet of 1.43 V between them. The centre level read 13.98 and 27.98.
  - At N = 4 and N = 5 the body alternated 0.51 V and 1 V.
  - The body never lowered the gain on the upper step.
  - The half-cycle grew with the modelled latency: about 3, 5, 6, 9 and
    12 packets for latency 0, 1, 2, 3 and 5. This is a delayed relay
    between quantised exposures.
  - The OPD levels (14–35) are far from the model's caps (16383 per cell,
    second sum 0x1FFFF ≈ level 153), so the OPD range is not the cause.
- No latency value removes it. The likely model gap is in the exposure the
  model infers from the sensor registers (register 0x04 and the gain law are
  inferred, §20.12), or in an OPD statistic the body uses once the gain is
  at its limit. The AE source (`b1_AutoExpose_Req`) is still not reached
  (imaging/0009 §1.1). Not fixed.

#### 20.16.5 Default output and guarded CFW

**Default off (runs H1/H2).** Base binary `5be016b` against the new one,
default §20 fixture, 16 mm, P, N = 80, three releases (6 JPEGs) each. A
full ExifTool dump (`-a -u -G1`) without the time, count and file lines
gave this:

- Four JPEGs were identical (289 tags).
- The other two differed only in BrightnessValue (6.673 against 6.697) and
  the MeterInfo rows. That is the live-loop state at the release time.
  Releases are timed by host sleeps.
- No lens, CaptureDataComm or exposure tag changed.

**Guarded Card CFW (run G).** The card was built from outer `HEAD` `e6fe471` with the SDK
g++ 4.6 and `mkcard.py --no-usbx`: UI `a5kinproc.so` `861cb476…`, resync
`a5kresync.so` `b664de66…`, with EMUNAND.KO, BKRELOAD.KO and A5KSTORE MD5
equal to run G3 of §20.15. The fixture was `zoom`, `power-zoom`,
`lens-id=32793`, `optics=on` and `ca-exposure-data=on`.

- The launcher returned 0. The guard reported `state=UP sub=-`, and the
  UI logged "uicore UI running".
- Under our UI, T, Shift+T and Shift+W drove the lens 16 → 26.6 → 50 →
  16 mm. Our exposure scale showed F5.6 as the open end at 50 mm.
- One release at 16 mm wrote two JPEGs (F6.3 1/160) with the same optical
  parameters as the stock runs and ShutterCount 1 and 2.
- The NAND SHA-256 was `ad5bad7a…62463c8b` at pre-launch, guard-up, after
  the zoom, at suspend and after quit, all identical.

Evidence is in `packages/emulator/state/recovery/lens-optics.GQRFwW/`:

- C, D, E, F: focal sweeps, Exif audits and half-press sheets;
- H1, H2: the default comparison;
- G: the guarded session.

The AE runs A and B were not kept, so their trace numbers are only in
this section. The NAND images, card images, ARW files and qemu logs were
deleted, and one JPEG is kept per run.

Open:
- The field that gives the body the open aperture between the zoom ends
  (Exif FNumber and MaxApertureValue).
- The CaptureDataComm sources for the shutter words, serial, battery
  (0x9406) and the EC feedback bytes +0x17..+0x1F.
- The SELP1650 rows at focal lengths other than 16 mm, the first-focal-word
  scale and the zoom cam curve.
- AE hunting between sensor steps at pinned gain: the meaning of register
  0x04 and the gain law, or the body's limit-gain statistic.

### 20.17 Open aperture source and the AE step ladder (2026-12-23)

Follows the two open items of 20.16.3 and 20.16.4. Static work used the
av-cam 1.10 decompile, objdump and IDA 9.4 (Hex-Rays). Dynamic work used the
QEMU gdbstub on a stock VM (hardware breakpoints and watchpoints; the
av-cam virtual addresses equal the kernel map, so watchpoints on av-cam data
work as is). Inner branch `eng-open-av-ae` from `sony-a5000-integ-20261222`
at `6232b13`:

| Commit | Change |
|---|---|
| `b625ddb` | a5k-lens: opt-in `open-av-05`, the zoom's open stop in the block 05 aperture descriptor |

Binary `qemu-system-arm` SHA-256 `111c0680…16fd842979`. Runs D, E and F
used `584ff7d9…a5a927cafc`, the same code before a comment-only change. Default behaviour is unchanged: the new bytes are
written only with `open-av-05=on` and `zoom` (or `power-zoom`).

#### 20.17.1 Where the open F-number comes from

Memory diffs of a stock VM at 16, 35, 35.1 and 50 mm (P, `zoom=on`,
`lens-id=32793`) found the open F × 100 (350, then 560 only at 50 mm) in a
lens-state record. A write watchpoint on it stopped in `43788560` at
`43789C6E`. The value is

```
F×100 = table(open Av)            table 43B4AAFA, via 437855A4 / 43785DC8
        replaced by the wide F of block 08 if focal <= wide end
        replaced by the tele F of block 08 if focal >= tele end (43A5F808)
```

The ends are the BCD bytes of block 08 (pl[20] wide, pl[21] tele; record
+0x542 / +0x544 = 350 / 560 next to the wide / tele / current focal words at
+0x568 / +0x56A / +0x566). That is the "equality with the tele end" of
20.16.3. Exif MaxApertureValue is copied from the same chain (capture
record +0x1184 from the engine context +0x2C38).

The open Av comes from `436C63BC`. It switches on a mode word that the image
initialises to 2 on this body (`436D750C` returns it, `436C7CA4` installs
it). Modes 0 and 1 interpolate a 33-point zoom-indexed Av table
(`436C6464`, `43A4B860`); in mode 2 `436C6464` returns 0 and `436C63BC`
returns the u16 at pl[0..1] of the body's copy of block 08. That copy has
two writers:

- `436CE154`: the one memcpy from the lens record at lens start (block 08 is
  requested only by the start state machine `436B8B10`, through `436B89EC`
  in its states 0x15, 0x1E, 0x1F and the 0x2B confirmation);
- `436CE848`: every frame, pl[0..1] = `43A4C254`(block 05 pl[44]) and
  pl[2..3] = `43A4C254`(pl[52]), from the newest entry of the block 05 field
  ring. Only when `436CE2A4` holds: lens drive type 5, protocol version above
  3, and lens system 1. `43A4C254` is Av = 32 (v − 8) + 0x1000.

Drive type 5 is set by `436B4864` for the adapter class: block 07 pl[0]
class 2 with block 09 drive mode 1 (`436B7EF8`), or the block 0x2B
confirmation with pl[1] & 3 = 1. A native lens gets type 4 (`436B7E5C`).
The public captures have zero in block 05 pl[44..57] on all eight native
lenses, and fill it on Viltrox and TECHART adapters.

So on firmware 1.10 a native lens has no field that gives the open aperture
between the zoom ends. The body uses the block 08 open Av sent at lens
start, and the BCD wide and tele values at the two ends. The intermediate
open stops are reachable only on the adapter class. Whether the real a5000
shows F3.5 at 23 mm with the kit lens is not checked here (no device
access); the code path says it does, for the open-aperture fields.

#### 20.17.2 Model and runs

`open-av-05=on` fills block 05 pl[44] = pl[46] = pl[51] = v, pl[48] = 0xA0
and pl[52] = 0x50 (F22.6, the block 08 minimum), with
v = 8 + floor((open Av − 0x1000) / 32) from `lens_av_open()` (20.16.3).
The floor puts each knot on its 1/3-stop value: 23 mm v = 42, 35 mm v = 48.

| Run | Fixture | Drive type | Engine open F × 100 at 23 / 35 mm | Exif MaxApertureValue, OSD |
|---|---|---|---|---|
| E | native: `zoom`, `lens-id=32793`, `open-av-05`, N = 4 | 4 | 350 / 350 | F3.5 at 23 and 35 mm (JPEG FNumber 3.5) |
| D | adapter: `power-class=2`, `drive-mode=1`, + E's, N = 80 | 5 | 450 / 560 (block 08 copy `40 14` / `00 15`) | 16 mm 5.6, 29 mm 8.0, 35 and 50 mm 9.0 |
| F | as D, N = 4 | 5 | 450 / 560 | 23 mm F7.1, 35 mm F9.0 (OSD and Exif) |

- The native run confirms the static result: the bytes are ignored.
- On the adapter class the engine's open F follows the published curve
  (F4.5 at 23 mm, F5.6 at 35 mm). The OSD and Exif show 1.3 stops less light
  (F7.1 and F9.0) at every focal length. `436CE848` also computes an Av
  offset from a table (record +0x30 = 0x1A00 − 256 log2 x) and adapter
  limits; this term is not modelled.
- The adapter fixture also wrote the second JPEG of each release with
  F1.1 and 1/4000 s, and SonyExposureTime "Bulb". It is a synthetic class
  (boot/0029), not the kit lens, so its Exif is not a reference.

`open-av-05` is therefore a diagnostic of the adapter path, not a fix for
the kit lens. The kit-lens fixture keeps F3.5 between the ends, which is
what the firmware's own code path gives.

#### 20.17.3 Sensor gain register and register 0x04

**Gain.** The per-frame register builder `436B0658` calls eight fillers and
then the sender `436AFF98`. `436B0180` writes the gain: reg 0x36 =
(v >> 2) & 0xFF and the low three bits of reg 0x37 = (v >> 10) & 7, from a
u16 v in the sensor-control record. Bit 3 of reg 0x37 is kept, and it was
set in every packet of these runs (0x37 = 0x09..0x0D). The 12-bit code the
model reads is therefore 0x800 | h, with h the 11-bit gain. The model's
4096 / (4096 − g) equals 2 × 2048 / (2048 − h) for every such code, which is
the usual 11-bit law with a ×2 stage on bit 11 [H]. Both readings give the
same gain for all observed codes, so the law is not the cause of the hunt.
The upper limit seen is h = 0x5FF (8× in total).

**Register 0x04.** In the hunt the body used only r06 = 276, 162 and 1 in a
1-V exposure and r06 = 323 in a 2-V one. With the model's formula
(0x02 + 1 − 0x04) × 562 − 0x06 lines these are 0.509, 0.712, 1.000, 1.425
and 2.000 V: a half-stop ladder (1/60, 1/45, 1/30, 1/20, 1/15 s). Any
offset in 0x04 or in the line unit would break the √2 ratios. This supports
0x04 = whole V units skipped and 562 lines per V. The model is unchanged.

#### 20.17.4 What the body does at the gain limit

- **Debug variable table.** av-cam has a table of 16-byte entries
  {name, size, 0, address} from `43EBF554` to `43EC0434` (239 entries).
  It gives `us_AgcCont` at `43DBACCA`, `us_HardwareAgcCont` at `43DBD186`
  and `AgcContStdBase` at `43DBACC8`.
- **Sampled at N = 10, 4, 3 and 2 (run C).** AgcCont − HardwareAgcCont was
  0x60 in every settled and hunting sample; only samples taken during a
  change differed. AgcCont drops as the scene darkens (0xDDA at N = 10,
  0xAEF at N = 4). In the hunt HardwareAgcCont toggled between 0x9A4..0x9B8
  and 0xA83..0xA9E, about 250 units per half stop. StdBase rose with the
  gain.
- **No fine term in a modelled register.** Twenty samples of campig, aif,
  idt, OPD, pyr and the second campig window during the N = 2 hunt varied
  only in the double-buffer toggles and the OPD descriptor addresses.
  Nothing followed AgcCont.
- **OPD reader.** A read watchpoint on the centre cell's second sum (bus
  `0x11D4A254`, physical alias `0x91D4A254`) stopped in a copy loop at
  `4394AA08` that copies the result into two RAM buffers. The copy is read
  by `4378FF48`, which divides each sum by the count, halves it and fills the
  99-zone grid used by the metering.
- **Latency 0.** With `x-exposure-latency=0` the cycle was 2 V × 3 packets,
  1.425 V × 1, 1 V × 2–3, 1.425 V × 1, as in 20.16.4.

Levels in run B (one VM, N stepped 10, 4, 2, 1 about 10 s apart; centre
level of the `cxd_opd_live` trace):

| N | Sensor exposure | Centre level | Against 25.6 | Result |
|---|---|---|---|---|
| 10 | 0.438 V, gain 2.6 | 25.9 | 0 | settled |
| 4 | 0.509 V, gain 5.7 | 25.6 | 0 | settled |
| 2 | 0.509 / 0.712 / 1 V, gain 8 | 14.3 / 19.9 / 28.0 | −0.85 / −0.36 / +0.13 EV | hunt |
| 1 | 1 / 1.425 / 2 V, gain 8 | 14.0 / 20.0 / 28.0 | −0.87 / −0.36 / +0.13 EV | hunt, then below |
| 1 | 2.9 V in a 4-V frame, gain 8 | 20.3 | −0.33 EV | settled |

The level per unit of exposure halved twice in this run while N was
constant: between the N = 1 hunt and the settled N = 1 state, and in the
latency-0 repeat at N = 2, which gave the N = 1 numbers. A one-stop change
of the iris transmission would do this; it was not traced.

At the gain limit the body moves the live-view shutter only along the
half-stop ladder and keeps the sensor gain at its limit. It accepted
−0.33 EV in the 4-V frame, but left the +0.13 EV step and the −0.36 EV step
of the ladder. The numbers fit a target that falls once the gain is at its
limit, with a window that contains neither neighbouring step; they do not
prove it. Neither the time law nor the gain law of the model is wrong for
the codes seen, and no modelled register carries a term between the steps.
The remaining candidates are an unmodelled front-end gain that the OPD
sees, the iris step above, or a limit statistic of the body's metering. No
model change was made. The AE decision code is not reached yet: the `b1_`
names are trace descriptors (imaging/0009 §1.1), and the chain from
`4378FF48` to the gain word of the sensor-control record was not followed.

#### 20.17.5 Guarded CFW

Run G used the new binary with the property off. The card was built from
outer `HEAD` `1efda3e` with the SDK g++ 4.6 and `mkcard.py --no-usbx`: UI
`a5kinproc.so` `d07c7f08…c4efc898`, resync `a5kresync.so` `b664de66…2d06e137`
(as in 20.16.5), EMUNAND.KO MD5 `6b315e0f…`, BKRELOAD.KO `8a01c4ac…`,
A5KSTORE `5b335a1a…`. Fixture: `-M ca-exposure-data=on`, `zoom`,
`power-zoom`, `lens-id=32793`, `optics=on`.

- The launcher returned 0, the guard reported `state=UP sub=-`, and the UI
  logged "uicore UI running".
- T, Shift+T and Shift+W drove the lens 16 → 26.5 → 50 → 16 mm. The guard
  stayed `UP` after the zoom.
- One release at 16 mm wrote two JPEGs, F6.3 1/160, MaxApertureValue 3.5,
  ShutterCount 1 and 2, as in 20.16.5.
- The NAND SHA-256 was `963a4099…1a6682b0` at pre-launch, guard-up, after
  the zoom, at suspend and after quit, all identical.

Evidence is in `packages/emulator/state/recovery/open-av-ae.766gfe/`:
D, E, F (open-aperture runs: half-press sheets, JPEGs), C (`aevars1.txt`,
`regsamp1.txt`), G (guarded session), and the probe scripts in `tools/`
(`rsp.py` gdbstub client, `aevars.py`, `regsamp.py`). The NAND and card
images, the qemu logs, the memory dumps of the diff runs and the ARW files
were deleted.

Open:
- The adapter-class F offset of about 1.3 stops in the OSD and Exif with
  `open-av-05` (the `436CE848` table term).
- Whether a real a5000 with the kit lens reports F3.5 between the zoom ends
  in Exif and the OSD (device check; the firmware path says yes).
- The AE decision at the gain limit: the target and window once the gain is
  pinned, the one-stop changes of level per exposure in run B, and whether
  the OPD sees a front-end gain that the model lacks.

### 20.18 AE at the sensor-gain limit: the decision reached, no safe model fix (2026-12-23)

Follows the last open item of 20.17.5. Device-free: IDA 9.4 (Hex-Rays) on
the av-cam 1.10 image, plus a stock QEMU VM driven over HMP (guest 48361,
HMP 56361). Fresh inner worktree `eng-ae-settle` from
`sony-a5000-integ-20261222` at `8f4c874`; the binary is a clean rebuild of
`8f4c874` with **no source change**, `qemu-system-arm` SHA-256
`03f69150…b969ee17d4`. Fixture: `shoot-mode=p`, `cxd90014-aif.lv-source=bars`,
`a5k-lens` ekit at 16 mm F3.5, `cxd90014-opd.live-metering=N` set at run time.

#### 20.18.1 The AE module (static)

The live light-level loop that hunts is **not** the `0x4387xxxx`
"LightLvAdj" group: that group is the optical-black / startup calibration
(strings "OLC Sensor OPB..kenpa", "Target Val", "Check Val OK/NG"; its
`4387383C` splits a demand into IRIS+SHUT only). The per-frame AE is the
`0x437BE6A8 / 0x437BF358` group operating on the AE RAM struct at base
`0x43DBAC88`. `437BF358` calls `438321A0` (a per-frame double-buffer copy of
the AE sub-structs, `4394A9D0` = memcpy), then `438276CC`, which binds AE
sub-objects and dispatches the compute through method pointers
(`43A828B8` and the `43A82xxx` methods). The metering marshaller the OPD
result feeds is `4378FF48` (callers `43780DD8`): it divides each zone's
second sum by its count (`4355C3A8`), halves it (`>>1`) and fills the
99-zone grid the AE reads. As in 20.17 the final raise/lower arithmetic is
behind the method-pointer dispatch and the AE struct is reached only through
a base pointer, so the decision expression is not statically reachable; it
was instead read at run time through the av-cam debug-variable table
(`AgcCont` `43DBACCA`, `HwAgc` `43DBD186`, `Iris` `43DBAC92`, `AeStbl`
`43DBC9BC`, `NextShut` `43DBC9C0`, `StdBase` `43DBACC8`).

#### 20.18.2 The decision, observed

The body compares the metered OPD centre level to a fixed target ≈ **25.6**
(the `cxd_opd_live` centre level x100 settles at 2560 / 2558 / 2561 for
N = 80 / 20 / 8). It splits the needed exposure into a **coarse sensor
shutter on the half-stop ladder** and a **fine sensor analog gain**:

| N | sensor gain code | gain | centre level | behaviour |
|---|---|---|---|---|
| 320 | `0x9d8` | 2.60× | 29.6 → 25.6 | settles |
| 80 | `0xa82` | 2.91× | 25.60 | settles |
| 20 | `0xa6b` | 2.90× | 25.58 | settles |
| 8 | `0xdc5` | 7.17× | 25.61 | settles (gain fine-trimmed off a round value) |
| 5 | `0xdff` | 8.0× (pinned) | 17.8 | **hunts** |
| 4 | `0xdff` | 8.0× (pinned) | — | **hunts** |
| 2 | `0xdff` | 8.0× (pinned) | 13.98 / 19.96 / 27.98 | **hunts** |

Where the analog gain has headroom (N ≥ 8) the body trims the gain to a
non-round code (`0xdc5` = 7.17×) and lands the level exactly on target;
`AeStbl` sets. Once the scene is dark enough that the gain reaches its
ceiling **`0xdff` (8×, the firmware's own AGC maximum)**, the body pins the
gain, keeps the iris wide (`Iris` = `0x13bd`, F3.5) and can only move the
**shutter**, which it quantises to the √2 ladder. At N = 2 the two
bracketing steps are 2.0 V (`0x04`=0,`0x06`=1 → level 27.98, +0.13 EV) and
1.425 V (`0x06`=323 → 19.96, −0.36 EV); the level that hits target (≈ 14.6,
between the steps) needs a sub-half-stop trim that only the gain could give.
With the gain pinned, neither step is accepted, `AeStbl` never sets, and the
loop relays between the steps.

The body **does** keep computing the finer gain it wants: `HwAgc` oscillates
`0x09a6..0x0a99` (`AgcCont` = `HwAgc` + `0x60` throughout) in step with the
shutter toggle. But that gain change is **applied in engine firmware, not in
any modelled hardware**:

- The full sensor payload during the hunt varies only in the shutter
  registers `0x04`/`0x06`/`0x07`; the gain registers are pinned
  (`0x36`=`0xff`, `0x37`=`0x0d` → code `0xdff`; `0x3b`=`0x04`,
  `0x3e`=`0x3f`=`0x00`). No digital-gain sensor register moves.
- The OPD descriptor is only double-buffered (two addresses, identical zone
  layout); **no descriptor field tracks `HwAgc`**.
- 20.17.4 already found nothing in campig/aif/idt/opd/pyr follows `AgcCont`.
- The hunt is **latency-independent**: `x-exposure-latency` 0,1,2,3,4,6 all
  give the identical three-step relay (7970/11380/15955, exposure x1000),
  re-confirming 20.16.4.

#### 20.18.3 What the model lacks, and why no safe fix was made

The body's sub-half-stop fine trim at the gain limit is a gain the modelled
hardware never receives. Of the three candidates of 20.17:

- **Iris** — ruled out here: the iris is pinned wide (F3.5) through the whole
  hunt, so iris transmission is not the trim in this fixture. (The one-stop
  level change of 20.17.4 run B did not recur; it belonged to the adapter /
  `open-av-05` path, not the kit lens.)
- **A front-end / digital gain** — the body does apply one, but `AgcCont` and
  `HwAgc` *decrease* as the scene darkens (they track metered brightness,
  not a gain demand) and do not linearly encode an applicable gain at the
  limit. Extrapolating the unpinned law (≈ 257 `AgcCont` units per stop,
  from N = 320…8) to the pinned `AgcCont` would demand 40×+ gain, i.e. gross
  overexposure, against the observed ≈ 0.5-stop shortfall at N = 5. So no
  faithful term reconstructs the trim from the signals the model can see.
- **An OPD statistic** — the 99-zone second sums are a clean linear function
  of the sent exposure (15.955 → 27.98, 11.380 → 19.96, ratio = exposure
  ratio), so no limit-only statistic is being mis-fed.

Because the fine-trim gain is applied in engine firmware with **no hardware
carrier** (confirmed by full payload capture, descriptor dump, and the
20.17.4 block sweep), the only run-time source is the firmware's own
`AgcCont`/`HwAgc`. Reading a firmware variable into a hardware model
violates "model the hardware, not the firmware" (AI_WORKFLOW §1–3), is
firmware-version-specific, and — as shown above — those variables do not
even encode an applicable gain at the limit. The alternative, a blanket
rescale of `opd_level`, would move the already-correct settled points
(N ≥ 8 land exactly on target, matching the 20.12 brightness calibration)
and corrupt the default. **No safe, hardware-faithful fix exists with the
information available, so the default was left byte-identical (no change to
`cxd90014_opd.c` / `cxd90014_p2s.c` / `cxd90014_aif.c`).**

The remaining possibility is that the hunt is **faithful firmware behaviour**:
the unmodified AE, at the gain/iris limit with a quantised sensor shutter,
relays across the half-stop ladder because its fine-trim control (gain) is
exhausted. The model is correct wherever it is testable (it settles exactly
on target whenever the gain is off its ceiling). A device check would settle
whether a real a5000 also breathes at these in-between low-light brightnesses.

#### 20.18.4 Build / commit / verification / cleanup

- Inner worktree `eng-ae-settle` at `8f4c874`; **no inner commit** (no source
  change). Binary SHA-256 `03f69150…b969ee17d4`.
- Verification table: 20.18.2 (settle N = 320/80/20/8, hunt N = 5/4/2),
  latency sweep in 20.18.2 (all hunt).
- Guarded Card CFW session **not run**: the binary is behaviourally identical
  to the base (no source change), and 20.17.5 validated an equivalent
  binary's CFW brick-safety (NAND SHA-256 stable at guard-up / zoom /
  suspend / quit) earlier the same day.
- Evidence kept in `packages/emulator/state/recovery/eng-ae-settle.*/`
  (`hunt-N2.txt`, the sample scripts and probes); the inner worktree, the
  disposable NAND and the QEMU binary were removed.

Open:
- The develop digital-gain path as the faithful fix: the DCV/YC job logs
  `AgcCont` and programmes the ISP through the SA (`cxd90014-sa`) param-block
  DMA; if the develop digital gain lands in a guest-memory param-block the
  OPD could read, that would let the metered level follow the body's
  limit-regime gain without touching firmware internals. Needs tracing
  DCV `job_YC_SetParam` → SA write.
- A real-device check of low-light P-mode AE stability at the in-between
  brightnesses (N = 2/4/5 equivalents).

### 20.19 Power-zoom fields decoded device-free: block 07 bounds, 0x40DD, digital zoom, the 1E reply, the cam curve (2026-12-24)

Static follow-up to the five open items of §20.15, done entirely on
av-cam (lens2 IDB, base `0x43541000`) with no device access. The result
is documentation: every number the §20.15 model would need beyond what it
already has is held by the lens or decided in the UI layer that runs
inside the guest, not by anything the body firmware statically stores. No
model change was made; the default stays byte-identical and no inner
worktree or commit was created (see "Decision" below).

**Speed computation — block 07 pl[19..22].** The lever tick
`0x436D7284` builds the 1E speed word exactly as §20.15 hypothesised:

- lever-struct direction byte (+0): 1 = tele (target `0xFFFF`), 2 = wide
  (target 0), 0 = stop;
- it reads a descriptor whose u16 LE at `+0x35` (block 07 pl[19..20]) is
  the **upper** bound and the u16 LE at `+0x37` (pl[21..22]) the
  **lower** bound;
- `speed = lower + (upper − lower) × level / 7`, where `level` = lever
  struct byte `+1` (0..7) and `/7` is an unsigned round-division
  (`0x4355C620`, a plain `a/b` with a div-by-zero trap);
- the word leaves through `0x436BC528` as `1E | target.lo target.hi |
  speed.lo speed.hi` (A = 5), confirming the 5-byte A block and LE order.

DEVICE-FREE DECODED: the encoding (two u16 LE at +0x35 / +0x37), the
semantics (max / min of the raw 1E speed word) and the units (the word is
the 1E operand itself, interpolated linearly by the lever level).
RESIDUAL — NEEDS LENS: the actual numeric upper/lower values. They arrive
only in the lens's block-07 UART reply; av-cam holds no default and no
fallback (if the lens reports 0/0 the speed is 0 and the zoom never
moves), so the §20.15 placeholders `0x0100` / `0x0040` stay a guess that
only a live SELP1650 block 07 can fix.

**0x40DD zoom-speed override.** Dispatch table `0x43EB06B0` holds
`{0x40DD, 0x43760FE4, 0}` (12-byte stride). Handler `0x43760FE4` parses
the av-cam message as: byte 8 = select, bytes 9..12 = numerator (u32 LE),
bytes 13..16 = denominator (u32 LE), stored at the lever block `+0x384 /
+0x388 / +0x38C`. When the lever struct's speed-type byte `+0x84` is
non-zero the tick uses `speed = lower + (upper − lower) × num/den` (via
`+0x88 / +0x8C`) in place of the `level/7` lever fraction. So 0x40DD is a
rational override that picks any point between the block-07 bounds. The
companion `0x40DC` (handler `0x43760FD0`, `{0x40DC, 0x43760FD0, 0}`)
stores a single byte that, per §20.15, forces direction/speed 0 = optical
stop. This upgrades §20.15's `[H]` to confirmed at the payload level.
DEVICE-FREE DECODED: payload layout, storage offsets and the effect on
the 1E speed word. RESIDUAL (not a lens): which menu item emits 0x40DD and
with what num/den — that choice is in the UI layer (libObj / viewUnified2),
decodable but in another binary; it needs no lens.

**Digital zoom — "D range above 2×".** av-cam carries the digital
enlargement as a rational — `recInfo/camInfo.digitalZoomRatioNumerator`
and `…Denominator` with a validity flag (loggers `0x435EAB4C`,
`0x435EB600`) — and applies it as the imaging crop. It imposes no 2× / 4×
clamp of its own; the ratio arrives already clamped. The step table and
the Clear-Image (C) vs Digital (D) vs Smart-Zoom boundary are decided in
the UI binary before the ratio is sent. That logic is entirely body-side
and runs inside the guest, so the emulator already reproduces it faithfully
whenever real firmware runs (§20.15 run F observed C ×1.2…×1.9 then D,
Exif DigitalZoomRatio 1 → 1.3125 = 21/16 → 1.875 = 30/16 live).
DEVICE-FREE DECODED: the av-cam ratio plumbing and that the clamp is
upstream of av-cam. RESIDUAL (not a lens): the exact step list above 2×
and the C/D/Smart boundary table — device-free in principle but resident
in `viewUnified2.so` / libObj; this session's viewUnified2 IDB failed to
initialise (IDA "init as library" error 4) so the table was not dumped. It
needs no lens and does not touch the lens model.

**The 1E reply.** The command table's "answered" setter `0x436BC58C` is
reached only with 29 (0x1D) and 31 (0x1F) — callers `0x436BD258`,
`0x436BDAEC`, `0x436BE308`; it is never called with 30 (0x1E). So the body
never registers or parses a lens answer to the zoom-drive command. The
lens still returns the block table B = 2 block for 0x1E, but the body
consumes nothing from it — it tracks the zoom through the focal/position
words of blocks 05 / 06 / 0x28 (the `0x436BE8AC` end-check reads the
block-05 second focal word), not through a 1E reply. DEVICE-FREE DECODED:
the body side of the exchange — the 1E answer is structurally a 2-byte
block that is received and discarded, so the §20.15 model's `1E 00` stop
reply is already as faithful as the body requires. RESIDUAL — NEEDS LENS:
the real 2-byte value, but it is immaterial because no body code reads it.

**Cam curve and travel time.** av-cam holds NO SELP1650 focal↔position
cam-curve table and NO zoom travel-time or zoom-timeout constant: no such
string, table or timer was found, §20.16.2 already recorded "no reader of
the first focal word", and Exif FocalLength follows the lens's reported
second focal word pl[26..27]. The body streams 1E every V and stops when
the lens-reported focal/position word reaches the block-08 wide/tele end;
there is no body-side clock for the sweep. DEVICE-FREE DECODED (negative
result): the curve and the travel time are simply not in the firmware.
RESIDUAL — NEEDS LENS: both are physical properties of the SELP1650
(optics + encoder + motor), reported or observed only over the live UART;
the §20.15 "linear 16..50 mm" and the "1.6 s / 6.4 s / 4.5 s" sweep times
remain model choices that only a physical lens can replace.

**Decision: no model change.** Every residual above is lens-side, or
UI-side running in the guest; nothing the body firmware statically holds
contradicts or can tighten the §20.15 model, and the one formula the model
implements (`level/7`) is now confirmed exact. Per the task rule, a decode
that yields only documentation makes no code change: the emulator
power-zoom model, the QEMU overlay and the default output are untouched and
byte-identical; no `eng-zoom-fields` worktree, build or commit was
created.

Evidence (this session, device-free): IDA Hex-Rays decompiles of
`0x436D7284`, `0x436BE8AC`, `0x436BC528`, `0x43760FE4` / `0x43760FD0`,
`0x436BC58C` (+ its three callers), `0x4355C620` / `0x4355C3A8`, and the
dispatch table dump at `0x43EB06B0`, all on the lens2 av-cam IDB. No
emulator run was needed because no model changed.

### 20.20 CaptureDataComm fields and SELP1650 optics decoded device-free: shutter/serial/battery passthrough, the EC feedback sink, the 16 mm-only rows, the focal-word scales (2026-12-24)

Static follow-up to the CaptureDataComm and SELP1650 open items of §20.16
(the "shutter words, serial, battery 0x9406, EC feedback +0x17..+0x1F" and
"optical rows beyond 16 mm, the first-focal-word scale" lines), done
entirely on av-cam (base `0x43541000`) with no device access. Earlier
passes marked these "needs a device" without first checking whether the
body firmware's field **encoding, offsets and scales**, and any
**on-firmware optical table**, are statically decodable. They are. The
result is that the *layout* of every field is now decoded device-free, and
each *residual* is pinned to its true source — the micro co-processor
(shutter/serial/battery), the live lens (optical rows), or nothing at all
(the EC feedback has no observable output). No model change was made; the
default stays byte-identical, and no inner worktree, build or commit was
created (see "Decision").

Public references used (device-free, fair): the ExifTool Sony tag tables
(Tag9050a, Tag9406) at exiftool.org and the SELP1650 / E-mount protocol
notes already cited in §20.16. The working IDB was a copy of the lv2
pristine av-cam IDB; the `emu\boot_avcam.bin.i64` database is corrupt this
session (IDA "Database initialization failed with error 4" — "Database is
empty"), the same class of failure §20.19 hit on the viewUnified2 IDB.

#### 20.20.1 CaptureDataComm is a verbatim micro passthrough (shutter, serial, battery)

The three MakerNote sinks that draw from the 0x608-byte CaptureDataComm
payload (stored at ctx+0x30, §20.16.1) are now decompiled in full, and
each is a byte copy with **no transform** on the body side:

| Sink | av-cam reader | Source in payload | Decoded getter(s) |
|---|---|---|---|
| MakerNote 0x9050 bytes 0..0xFF | `0x43A7D228` | `payload + 0x50`, 256 bytes | offset `0x43A3DC2A` → `0x50` |
| MakerNote 0x9406 | `0x43A91560` (thunk `0x43A859A0`) | fixed byte `0x02`, then `payload + 0x20`, `0x30` bytes | offset `0x43A3DC22` → `0x20`, length `0x43A3DC26` → `0x30` |
| av-cam's own 0x9050 part | — | begins at `0x9050 + 0x100` | `0x43A5FF6E` returns base `+ 0x100` |

So `0x43A91560` writes `dest[0] = 2` then `memcpy(dest+1, payload+0x20,
0x30)`, gated by the Sony record selector (`0x9406` present when the
micro's record-format bytes match, i.e. ExifTool Tag9406 byte 0 = 1/2 and
byte 2 = 2/3 — both set by the micro, not av-cam). `0x43A7D228` is a plain
`memcpy(0x9050, payload+0x50, 256)`. av-cam's own writes start only at
`0x9050+0x100`. The micro's region `0x9050[0x00..0xFF]` — which holds the
shutter words (0x20), serial (0x7C), SonyExposureTime/FNumber,
ShutterCount, ReleaseMode2 and SonyDateTime2 — is therefore **never
written by av-cam**; the body relays it verbatim from the micro.

Per-field decode:

- **(a) Shutter words** — ExifTool Tag9050a **ShutterType**, offset 0x20,
  `int16u[3]`; `0 0 0` prints "Silent / Electronic". In the payload they
  sit at `payload + 0x50 + 0x20 = payload + 0x70`.
  DEVICE-FREE DECODED: the offset (`payload+0x70`) and the encoding (three
  `int16u`, public). RESIDUAL — NEEDS DEVICE: the real non-zero words. The
  a5000 has only a mechanical shutter (no silent/electronic mode), so a
  real file carries a non-zero mechanism code here, which the micro
  produces and which no public source documents. The §20.16 model leaves
  them zero, so ExifTool currently mislabels the shutter "Silent /
  Electronic"; filling it faithfully needs the words read from a real
  a5000 file or the micro.
- **(b) Serial** — ExifTool Tag9050a **InternalSerialNumber**, offset 0x7C,
  `int8u[4]`, at `payload + 0xCC`.
  DEVICE-FREE DECODED: offset and 4-byte encoding. RESIDUAL — NEEDS DEVICE:
  the per-unit value lives in micro NVM. It is also a personal/device value
  and is never to be fabricated or quoted.
- **(c) Battery 0x9406** — reader + layout fully decoded. Bytes 5/6/7/8 of
  the copied `0x30` are ExifTool Tag9406 **BatteryTemperature /
  BatteryLevelGrip1 / BatteryLevel / BatteryLevelGrip2** (`int8u`, raw, no
  conversion for this model).
  DEVICE-FREE DECODED: the reader `0x43A91560`, the fixed `0x02` version
  byte, the offset (`0x20`) and length (`0x30`), and the byte meanings
  (public). RESIDUAL — NEEDS DEVICE: the live ADC values and the raw→unit
  mapping both originate in the micro's battery monitor.

#### 20.20.2 The EC feedback sink +0x17..+0x1F (d)

The §20.16.1 bytes `+0x17` bits, `+0x18/+0x1A/+0x1C` u16, `+0x1E`, `+0x1F`
feed, through `0x4380CF44` (capture job stage 6, stages them to
`0x43E7222x` etc.), the builder `0x4380BDD0`. That builder assembles the
0x60-byte exposure-control (EC) record at `0x43DD9324` from the engine
capture context `byte_43E354B8` (`0x436C62FC`): 32 bytes from `ctx+0x3FA`,
a word run from `ctx+0x41A`, a 0/1/2 mode byte from `ctx+0x43A`/`+0x43B`,
plus `a1+0x292`, `a2`, `a3`. The record is consumed by `0x4380E9BC`,
`0x4380F578` and `0x4380E82C`, which build the per-frame EC message (ID
`0x29` = 41, param `0x473` = 1139) — including an 11-point curve stepping
the abscissa `0 → 15620` by `1420` with an ordinate read from
`ctx+0xB1E`, and a 19-entry threshold classifier in `0x4380F578`.

DEVICE-FREE DECODED: the field offsets (§20.16.1), the whole consumer
chain, and the message it ultimately drives (the body's next-frame
exposure control). RESIDUAL — NEEDS NOTHING (not a device): these bytes
have **no Exif/file output**; they are feedback for the body's own next
release, zero is accepted, and the §20.16 runs confirmed identical files
with the payload zero. The exact numeric meaning of each byte sits behind
the method-pointer AE dispatch that §20.18 already proved is not
statically reachable. So this item cannot and need not be filled — it is
the one open item that resolves to "no hardware needed, no fidelity gain".

#### 20.20.3 SELP1650 optics: no on-firmware table; the focal-word scales (e, f)

**No on-firmware focal-indexed optical table exists.** The 33-point
zoom-indexed aperture table of §20.17.1 is reached only in lens-drive
modes 0/1; on a native lens (mode 2) `0x436C6464` **returns 0** and
`0x43A4B860` is a generic linear-interpolation helper
(`a1 + (a2−a1)·a3/a4`), not a table. The vignetting / distortion / CA
arrays in the capture record are `memcpy`'d from lens-fed globals
(`0x43716C9C` / `0x43716CA8` / `0x43716CB4`, 400 / 400 / 64 bytes, into
capture-record `+0xBE` / `+0x24E` / `+0x3DE`) that the block 05 / 06
parser populates from the UART reply. So:

- **(e) Optical rows beyond 16 mm.** DEVICE-FREE DECODED: the row
  **structure and scale** (the A7 IV 12-bit-outermost / signed-exponent
  decoder, already validated in §20.16.2), and the firmware fact that no
  per-focal correction table is held — the rows arrive from the lens and
  are filed verbatim with the body's cubic odd-point interpolation.
  RESIDUAL — NEEDS LENS: the actual vignetting/distortion/CA coefficients
  at focal lengths other than 16 mm. Only the 16 mm rows are public; the
  body stores whatever the live SELP1650 sends, so other focal lengths
  need a real lens (or a public capture at each focal length). The §20.16
  `optics=on` fixture's "every focal length uses the 16 mm rows" stays a
  model choice until such data exists.
- **(f) First-focal-word scale.** The block 05 parser `0x436BEF58` stores
  the field-4 descriptor (which carries both focal words) into the array
  `dword_43D70970`. An xref sweep confirms `dword_43D70970` is written
  only by this parser region (`0x436BEAA4`, `0x436BEF04`, `0x436BEF58`)
  and is read only through its base pointer, never by an absolute offset
  into the first-focal-word slot — corroborating §20.16.2's "no reader of
  the first focal word". DEVICE-FREE DECODED: the **second** focal word
  (pl[26..27]) scale is tenths of a millimetre (160 = 16.0 mm, verified in
  §20.14), and it alone feeds Exif FocalLength and the SHD zoom-word path
  (`0x4387A940` interpolates the zoom word through a body table into the
  shading descriptor, which is the trivial 1×1×1×1 descriptor on the
  a5000). RESIDUAL — NEEDS LENS (but body-irrelevant): the **first**
  focal word's absolute scale is a lens-internal encoding with a
  non-constant ratio across lenses (165 @ 16 mm on the kit lens; the
  public SEL55210 shows 552 @ 55 mm and 2032 @ 210 mm). The body never
  decodes it, so it cannot be pinned device-free and does not affect the
  emulator's output.
- **(g) Zoom cam curve.** Already decoded as a negative result in §20.19:
  av-cam holds no focal↔position cam-curve table and no travel-time
  constant; both are physical properties of the SELP1650 reported only
  over the live UART. Nothing in this pass contradicts that.

#### 20.20.4 Decision: no model change

Every CaptureDataComm residual is a value produced by the micro
co-processor (shutter words, serial, battery ADC), which av-cam only
relays and which is not in the av-cam image; the EC feedback has no
observable output at all; and the SELP1650 residuals are lens-side.
None can be filled "faithfully" from anything the body firmware statically
holds, so per the task rule a decode that yields only documentation makes
no code change. (Independently, no `exiftool` or Python EXIF library is
available in this session — only `ffmpeg`/`ffprobe` under
`a5k-media-tools` — so a `ca-exposure-data` / `a5k-lens.optics` fill could
not have been ExifTool-verified even if one had been faithful.) The
emulator opt-ins, the QEMU overlay and the default output are untouched and
byte-identical; no `eng-capdata-fields` worktree, build or commit was
created, and the shared `packages/emulator/qemu` tree was not touched.

A future **non-fidelity** option, if ever wanted: `ca-exposure-data` could
synthesise a plausible 0x9406 battery record (gating byte `0x02`, a chosen
BatteryLevel) and a non-"Silent/Electronic" ShutterType, so ExifTool shows
populated fields — but the values would be invented, not modelled hardware,
so this pass deliberately leaves them zero.

Evidence (this session, device-free): IDA Hex-Rays decompiles of
`0x43A7D228`, `0x43A91560` / `0x43A859A0`, `0x43A3DC22` / `0x43A3DC26` /
`0x43A3DC2A`, `0x43A5FF6E`, `0x4380BDD0`, `0x4380E9BC`, `0x4380F578`,
`0x4380E82C`, `0x436CF33C`, `0x436BEF58`, `0x436C6464`, `0x43A4B860`,
`0x436CE848`, `0x437ACBF0`, `0x43828EC4`, `0x4387A940`, plus xref sweeps of
`dword_43D70970` and the capture record, all on a working copy of the lv2
pristine av-cam IDB. No emulator run was needed because no model changed.

### 20.21 Digital-zoom magnification table above 2× decoded device-free: the four ranges, the boundary params, and the Backup step/ratio defaults (2026-12-24)

Static follow-up to the TODO "UI Digital Zoom step table above 2×" residual
(the item §20.19 left pinned to "viewUnified2 / libObj, decodable but the IDB
failed to initialise"). Done entirely on the **local** decompiles
`packages/data/re/ida/libObj.so.c` and `viewUnified2.so.c` (plus their
`.names/.strings.tsv`), no device and no IDA session. The result confirms the
§20.19 architecture call: the magnification is a rational the guest computes
and clamps **before** it reaches av-cam; the emulator reproduces it faithfully
because it runs the real guest libObj + av-cam. No model change was made; the
default stays byte-identical and no inner worktree, build or commit was created
(see "Decision").

**The four zoom ranges are an engine-published enum, not a UI computation.**
The UI reads the current range from `PARAMID_EZOOM_EXT_STATE` (`0x9786`), whose
values are (strings `VALUEID_EZOOM_EXT_STATE_*`, mapped by libObj
`sub_3B7288`):

| Engine value | App enum | Range | OSD marker |
|---|---|---|---|
| `_OFF` (705) | 0 | optical only | focal length |
| `_SMART` (706) | 1 | Smart Zoom (crop, no interpolation) | — |
| `_SUPER_RESOLUTION` (707) | 2 | **Clear Image Zoom** (by-pixel super-resolution) | **"C"** |
| `_PRECISION` (708) | 3 | **Digital Zoom** | **"D"** |
| (other) | 4 | invalid | — |

A sibling `PARAMID_ZOOM_LIMIT_STATE` (`0x989D`, `VALUEID_ZOOM_LIMIT_{NA,WIDE,
TELE,WIDE_TELE}` = 930..933 → 0..3, `sub_3B720C`) reports which end the zoom is
pinned at. So the C/D/Smart boundary is decided engine-side and handed to the UI
as a state code; `viewUnified2` only renders it (`ACT_IconDigitalZoom`,
`ACT_LabelMagnification`, `GEN_BarZoom`, `PAS_DialZoom::setZoomPos`).

**The boundary magnifications are engine params, read into the libObj CmnView
zoom model** (notify handler `libObj.so+0x3BC1xx`, the one that logs
`"ZoomMagClearImageEnd:(new)"`):

| PARAMID | Model field | Meaning |
|---|---|---|
| `0x9530` ZOOM_RATE | +176 "Zoom Magnifycation" | current magnification (percent, 100 = 1.00×) |
| `0x9875` ZOOM_MAG_OPT_END | +192 | top of the optical range |
| `0x9876` ZOOM_MAG_SMART_END | +196 | top of Smart Zoom |
| `0x9877` ZOOM_MAG_CLEAR_IMAGE_END | +200 | top of Clear Image Zoom (≈ 2× for L) |
| `0x9878` ZOOM_MAG_MAX | +204 | digital-zoom ceiling for the current size |
| `0x9879` ZOOM_MAG_MIN | +208 | 1.00× |
| `0x995B` EZOOM_RATE | +216 | extended-zoom magnification |

So there is no static per-step ratio array in the UI; the engine streams the
current `ZOOM_RATE` and the four range ends, already resolved for the current
image size, and the UI reflects them.

**The step count and the absolute ceiling are Backup-driven.** libObj ObjEffect
`setInitZoomRatio` (`sub_12F850`, logger `[ObjEffect][ZOOM] setInitZoomRatio`)
reads `BKID_ZOOM_MAX_MAG_RATIO` (default **800** = 8.00×, the absolute ceiling
for the smallest recording size, Smart + Clear Image + Digital combined) and
`BKID_ZOOM_MAG_STEP_NUM` (default **16**). It then scales the usable step count
by an image-size factor — the Smart-Zoom extension, "smaller recording size →
more non-interpolated steps":

    usableSteps = (STEP_NUM + 1) · ((sqrt(f(size)·0.037 − 0.4785) + 0.05) / 0.0185) / 100

(`f(size)` = the rounding scaler `sub_A68270` of the recording-size code). The
3D-still path has its own `BKID_3D_ZOOM_*` twins (`setInitZoomRatio3D`,
`sub_12FA68`). The `[ObjEffect]check ZOOM Cancel (curMagRatio[%d],
zoomMagStep[%d / %d])` logger confirms the engine tracks a discrete
`zoomMagStep[cur / total]` index alongside the percent `curMagRatio`.

**Encoding.** The magnification reaches av-cam as the rational
`eZoomRatioNumer / eZoomRatioDenom` (§20.19; loggers at `libObj.so`
`.rodata 0xC4502E / 0xC4505B`), with **denominator 16** observed live (§20.15
run F). The libObj/UI percent is `round(ratio · 100)`; the 1/16 av-cam quantum
(0.0625×) is the finest step the Exif `DigitalZoomRatio` can express. The two
representations agree: 21/16 = 1.3125 → percent 131 → OSD "×1.3"; 30/16 = 1.875
→ percent 188 → "×1.9".

**The a5000 sensor sizes.** The Smart-Zoom factor is the crop ratio
`sqrt(fullPixels / recPixels)`: L (3:2, 20 M) ≈ 1.0× (no Smart Zoom), M ≈ 1.4×,
S ≈ 2.0×, matching Sony's published Smart Zoom figures and the image-size scale
in the formula above. Clear Image Zoom adds super-resolution to ≈ 2× (L), and
Digital Zoom continues to the `ZOOM_MAG_MAX` ceiling (≈ 4× for L, extending
toward the 8.00× `BKID_ZOOM_MAX_MAG_RATIO` for the smallest size, where Smart
+ Clear Image + Digital stack).

**Confirmed against the emulator's live steps.** §20.15 run F recorded the live
sequence `1 → 1.3125 (21/16) → 1.875 (30/16)` and the OSD "C ×1.2 … ×1.9". Both
non-unity values are **below** `ZOOM_MAG_CLEAR_IMAGE_END ≈ 32/16 = 2.0×`, i.e.
inside the `_SUPER_RESOLUTION` (Clear Image, "C") range — exactly as the OSD's
"C" marker showed, and consistent with run F's note that the "D" range above 2×
was not reached. The emulator produced these because it runs the real guest
libObj + av-cam; the imaging crop it applies is the guest's own pre-clamped
ratio.

**Decision: no model change.** The step table and the C/D/Smart boundaries are
resolved by the guest firmware at run time (libObj range enum + engine-published
boundary params + the Backup step/ratio defaults) and the emulator already
reproduces them faithfully; the clamp is upstream of the crop the emulator
applies. Per the task rule, a decode that yields only documentation makes no
code change: the QEMU overlay and the default output are untouched and
byte-identical; no `eng-zoom-pano` worktree, build or commit was created, and the
shared `packages/emulator/qemu` tree was not touched.

RESIDUAL (device-free, not a device need): the exact numeric per-image-size
list of `_PRECISION` (D-range) ratios above 2× (the numerator sequence the
engine clamps to) is computed inside the av-cam image (base `0x43541000`), which
this session did not disassemble; it needs the av-cam Ghidra database, **not** a
real camera, and does not affect the emulator (which runs that code).

Evidence (this session, device-free): grep/reads of `libObj.so.c`
(`sub_12F850`, `sub_12FA68`, the `0x3BC1xx` zoom-notify handler, `sub_3B7288`,
`sub_3B720C`, the `[ObjEffect]…ZOOM…` and `BKID_ZOOM_*` loggers) and
`viewUnified2.so.c` (the `ACT_*Zoom*` / `GEN_BarZoom` / `PAS_DialZoom` widgets,
`CmnViewModelWrpCameraZoom::zoomtrigger`), plus the `VALUEID_EZOOM_EXT_STATE_*`
and `VALUEID_ZOOM_LIMIT_*` string tables. No emulator run was needed because no
model changed.

### 20.22 The DCV/YC develop-gain carrier does not exist: §20.18 "no carrier" confirmed, not assumed (2026-12-24)

Pursues the first open item of §20.18.3: whether the DCV/YC develop job
carries the body's limit-regime fine-trim gain (`us_AgcCont` `43DBACCA` /
`us_HardwareAgcCont` `43DBD186`, diff `0x60`) into a **guest-memory param
block that the OPD metering could read** — i.e. a develop digital gain
programmed to the ISP through the `cxd90014-sa` param-block DMA. §20.18
reached its "no modellable hardware carrier" verdict **without** checking this
specific path; this section checks it, device-free (av-cam Ghidra decompile +
a stock emulator trace), and the verdict is now evidence-backed. **Outcome (b):
no readable carrier exists. No code change; default byte-identical; no inner
worktree, build or commit; the shared `packages/emulator/qemu` tree untouched.**

Fixture: stock integration binary `sony-a5000-integ-20261222` `a289d12`
(opt-ins off, default-byte-identical), guest 48361 / HMP 56361, `shoot-mode=p`,
`cxd90014-aif.lv-source=bars`, ekit at 16 mm F3.5, `cxd90014-opd.live-metering`
set at run time; the §20.17/§20.18 probes (`aevars.py`, `regsamp.py`,
`opddesc.py`) plus the SA-start trace and the `cxd90014-sa` param-block
LOG_UNIMP already carried in `a289d12` (`sa_observe_buf` / `sa_decode_request`,
inner `5ae5f85`/`bc55ea7` lineage).

#### 20.22.1 Static: the develop gain is real, but downstream of the OPD tap

- **The develop (DCV/YC) path has a digital gain.** `SHD::CalcRateBase`
  `0x4387c298` applies `out = clamp(base × digital_gain × user_wb_gain >> shift)`
  (Q8 gains), driven per channel by its caller (`0x4387c298` called eight times
  for the eight WB/shading channels). `SHD::CalcLensShdGainAdj` `0x4387d9b4`
  and the shading-gain builder `0x4387abc8` compute the per-zone develop gains.
  These are the recovered ARM-side develop formulas already unit-tested in
  `packages/emulator/tools/sa_procmodel/`.
- **But develop CONSUMES the OPD result; it is downstream.** The develop-param
  marshaller `437904F8` (RAW develop, memory note) and the OPD-result consumers
  (`439AC010`/`439ABE9C`/`439AC0C8`/`439AC034`, OpdFormat `437904f8` "ctx+0x1EC
  grid") **read** the OPD zone grid (sum/count) and feed the develop. OPD → develop,
  not develop → OPD. The OPD hardware builds its zone sums from the sensor/AIF
  raw path; the develop digital gain is applied after that tap.
- **The AgcCont→develop-gain linkage is behind the §20.18 indirect-dispatch
  wall.** As in §20.17.4/§20.18, the AE struct (`0x43DBAC88`, `AgcCont` at
  base+`0x42`) is reached only through a base pointer; there is no literal
  reference to `43DBACCA`/`43DBD186` anywhere in the image, so a static proof
  that AgcCont feeds `digital_gain_q8` is not reachable. This is moot for the
  carrier question, which turns on OPD-readability (below), not on the gain's
  provenance.

#### 20.22.2 Emulator trace: the SA param-block DMA never runs in the live-view loop

The N=2 hunt reproduced §20.18 exactly: sensor gain pinned `0xdff`, `AgcCont`
oscillating `0x0a02..0x0afd` / `HwAgc` `0x09a5..0x0a96` (diff `0x60`), `AeStbl`
never setting, and the OPD centre level tracking **only** the sensor exposure
(`cxd_opd_live`: exposure x1000 7970 → level 1398, 11380 → 1996, 15955 → 2798;
exact linearity), independent of the oscillating `HwAgc`.

Tracing the `cxd90014-sa` param-block DMA across the whole session:

- **Only 8 SA GO events in the entire log, all at boot** (log lines ≈203k of
  2.1M). **Zero SA starts during the live-view AE hunt.** The per-frame
  live-view develop is programmed through the campig/sif/p2s MMIO path
  (`0xF3000000`/`0xF3100000`/`0xF3002000`), not the SA mailbox. So the
  hypothesised DCV/YC → SA param-block develop-gain DMA **does not operate in
  the metering loop at all.**
- **The one SA param block is constant and in the engine carve-out.** All 8
  boot GOs are SA0, entry `0x1ec10600`, param block `@PA 0x90a1b000`
  `{ flag=0x1 size=0x8dd7f ptr=0x11cb0000 }`, cal word `0x11cb0100` — identical
  every time (a boot-time shading/defect table upload). It carries no
  AgcCont-tracking value, and `0x90a1b000` is in the carve-out
  (`0x8C800000..0xA0000000`), a different region from the OPD descriptor
  (`0x91d49xxx`) / result block; the OPD hardware reads its own descriptor and
  writes zone sums — it does not read the SA param block.
- **No MMIO word tracks the `HwAgc` oscillation.** A full `regsamp` sweep
  (`0xF3000000`/`0xF3002000`/`0xF3020000`/`0xF3030000`/`0xF3040000`/`0xF3100000`/
  `0xF3041000`) during the hunt found the only varying words to be the sensor
  shutter/frame register (`3↔2` frame length, `803↔802` control — the exposure
  the OPD already follows) and double-buffer **addresses**; none held a numeric
  gain following `HwAgc`'s `0x9xx↔0xaxx` ~250-unit swing. (Reconfirms §20.17.4's
  campig/aif/idt/opd/pyr sweep.)
- **The OPD descriptor carries no HwAgc field.** `opddesc.py` across the hunt
  showed the descriptor double-buffered (addresses `0x91d49e80`/`0x91d49f00`
  toggling) with the zone geometry (column/row boundaries) constant between
  buffers; no descriptor word tracks `HwAgc`. (Reconfirms §20.18.2.)

#### 20.22.3 Conclusion

A develop digital gain **does** exist and **does** land in guest memory (the SA
param block in the carve-out, and the campig develop registers), so the first
half of the §20.18 hypothesis is literally true. But it fails the carrier test
on every count the OPD would need:

1. the SA param-block DMA runs only at boot, with a constant block — it never
   carries the per-frame oscillating fine-trim gain;
2. the develop gain is applied **downstream** of the OPD tap (develop consumes
   the OPD grid; the OPD level is empirically linear in sensor exposure only,
   not in `HwAgc`);
3. the develop param block lives in a carve-out region the OPD hardware does
   not read (the OPD reads its descriptor + writes zone sums at `0x91d4xxxx`);
4. no modelled MMIO develop register follows `HwAgc`.

So the OPD cannot sample the develop digital gain. **§20.18's "no modellable
hardware carrier" is now a confirmed negative, not an assumption:** the one
path §20.18 left unchecked (DCV/YC → `cxd90014-sa` param-block DMA) is closed.
The sub-half-stop fine trim at the 8× AGC ceiling is applied inside engine/SA
firmware with no guest-readable carrier the OPD metering could follow, so the
AE relays across the half-stop shutter ladder as faithful firmware behaviour.
No hardware-faithful model fix exists; the model is left byte-identical, and
whether a real a5000 also breathes at these in-between low-light brightnesses
remains the only open item (device check).

Evidence (device-free, this session): the av-cam Ghidra decompile under
`packages/data/re/ghidra/` (`shdgain.txt` `4387abc8`, `dcv_calc.txt`
`43827924`, `dcv_src.txt`, the `sa_procmodel` `SHD::CalcRateBase`/`CalcLensShdGainAdj`
notes, `OpdFormat`/`OpdSink` `437904f8`), and the emulator captures in the
disposable run dir (`aevars-N2.txt`, `regsamp-N2.txt`, `opddesc-N2.txt`,
`sa-trace-N2.txt`). The disposable NAND, QEMU log and run dir were removed; the
existing `a289d12` binary (unchanged) was reused, so no build was needed.
