# RE — the suspend hang after `UDIF: suspend start: liro` (`external abort ... at 0xf3881f28`)

Status: **mechanism found and reproduced (emulator only).** It is not caused by the custom UI and not by the AIF register model. One link is still indirect: the race has not yet been caught in the act on a hang that happened on its own (§4, §8). `liro.ko` has a race between two of its tasks: a task wakes another task and then writes to a lock word on that task's stack. If the woken task returns before the write lands, the write corrupts the stack. On real hardware the waker finishes that write in a few instructions with interrupts disabled. In QEMU the waker's vCPU can be delayed at exactly that point (MTTCG host threads). The corrupted stack then sends the kernel into an endless chain of nested aborts that runs down through the I/O address space, and `0xF3881F28` is only where that chain hits an 8-byte store the QEMU regfile rejects. No product code was changed. See §6 for what the emulator would need.

Investigated 2026-12-12, emulator only. NAND copies were byte-identical after every guarded session.

## 1. Symptom

- An auto-power-off (APO) suspend stops after this log:
  ```
  UDIF: suspend start: liro
  [LIRO]: entry_suspend:43541068(0)
  <1>Unhandled fault: external abort on non-linefetch (0x808) at 0xf3881f28
  ```
- Note that the third line has no timestamp. After it, the guest shell is gone and the VM never reaches power-off.
- boot/0022 counted it in the card-CFW configuration (emuNAND + UI): 4 hung of 9.
- RE_WARM_RESUME ("Still open") and boot/0021 §7 describe the same flake on a stock boot, at about one suspend in three. Those reports already pointed at `tsk_thread_helper` in `liro.ko`.

## 2. `0xF3881F28` is a stack address, not an AIF register access

**Method.** A gdbstub breakpoint was set on the unhandled-abort branch of `do_DataAbort` (`vmlinux` text). It caught the fault in session W5 (emuNAND + UI, cycle 4 hung).

**The faulting context** (`pt_regs`):

| Register | Value | Meaning |
|---|---|---|
| PC | `vprintk+0x290` | instruction `strd r2, r3, [fp, #-0x7c]` |
| SP | `0xF3881F28` | equal to the fault address |
| FP | `0xF3881FA4` | |
| LR | `sched_clock_cpu+0x28` | |
| CPSR | `0x80000193` | SVC mode, IRQs off |

**What the stack shows.**
- The fault is an 8-byte store into the kernel stack. The stack pointer itself had reached `0xF3881F28`.
- The regfile background region `io-f0` (`0xF0000000`–`0xF7FFFFFF`) declares `.valid.max_access_size = 4`, so QEMU rejects the 8-byte STRD and reports an external abort.
- The stack frames read: `vprintk ← printk ← __do_kernel_fault ← do_page_fault ← do_translation_fault ← do_DataAbort ← __dabt_svc`. That is a nested translation-fault recursion.

**Memory scan of the hung VM.**
- The same 0x150-byte abort frame repeats from `0xF3881F28` all the way up to `0xF3FFFFFC`: about 7.5 MB, roughly 50,000 nested aborts.
- Each nested fault comes from reading `current` through a garbage `thread_info`: `sp & ~0x1fff` gives task `0x00970163`.
- The outermost frame in that window was entered with SP ≈ `0xF4000044`. VA `0xF4000000`–`0xF7FFFFFF` is unmapped, which caused the first translation fault in that window.
- Frames were also found in the `io-f8` window (`fp=0xF8000034`, `regs=0xF8000038`). Writes there are accepted and read back as 0, so the descent also passed through that window.
- The context carried down the recursion still holds `r9 = &liro_suspend` (`liro.ko + 0x348`).

**State of the CPUs after the hang.**
- CPU0, CPU2 and CPU3 are idle in `cpu_v7_do_idle`.
- CPU1 spins in `__raw_spin_lock`: the nested `printk` deadlocked on `logbuf_lock`. That is why the "Unhandled fault" line has no timestamp: it was printed from inside the outer `printk`'s timestamp code.

