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
| Playback / movie | **2026-12-14:** playback shows the picture. Next/previous, index cursor, zoom, delete dialog and back to shooting all work; the index thumbnails stay black (`RE_SA_JPEG.md` §7). MOVIE with no lens shows the stock "check the lens / allow movie without lens" dialog; MENU works after it (p2b). Recording itself needs a lens or the "release w/o lens" setting. **2026-12-14, lens kit, M mode:** MOVIE switches the screen to the movie layout (movie-M icon, red REC). The second MOVIE press 16 s later returns. `PRIVATE/AVCHD/BDMV/STREAM` stays empty, so no clip is written. No recording counter was seen; the cause is not investigated (open) | p2b |
| Flash pop-up | **this work**: key F flips CAkey1 bit 9 (FLASH_POPUP, active low) in the sub-micro frame. No visible OSD change seen with no lens, nor with the lens kit after a movie attempt (2026-12-14; the 800 ms full press after it wrote no file); charge is not modelled (the power sub-board path is unknown; engine events 0x201D–0x201F) | `a5kkey.py flash` |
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