**What the RE says about this address.** No av-cam code computes this address: there is no literal `0xF3881F28` or `0xF3881F00` in av-cam. The AIF RC-group channels it would fall in are at `0xF3881200`–`0xF3881380` (channel table at `0x43B278D4`). boot/0022's tag "[H: emulator model gap on the engine's suspend path]" is therefore wrong. §7 corrects it.

## 3. The race in `liro.ko` (static)

`liro.ko` maps µITRON tasks onto kernel threads. Offsets below are inside `liro.ko .text`; in the emulator the module base is `0x3F400000`.

**The waker: `tsk_thread_helper` (`0x23D0`).**
- This is the body of each ITRON task thread (`liro-kliro_*`).
- When the task ends, it reads `waiter = task->+0x8C` and calls `os_lock(waiter)`. `os_lock` (`0x1014`) disables IRQs and puts `CPSR | 0x80000000` into the lock word.
- It then increments `waiter->count` and calls `wake_up_process(waiter->task)`.
- Only after that does it call `os_unlock(waiter)`. There are three such sites:
  - `0x2438`, the wake on start;
  - `0x2520`, the normal exit;
  - `0x2598`, the exit taken when `del_tsk` has already removed the task from the table.
- `os_unlock` (`0x10F4`) reads the lock word, stores 0 into it, and then executes `msr CPSR_c, <word read>` to restore the saved IRQ state.

**The woken task: `del_tsk` (`0x26FC`) and the create path (`0x2254`).**
- The waiter object `{lock, count, task}` is a local variable at `fp-0x2C`, on the waiting thread's own stack.
- `del_tsk` stores the object's address in the target task (`+0x8C`) and wakes the target.
- It then takes `os_lock(waiter)`. If `count == 0`, it records itself in `waiter->task`, releases the lock, and calls `schedule()`.
- **After `schedule()` returns it does not take the waiter lock again.** It continues straight on and returns to its caller (`0x27CC`–`0x2820`).

**The race.**
- Once the waker has called `wake_up_process`, the woken thread can run on another CPU. It can leave `del_tsk` and call into new functions that reuse the same stack slots, all before the waker reaches `os_unlock(waiter)`.
- The waker's `os_unlock` then writes 0 into a live stack frame and loads CPSR bits from whatever value it finds there.
- In the observed case that slot was the saved SP of a new `del_tsk → ltron_sched_hook+0xB0` frame. A function that returns with `ldm sp, {fp, sp, pc}` from such a frame comes back with SP = 0. Its next stores go to unmapped high addresses, and every abort taken from there pushes its frame lower still. That gives exactly the descending recursion of §2.

## 4. The race reproduced (dynamic)

Session W7 used the emuNAND + UI configuration.
- gdb breakpoints were set at both `os_unlock(waiter)` sites, and also at `do_DataAbort`. At every hit the tool logged `waiter->{lock, count, task}`.
- QEMU's gdbstub hits a breakpoint again at the same PC when execution is resumed. So each resume parked the waker before its `os_unlock` while the other vCPUs ran for a short time. This acts as a controlled stretch of the race window.

Log at suspend time, waker on CPU2:

```
unlock@3f402520 cpu 02 waiter=4ab61d94 lock=a0000093 count=00000001 task=4ab03440 ok      (x3)
unlock@3f402520 cpu 02 waiter=4ab61d94 lock=4ab61da0 count=3f402738 task=3f401fe8 *** LOCK WORD CHANGED ***
```

- In the first three hits the object is intact: the lock is held (`0xA0000093`), `count = 1`, and the waiting task is recorded.
- One stretch later the same three words hold a new call frame:
  - `0x4AB61DA0` is the saved SP;
  - `0x3F402738` is the return address `del_tsk+0x3C`;
  - `0x3F401FE8` is the frame of `ltron_sched_hook+0xB0`.
- In other words, the woken thread had returned from `del_tsk` and called `del_tsk` again, 12 bytes higher on its stack.
- After the breakpoints were removed, the waker's `os_unlock` ran on that frame. The guest then hung with the **identical signature**: `[LIRO]: entry_suspend` followed by `Unhandled fault: external abort on non-linefetch (0x808) at 0xf3881f28`.
- **Who the woken thread is.** The words above the waiter object are return addresses into av-cam's suspend entry: `0x43541070`, `0x4355D0A1`, `0x4355D291` and `0x4355D359`, which is `entry_suspend` → `FUN_4355D090`. So the waiting thread is the suspend thread itself, running av-cam's `entry_suspend` inside `liro_suspend`. That function deletes the ITRON tasks one after another from the same stack depth. Session W8 saw 17 deletions at suspend, all with the same waiter address (`…d94`, offset `0x1D94` in the 8 KB stack). The abort storm of §2 carries `r9 = &liro_suspend` for the same reason.

**Natural run with observation (W8, emuNAND + UI).**
- Breakpoints were set at `0x2438`/`0x2520` with a proper step-over, so the waker was never parked.
- The 17 observed unlocks at `0x2520` were all intact. Cycle 1 then hung with the same signature. The `do_DataAbort` capture is identical to W5: `vprintk+0x290`, SP = `0xF3881F28`, `3F400348` in the frame.
- The third site `0x2598` (the exit after `del_tsk` has removed the task) was not instrumented in W8. Also, every breakpoint stop and resume is itself a chance for the vCPUs to restart out of step.
- So this run neither confirms nor excludes the race. A post-mortem scan of the `+0x1D94` slot in every kernel stack is prepared (`scanstk.py`) but has not run on a hang yet; see §8.

## 5. Why only the emulator, and the open part (rate per configuration)

**Why real hardware does not hit it.**
- On the real CPU the waker is inside an IRQs-off section between `wake_up_process` and `os_unlock`: about a dozen instructions, which cannot be preempted.
- In that time the woken thread would have to take an IPI, be switched in, return through `schedule`/`del_tsk`, and call a new function. That is hundreds to thousands of cycles.
- The camera powers off through this path every time without crashing.
- The emulator runs MTTCG: one host thread per vCPU (4 per VM). The host scheduler can preempt the waker's vCPU thread anywhere, including inside the guest's IRQs-off section. The host has 8 cores and was shared with a second 4-vCPU VM (load average about 4.5).

**Measured APO outcomes** (P = power-off reached, H = this hang):

| Configuration | Source | P/H |
|---|---|---|
| emuNAND + UI | boot/0022 · this work, gdb-attached sessions W1–W5 | 5/4 · 14/3 |
| emuNAND + UI, waker parked by the gdb re-trigger (W7) | this work | 0/1 (§4) |
| emuNAND + UI, natural, step-over observation at `0x2438`/`0x2520` (W8) | this work | 0/1 |
| emuNAND + UI, natural, only the end-of-storm breakpoint (W9) | this work | **8/0**. After each wake, `MENU` reached the UI, the card came back, `im.elf` kept the same pid, and the NAND was byte-identical |
| UI only / emuNAND only / emuNAND + RAM ballast | boot/0022 | 3/0 · 7/0 · 3/0 |
| stock | boot/0022 · RE_WARM_RESUME | 3/0 · "about one in three" hung |
| stock, gdb observation at the unlock site (KS1, KS2 cycle 1) | this work | 2/0. The waker was parked up to 40 times in KS2 and the frame stayed intact. In KS1 the waiter had not gone to sleep yet (`task = 0`), so the race was not set up |

- The mechanism does not depend on the configuration: §4 reproduced it with the waker parked.
- The same card-CFW configuration, with no product change, went from 3 of 17 (W1–W5) to 0 of 8 (W9). Why the hung samples cluster is **not established**.
- Host load is the leading candidate. The hung sessions ran while a second 4-vCPU VM shared the 8-core host (load average 3.5–4.6, seen at 22:21 and 22:56). W9 ended with no second VM and a load average of about 2.5. Load was not controlled, so this is a hypothesis.
- The UI's userland threads are frozen ("Freezing user space processes … done") before the UDIF walk. `liro` is only the second UDIF node, before `backup`, `a5k_sdgate` and `mmc_drv`. So the UI and the emuNAND store are not active at the moment of the race.

## 6. What would fix or avoid it

**What would not help.**
- **AIF model (`cxd90014_aif.c`):** nothing to do. No AIF register is involved.
- **Regfile accepting 8-byte accesses:** this would only move where the abort storm ends. The broken SP comes first.

**Product code.** No fix belongs there. The defect is in Sony's `liro.ko` (the waiter object is touched after the wake). Patching a Sony kernel module in memory to work around an emulator timing effect would add device risk for no device benefit, so it was not done.

**Emulator-side options.**
- **`-accel tcg,thread=single`** (round-robin TCG: one host thread runs all vCPUs). A vCPU is then only switched at the end of a time slice, not by the host scheduler. Results so far:
  - Both boots tried (emuNAND + UI card) died before the first APO, with the same oops: a NULL dereference in `liro-kliro_113`, PC `0x4394AA4C` in av-cam, called from `tsk_thread_helper`. One oops came at 33 s, the other at 178 s. This is the boot-time `liro` flake class of RE_USB §4.1.
  - So round-robin TCG is not a usable workaround: it makes another `liro` timing flake deterministic.
- **`-icount`** (deterministic timing): not tried.
- **Host-side scheduling (no QEMU code change):** do not oversubscribe the host, or pin each VM's vCPU threads to dedicated cores. This narrows the window in which a vCPU thread is preempted inside a guest IRQs-off section. Not measured yet.
- **QEMU itself, a possible later change (not done):** there is no device-model gap to fill. The only QEMU-level cure is to avoid preempting a vCPU inside a guest IRQs-off section, which TCG cannot promise. Deterministic `-icount` scheduling is the nearest option.
- **For the harness:** keep treating this signature as an emulator flake and retry the cycle. It is identified by `UDIF: suspend start: liro`, `[LIRO]: entry_suspend` and `Unhandled fault ... 0xf3881f28` with no timestamp.

### 6.1 Update 2026-12-13: emulator-side fix

`RE_EMULATOR_FIDELITY.md` §4 implements the "deterministic scheduling" option: parallel icount rounds with an
IRQs-off grace (a vCPU slice that ends with IRQs masked is extended until the guest unmasks), so the waker always
completes its unlock store before the woken CPU runs. 0 hangs in 27 APO cycles in that mode, against a hang at the
first APO under MTTCG at the same host load. The `kliro_113` flake of plain `thread=single` came from serialised,
CPU-starved round-robin (`RE_EMULATOR_FIDELITY.md` §4.2) and does not occur in the new mode.

## 7. Corrections

- **boot/0022 §N1:** "`0xF3881F28` lies in the AIF RC group … [H: emulator model gap]" is wrong. The address is the runaway kernel stack (§2); the cause is the `liro.ko` waker race (§3–§4).

## 8. Tooling notes (for whoever continues)

**gdbstub.**
- Use HMP `gdbserver tcp::55672` and a small RSP client of your own.
- Breakpoints and watchpoints apply to all vCPUs.
- QEMU does not step over a breakpoint at the current PC when you resume, so a resume hits the same breakpoint again. A client that only counts hits will report thousands of identical stops. Remove the breakpoint and single-step if you want real progress.
- Partial `vCont` resume (park one vCPU, run the others) did not return stop replies after `\x03` in this build.

**Useful breakpoints.**
- The unhandled branch of `do_DataAbort`: r6 = fault address, r8 = `pt_regs`.
- The three `os_unlock(waiter)` sites in `tsk_thread_helper`: `0x2438`, `0x2520` and `0x2598`.

**The missing natural proof.** On the next natural hang, scan offset `+0x1D94` of every 8 KB-aligned lowmem stack. A smoking gun is the woken thread's frame with that slot zeroed: `0` followed by `del_tsk+0x3C` and `ltron_sched_hook` frame words.

**Post-mortem.** Dump every vCPU; `comm` can be read through `thread_info->task`. Stack recursion is visible with a plain memory scan of the region below the faulting SP.
