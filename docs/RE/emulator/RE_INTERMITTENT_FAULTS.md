# RE_INTERMITTENT_FAULTS — power-off stall after a wake, lost shutter, repeated panorama passes

Date: 2026-12-19. Method: static analysis of `av-cam.bin` (firmware 1.10, base VA `0x43541000`), the QEMU models
and logs already saved in `packages/emulator/state/recovery/`. **No emulator run was made for sections 1–4, so every
proposed model change there was untested when written.** Section 5 (2026-12-22) adds traced emulator runs that
reproduce faults 1a and 2.

Marks: **[O]** observed in a saved log, dump or screen. **[D]** derived from the firmware or model code.
**[I]** inferred, not proved.

## 0. Summary

| Fault | Verdict | Confidence |
|---|---|---|
| 1a. Power-off stays at lens module `0x0C06` / `0x0C07` | Emulator model error. The lens model answers block 0x16 within a fraction of a millisecond, so the firmware's next delay request hits a timer channel that is still busy. A real lens took 549 ms. | High for the mechanism. The refused call itself was never traced. **2026-12-22: reproduced with the busy exits traced, 0 stalls on the pinned build (§5).** |
| 1b. Early sub-micro assert in task 99 | The firmware divides by a field that is still zero, and has no guard. The emulator causes it by strobing too early. | High for the cause. The real strobe start time is unknown. |
| 2. No new file after a wake | A lost half press (the 1 ms interrupt pulse, fixed in `dca1930`), combined with the test script, which needs that press to leave playback. The same loss occurs after a cold boot, so the wake is not needed. | High that the half press had no effect, medium that the pulse is the only cause. No failed run has a key trace. **2026-12-22: reproduced on the failed run's build with a key trace, 0 losses on the pinned build (§5).** |
| 3. Panorama strip pass repeated | Emulator model error. The model holds the AIF channel's start bit until the transfer ends, so the firmware refuses the next strip and starts the job again. | High. |

---

## 1. Fault 1 — power-off after a wake

### 1a. The stall at 0x0C06 / 0x0C07

**What is stuck.** The mode sequencer is in table `0x43B6F8A8`, step 0x19, and waits for the lens module.
The lens state words at `0x43D707C8` read {7, 7, 0, 0} in two independent stalls:

* `lens-c06-c02-stall-specimen` [O]
* `part2c-s18-metering/cfw/first-off-fields.txt` and `first-off-fields-final.txt`, with requested `0x0C06` and
  actual `0x0C02` [O]

So the S18 stall is the same fault and not a second one [I, from identical words].

**Mechanism.** CXD4115 timer channel 10 (`0xF2403A00`) has two users [D]:

| User | Length (counts of 1 us) | Set at | Callback |
|---|---|---|---|
| End of a UART1 transmission to the lens, stage 1 | 450 | `0x43993828` | `0x43993C7C` |
| End of a UART1 transmission to the lens, stage 2 | 300 | `0x43993C9C` | `0x43A4A52B` |
| Lens state machine, short wait | 5,000 | `0x436B7C1A` | see RE_LENS_EMOUNT |
| Lens state machine, wait after the lens ready line P2.10 goes low | 30,000 | `0x436B97CE` | `0x43A4A861` |

The set-up routine `0x439193B0` and the start routine `0x43919404` both return -3 if the channel is running
(control bit 12). The wrapper `0x43AE2088` ignores both results. A request made while the tail still runs is
dropped, its callback never comes, and state 7 waits forever [D].

In the specimen the poll counter at `0x43D7083C` is 1, which is the value left by one low sample of P2.10. The last
timer set-up that took effect is the 300 count tail: compare value `0x12C` and callback `0x43A4A52B` [O]. The 30,000
count request follows directly after that low sample, so it was made and did not take effect [D].

**Why the emulator gets there.** In `po-base-shoot` and `po-fix-shoot` the per-frame blocks 03/04 have stopped
before blocks 0A and 16, so the only tail that can collide is the one of block 16 itself [O]. The old model sent the
reply and dropped P2.10 about 418 us after that tail was armed in one trace, and the smallest margins in
RE_LENS_EMOUNT are 1 us and 19 us [O]. A late timer callback was enough to lose the race.

**What a real lens does.** The public LexOptical captures in `lens-block08-control/public/` have microsecond time
stamps [O]:

| Message | Lens | Request to reply |
|---|---|---|
| Block 0x16 (power-off) | SEL2870 | **549 ms** (stamps 13345804 and 13894971) |
| Block 0x10 | three lenses | 583 ms, 895 ms, 0.5 ms |
| Ordinary type 2 message | SEL2870 and a 55 mm lens | 673–850 us |
| Ordinary type 2 message | Zeiss 28 mm | 496–681 us |

The stamps are taken at the end of a frame. The silence between the request and the first bit of an ordinary reply is
therefore about 365–570 us [D]. With a 549 ms reply the 300 us tail has long finished, so this collision cannot occur
[I]. The firmware has no interlock, but the fault needs a lens that answers about a thousand times too fast.

Limits: the captures come from a NEX-7 and other lenses, not from an a5000 with the SELP1650. Only one of them
contains a power-off. The moment at which a real lens releases P2.10 was not captured.

**Update 2026-12-19 (observed).** The lens model now answers block 0x16 after 549 ms and releases P2.10 with that
reply. Fourteen lever-off and wake cycles (8 in shooting, 6 from playback) all suspended, with no busy timer exit.
Suspend took 4.3 to 6.4 s, and about 15 s in the first cycle, the same as before the change.

**State of the fix before this update.** The model (350 us turnaround, one-shot timer that ends exactly on time) leaves about
290 us of margin [O, `po-fix-shoot`]. It removes the race but the block 16 timing is still not realistic.

**Proposed change.** In `cxd90014_lens.c`, answer block 0x16 after about 500 ms and release P2.10 with that reply,
not before. Keep the exact one-shot end in `cxd4115_timer.c`. The body's own reply timeout on channel 15 (compare
`0xE4E1C`) appears long enough, because the real 549 ms reply was accepted, but its time unit was not decoded [I].

**Smallest experiment.**

1. Build with a block 0x16 reply that ends less than 300 us after the request. Probe the two busy exits
   `0x439193F4` and `0x4391944E`, then switch off with the lever. Expected: one busy exit, then lens state {7, 7}
   for ever. No busy exit together with a stall refutes the mechanism.
2. Build with the 500 ms reply. Expected: no busy exit and a power-off about 0.5 s longer.

### 1b. The early assert in task 99

`0x439B193C` is av-cam's shared abort routine. It is also where the division routine `0x4355C620` ends when the
divisor is zero [D].

**Which division.** The saved stack contains `0x4369C84D` and `0x4369C691` [O, RE_EMULATOR_FIDELITY §19]. These belong
to the slot-B exchange `0x4369C820` and the frame builder `0x4369C580`. The builder sends one message to seven
receivers in turn: `0x1502FC`, `0x1502FD`, `0x150305`, `0x150306`, `0x150307`, `0x15031D`, `0x150336`.
`0x4369C691` is the return address of the third send, so the failing receiver is **`0x150305`** [D].

That id is registered at `0x4388DB40` with handler `0x43A95AC8`. The handler copies the exposure values to the
sub-micro frame. It divides twice, by the bytes at +0x0C and +0x0F of the current exposure record [D].

**Why the divisor is zero.** There are two records, `0x43E506FE` and `0x43E50726`, and the byte `0x43E72B93` selects
the one to read. All three lie in `.bss`. Only `0x4388DBE0`, called from `0x43788320` when the exposure calculation
publishes a result, was found to write the two divisors. Registration does not set them [D]. In a running camera
both bytes are 3 [O, DDR dump].

During suspend av-cam clears `.bss` and reloads `.data` (`0x4355D090`), and resume runs the normal start-up again
(`0x439B1870` to `0x4355CFFC`) [D]. After a HOT power-on both divisors are therefore zero until the first exposure
result. A slot-B strobe between registration and that result aborts.

**Verdict.** The missing guard is real firmware behaviour. The early strobe is the emulator's: the board model has
used 50 ms after power-on, then 1 ms after the first slot-A frame, and both hit the window [O]. The present 500 ms
passed 30 of 30 wakes [O]. It is a guess at the real micro's timing, not a measured value.

Unknown: which of the two divisions failed (the return address inside the handler was not kept), how long the window
is, and when the real micro starts to strobe.

**Proposed change.** Keep 500 ms. If it ever fails again, replace the fixed delay by one tied to an event that the
real micro can see. The micro cannot see av-cam's exposure record, so a model that peeks at it would be wrong.

**Smallest experiment.** One HOT wake with probes at `0x4388DB40` (registration), `0x4388DBE0` (first result),
`0x43A95AC8` (handler) and `0x439B193C`. Expected with 500 ms: first result before first handler call, and the
difference is the margin. With the delay set back to 1 ms: a handler call between registration and first result, then
the abort. An abort after a first result refutes this section.

---

## 2. Fault 2 — no new file after a wake

### What the failed runs show

The run in question is `auto-review-release-regression` on `66ac86f`. It has no probe trace, but it has a register
sample, a kernel log and a screen dump taken during the wait:

* The camera is in the normal shooting screen. The card is recognised, with 147 shots left [O].
* The selector's last request is `0x3003`, state 2. The sequence `0x43B709C6` has ended at index 0x2A of 0x2B [O].
* After a capture in a good run the last request is `0x3026` (`post-shutter.log`) [O]. Here it is still `0x3003`, so no
  capture was requested [D].
* Lens state is {5, 0, 2, 0} and nothing is pending [O].

This is a camera that went to the shooting mode and never saw a capture request. It is not a capture that stalled.

### The half press has a second job in the test

After the USB session in `a5k_regress.sh` the camera is in **playback** [O, the frames `cardin.ppm` "accessing" and, in
`canonical-Dec18-final`, `cardout.ppm` "no memory card, cannot play"; also RE_EMULATOR_FIDELITY §17]. The script then
sends a 300 ms half press, waits 6 s and sends an 800 ms full press.

The traced good run `auto-review-wake-shutter-trace` shows the effect [O]:

| Time from the half press | Event |
|---|---|
| 0 | S1 interrupt (IRQ 132). Selector state 1, last request `0x3006` |
| +0.6 s | Release |
| +1.4 s | Request `0x3003`: playback ends, shooting starts |
| +7.3 s | Full press: request `0x3012`, then `0x3015`, then two captures |

So the half press only leaves playback. If it is lost, the full press does that job instead. It is released after
0.8 s, before the shooting mode is requested at about 1.4 s, so no picture is taken [D]. The end state is then
`0x3003`, state 2, with a normal shooting screen. That matches the failed run in every sampled value.

### Why the press was lost

Before `dca1930` the GPIO model raised each shutter line as a level for 1 ms. If no CPU took the interrupt in that
time, nothing stayed pending. The measured loss was 3 of 58 half presses, about 5 % [O, RE_ENGINE_TICK §12.6].

Five saved regression runs fit this pattern [O for the runs, I for the cause]:

| Run | Outcome |
|---|---|
| `auto-review-release-regression` | No file in 301 s |
| `sweep-integrated-motion.5MnCxZ/regress-default.log` | No file until a manual retry (`default-shutter-retry.txt`) |
| `face-stop-default-regression` | No media and no sensor request until a manual retry. The screen was the normal shooting screen |
| `lens-block08-public-capture`, a **cold** run | Still no capture after about 40 s, with the normal shooting screen (`still-waiting.png`). The first file came only after the time in `retry.log` |
| `emu-track/reg-ycc-off.log` | "capture press lost", a manual press in the same VM wrote two pairs |

That is 5 losses in 34 otherwise clean runs, where 5 % predicts 1.8. The chance of 5 or more at that rate is about 3 %.
So the loss in this script is higher than in the half-press test. Host load may explain it, but a second cause is not
excluded.

**The wake.** 4 of the losses are among 23 runs with three wakes, and 1 is among 11 runs without any wake. The fault
therefore also occurs after a cold boot, and the split gives no sign of an effect of the wake. The GIC settings are
restored at a HOT power-on (`a5k_gic_restore`, and the boot stub writes the trigger types again), so the new latched
edges survive a wake [D].

### A different failure that looks the same

`canonical-Dec18-final` and its `ab/old.log` also saved no file. In the first one the screen shows "NO CARD" after a
later wake, more than five minutes after the card went in [O]. That is a card recognition problem, not a lost press
[I]. The second has no saved frame and stays unclassified. The script now waits for the shots counter, which keeps
the two cases apart.

### Verdict

Most likely an emulator model error (the 1 ms pulse), made visible by the order of the test steps. Nothing points to the
wake or to a firmware fault. It cannot be proved for the old run, because that run has no key trace.

**Proposed change.** None in the model beyond `dca1930`. In `a5k_regress.sh`, after the half press, check that the
selector's last request is `0x3003` with state 2 before sending the full press, and report "half press not taken"
otherwise. A lost press would then be named instead of appearing as a missing file.

**Smallest experiment.** In the current build, go to playback with a card and send only the 800 ms full press, with
probes at `0x436FCC0C` (S1), `0x436FCC50` (S2) and `0x437D85B8` (selector request). Expected: request `0x3003`, no
`0x3012`, no file, and the same end state as the failed run. A file would refute the explanation. To check the fix
under load, repeat half press and PLAY 60 times after a wake. At the lower rate of 5 %, zero losses in 60 happens by
chance about 4 % of the time.

---

## 3. Fault 3 — panorama strip pass repeated

### The completion condition

| Level | Address | Behaviour [D] |
|---|---|---|
| Stitch job | `0x43627CF4`, `0x4363AE38` | Runs a pass. A failed pass is scheduled again from the start, with no retry limit. Up to 12 quality tables are tried, but only for "JPEG too large" |
| Pass | `0x4363A418` | Runs the strips in order, at most 1000 |
| Strip | `0x43639CD8` | Submits the JPEG command (0x18 for the first strip, 0x19 for the others), then starts the VFX transfer, then waits for the JPEG completion flags |
| VFX start | `0x43637BB0` to `0x4364184C` | Returns the result of the driver `0x438E0E84` |

**A pass completes only when every strip returns 0.** The first non-zero result ends it. The sort command 0x1A and the
save follow only after a complete pass. The engine never waits for the end of a VFX transfer. It only needs the next
one to be accepted.

### What is refused

The VFX driver holds one waiting job. It writes the AIF channel descriptors of the next strip, and if the hardware is
still running it leaves the start to the IRQ 77 handler `0x43ABDA20`. Descriptor set-up is done by `0x43895C64`,
which returns -3 if **bit 0 of the channel control register** is set. The driver turns that into result 2 [D].

The firmware treats two bits differently [D]:

| Bit | Meaning to the firmware |
|---|---|
| Control (+0x00) bit 0 | A start is requested and not yet taken over by the hardware. Set-up is refused |
| Status (+0x04) bit 31 | The channel is running. Set-up of the next job is allowed, with its own code path |

The AIF model keeps bit 0 at 1 until the transfer ends, 2 ms after the start by default. A strip that is submitted
within that time is refused. On the hardware bit 0 must clear while the transfer still runs. Otherwise the firmware's
one-job queue could never be used [I].

### Evidence

In 14 saved traces with VFX probes [O]:

* 53 VFX starts returned 2, and about 7,524 returned 0.
* Every cut pass that the probes cover ended with result 2. No complete pass contained one.
* In 49 of the 53 failures the previous transfer was still running. Among the successes that was the case twice.
* A failing start came about 1.1–3.6 ms after the previous launch (median 2.0–2.4 ms). Typical successful gaps were
  4.4–56 ms.

Example (external-scene Wide): launch at 823643246 us, next submit at 823645641 us, result 2.

This explains the spread in the number of passes. Each strip has a small chance to come too early, and a pass of 258
strips completes only if none does. A vertical pass has fewer strips (80 or 115) and completes sooner. The longest
series, 1880 passes of 18.7 strips on average, never completed [O, `panoWL-stall-sa.log.zst`].

Cut lengths cluster in steps of five strips (3, 6, 8, 11, 13, 16, ...) [O]. A slower tile load about every five strips
would explain it [I].

### A second error that opens the window

On the hardware the JPEG engine seems to take its input from the VFX output of the same strip. Route numbers in the
control words link VFX to SPICA (`0xF3811000`) and SPICA to the JPEG command, whose input word is `0x62000000` [I].
JPEG completion then implies that the VFX transfer is over, and the next strip can never be early. The SA model
finishes the JPEG command 100 us after the doorbell, before the VFX transfer has even started.

The earlier failure, with one strip and then nothing (status 7, `0x80000000`), was a different one: the IRQ was not
connected. `vfx-primary-irq=on` remains correct, because the handler tests channel 3.

### Proposed change

1. `cxd90014_aif.c`: at a start, copy the descriptors, clear control bit 0 at once and keep status bit 31 set until
   the transfer ends. All completion code must use the copy, because the firmware may already have written the next
   job. This is needed at least for `0xF3800000` and `0xF3900000`.
2. `cxd90014_sa.c`: complete command 0x19 only after the VFX and SPICA transfers of that strip.

Either one should remove the repeats. Both together are closest to the hardware.

### Smallest experiment

No rebuild is needed, because both delays are device properties. Run the same panorama and count the 0x18 doorbells
and the results at `0x4364185C`:

| Setting | Expected |
|---|---|
| `-global cxd90014-sa.delay-us=8000` | One pass, no result 2 |
| `-global cxd90014-aif.delay-us=300` | One pass, no result 2 |
| `-global cxd90014-aif.delay-us=6000` | Passes cut almost at once. Control |

If result 2 still appears with the first two settings, the explanation is wrong or incomplete. A short AIF delay may
change other paths. An earlier run with 500 us failed on an unrelated RAW stall (`sweep-aif-delay.4M0ll9`).

### Result (2026-12-19, observed)

Guarded CFW, Wide/Left, 258 strips per pass. Stock needed 781 and 1880 passes in this condition before.

| Run | Setting | Strip commands | Result |
|---|---|---|---|
| WRe1 (Standard) | `aif.delay-us=300` | 170, each once | saved |
| WLe3 | `aif.delay-us=300` | 258, each once | saved |
| WLp2 | default delays, new SA rule | 258, each once | saved |

The second proposal is implemented: commands 0x18 and 0x19 complete after `cxd90014-sa.strip-delay-us` (default 8000),
which is longer than the VFX and SPICA transfers of a strip. The first proposal is not implemented: the AIF model still
keeps control bit 0 set until the transfer ends.

### Wide/Up follow-up on pinned QEMU 893ee48

The stock Wide/Up trial used the same `-22` vertical motion and RGB fixture
as the earlier failed stock and guarded CFW trials. Reducing
`cxd90014-aif.delay-us` to 300 produced 58 Apollo frames and the 2160 × 4824
vertical stitch output. The card still contained only its seeded pairs at quit.
The lever left the VM running during the 20-poll observation window.

The AIF trace recorded 331 completions of JPEG command `0x19` at the same
64 × 2160 strip and address. For each retry the VFX, SPICA and F30A
timers printed a CCNR wait timeout. The VFX group started channels 0,
1 and 3. Channel 1 read a 96-byte table from `0xc0440000`. The
single-drive still stream uses channel 0 and one or both output
channels 3 and 4. Its input shape alone also matched the panorama
strip, causing the VFX and dependent SPICA timers to wait for a still
producer during panorama encoding. The fixture and trace are retained
under `goal-panorama/` in local emulator recovery.

Excluding VFX jobs that start the table reader on channel 1 let the regular
VFX and SPICA completion timers run. With default AIF delays, stock Wide/Up
encoded 115 successive `0x19` strips and one final `0x1a`. A 3,375,104-byte
JPEG decoded at 5536 × 2160 and the power lever reached native suspend.
F30A still timed out once per strip, which adds latency. The candidate also
passed the stock boot, HOT wake, USB, SD and still/PLAY smoke with zero
regression failures.

The guarded CFW twin used the release from `3894001` and the same default
AIF delays. It also issued 115 `0x19` commands and saved a 5536 × 2160 JPEG.
The decoded RGB bytes matched stock exactly. Both original JPEG/ARW pairs
and both FAT copies matched the reference. The guarded NAND hash was the
same at guard-up, native suspension and after quit. Evidence is under
`goal-pano-2502467c/cfw/` in local emulator recovery. The tested QEMU is
`qemu/build-linux-acc/qemu-system-arm.567fceb` (SHA-256 prefix `2502467c`).

---

## 4. Corrections to existing documents

Applied on 2026-12-19, except the `RE_WARM_RESUME.md` and `imaging/0014` rows, which add context and correct nothing.

| Document | Correction |
|---|---|
| `RE_SA_DSP.md`, "Repeated strip passes (open)" | The cause is in §3 |
| `RE_SENSOR_ISP.md`, `RE_DISPLAY_SCANOUT.md`, header of `cxd90014_aif.c` | They describe control bit 0 as busy until completion. The firmware uses bit 0 for "start pending" and +0x04 bit 31 for "running" |
| `RE_LENS_EMOUNT.md` | It says that no real lens turnaround is available. The public captures contain it (§1a) |
| `cxd90014_lens.c`, header comment | It still says that the reply starts about 50 us after P5.4 falls. The constant is 350 us |
| `cxd90014_sa.c`, comment on command 0x19 | It gives the input word as `0x65000000`. The captured panorama commands have `0x62000000` |
| `imaging/0014` | It covers only the older failure with status 7 |
| `RE_WARM_RESUME.md` §3.3 | The unknown receiver is `0x150305` for the stack in RE_EMULATOR_FIDELITY §19. The w3 run of §3.3 did not keep enough to confirm that it was the same one |
| `0002.TODO.md`, shutter item | "The old run had no trace" is right, but its saved state shows that the camera was in shooting mode with no capture request (§2) |

---

## 5. Wake-loop reproduction with traces (2026-12-22)

Method: emulator runs, no real device. One VM per session, booted cold from a clean NAND clone with a 4 GiB card
that already holds an image database, the kit lens model (`lens=ekit`), M mode and the deterministic SMP mode. Each
cycle then runs:

* **Shooting variant**: two 300 ms half presses 2 s apart, a third half press, 6 s, an 800 ms full press, up to 90 s
  for a new JPEG on the card, and a wait until the new files stop changing.
* **Playback variant**: PLAY, 6 s, then the 300 ms half press, 6 s and the 800 ms full press. This is the order
  `a5k_regress.sh` uses after its USB step, where the half press has to leave playback (§2).
* Lever OFF (`sendkey o`), up to 90 s for the suspended state, then the lens state, selector, sequencer, timer
  channel 10 and GPIO samples if it stays awake. Lever ON gives a HOT resume. The guest uptime must not go back.
  The cycle ends when the settled shooting screen shows the shots counter again.

Every cycle after the first therefore presses the shutter and switches off **after a HOT wake**. a5ktrace function
probes with host time stamps covered the shutter path (IRQ handlers `436FCC0C`, `436FCC50`, `436FCB84`, `436FCBC8`,
the key task `436FC844` with its confirm and no-match branches `436FC878` / `436FC874` and `436FC956` / `436FC952`, the
selector request `437D85B8`, capture start and submit `437C43A8` / `437CAD84`). They also covered the lens power-off
(BL substates `436B96DE`, `436B9706`, `436B9720`, `436B9788`, the P2.10 low step `436B979E`, the 30,000 count arm
`436B97CE`, the timer busy exits `439193F4` and `4391944E`, and in later sessions the UART tail arm `43993C9C` and its
callback `43A4A52A`). The lens trace events `a5k_lens_state` and `a5k_lens_block` were on.

Builds:

| Name | Binary | Shutter lines | Block 16 answer | One-shot end |
|---|---|---|---|---|
| old | `build-linux-acc/qemu-system-arm.66ac86f` (the build of the failed run) | 1 ms level pulse | 50 us after P5.4 falls | in the host timer callback |
| pinned | `build-linux-acc/qemu-system-arm.567fceb` | latched edges (RE_ENGINE_TICK §12.6) | 549 ms | at the match |
| window | inner branch `eng-poff-window`, commit `1f1b15e` = `567fceb` plus a diagnostic `a5k-lens.x-poff-turn-us` property (default 0 = 549 ms), run with `-global a5k-lens.x-poff-turn-us=1` | as pinned | 1 us | as pinned |

### 5.1 Static: what the power-off handshake waits for

The lens power-off is BL state 7 (`0x43D707C8`), handled in `436B8B10` with the substate at `+8` [D]:

| Substate | Waits for | Then |
|---|---|---|
| 01 | the next BL event | sends block 0A (`436B8084`), substate 14 |
| 14 | the 0A reply (`43A4A8F2`). Any other event, a timer `0xFF` included, keeps waiting | sends block 16 01 (`436B7920`), substate 1C |
| 1C | the 16 reply (`43A4A8B0`). Any other event keeps waiting, and there is no timeout | samples P2.10 (`436B7BCC`). Low: `436B797C`, then a 30,000 count arm on channel 10 (`436B97CE`). High: a 5,000 count re-poll arm (`436B7C1A`), substate 0E |
| 0E | each `0xFF` event of the re-poll | samples again. After 6000 polls it logs "[BL][HS]POWER OFF SEQ TIME OUT" (`436B9796`) and continues |
| 00 or 03 | the `0xFF` event of the 30,000 count arm | the rest of the power-off and the lens supply |

The handshake therefore needs four things: a 0A reply, a 16 reply, P2.10 low, and channel 10 callbacks for arms
that ignore the busy result (§1a). The two reply waits have no timeout, so a lens that never answered would also stall.

What the current HLE can and cannot do in this sequence [D, `cxd90014_lens.c` at `567fceb`]:

* **Unanswered request.** Every type-2 request with known block lengths is answered. A request that comes while the
  lens still sends a 05/06 pair is queued and answered after it (`lens_late_cb`), from 549 ms after P5.4 fell for a
  power-off notice. The reply is dropped only if the lens leaves UART mode: a supply drop or a reset. In all 120
  traced power-offs (65 pinned, 10 window, 45 old), the 16 reply arrived [O].
* **P2.10.** It falls in `lens_tail_cb` when the last byte of the 16 reply is on the wire, before the body can read
  the frame (the P0.5 fall and the UART receive timeout come later). The first sample in substate 1C reads low in
  every traced power-off. Substate 0E was never entered [O].
* **Busy channel 10.** The 30,000 count arm comes after the 16 reply. The last earlier user of channel 10 is the
  transmit tail of the 16 request (450 + 300 counts), which ended about 548 ms earlier. Blocks 03/04 stop before 0A
  (§1a), and nothing in the HLE makes the body transmit in that interval. No busy exit was recorded on the pinned build [O].
* **Across a wake.** The board resets every device at a HOT power-on (`a5k_power_on`). `lens_reset` clears the
  state, the reply and all five lens timers. The timer block is reset too. Each wake in the trace shows lens state
  0 → 1 → 2 and the full startup request list (01 07 0B 08 09 0D 10 0A) [O]. The key task's init `436FCA80` runs
  again and posts "released" for both switches, which reopens the press lines [O, D].

So nothing in the pinned build can hold the handshake. The window exists only where the answer comes inside the
300 count transmit tail (old build: 50 us turnaround) or where START reads set after the match (old timer model).

### 5.2 Results

Each cycle after the first follows a HOT wake. A stalled cycle ends its session.

| Session | Build | Variant | Cycles | Half presses lost | Full presses lost | No file | Power-offs | Stalls (power-off no.) | Busy exits |
|---|---|---|---|---|---|---|---|---|---|
| pin567 | pinned | shooting | 45 | 0 / 135 | 0 / 45 | 0 | 45 | 0 | 0 |
| play567 | pinned | playback | 20 | 0 / 20 | 0 / 20 | 0 | 20 | 0 | 0 |
| old66 | old | shooting | 5 | 1 / 15 | 0 / 5 | 0 | 5 | 1 (5th) | 2 |
| old66-2 | old | shooting | 20 | 3 / 60 | 0 / 20 | 0 | 20 | 0 | 0 |
| play66 | old | playback | 20 | 7 / 20 | 0 / 20 | 7 | 20 | 0 | 0 |
| win-1, -2, -3 | window | shooting | 2 + 2 + 6 | 0 / 30 | 0 / 10 | 0 | 10 | 3 (2nd, 2nd, 6th) | 6 |

No session had a cold restart: the uptime kept rising across every wake [O].

### 5.3 (a) Where the shutter request dies

In every lost press on the old build the trace has **no interrupt while the button is down** [O]. The first S1
interrupt comes 312–316 ms after the key command, at the release, when the release edge pulses the press line
`p0.11` again (the old GPIO model pulsed every edge). The key task then reads the released level, takes the
no-match branch `436FC874` and opens the press line again. No `0x1F1` key is sent, so the selector never gets
`0x3003` from the half press.

Example, playback variant, old build, cycle 3 (offsets from the half press command):

| Offset | Event |
|---|---|
| 0–300 ms | button held: no S1 interrupt |
| +313 ms | `436FCC0C` (S1 press handler) from the release edge, key task, no-match branch |
| +6.4 s | full press: S1 and S2 interrupts, S2 confirmed, selector request `0x3003` only |
| +90 s | no file. Selector last request `0x3003`, state 2 |

That is the saved state of the failed run in §2, now with the cause traced. The full press did the half press's
job (leave playback) and was released before the shooting mode came up [I]. In the shooting variant a lost half press costs nothing,
because the full press alone captures.

The old build lost 4 of 75 (5.3 %, 95 % interval 1.5–13 %) half presses in the shooting variant and
7 of 20 in the playback variant. All 7 playback losses gave "no file" with the
failed run's end state, and there were no other failures. Full presses: 45 of 45
delivered. The loss is higher from playback, where the CPUs are idle more [I: the deterministic mode's idle wait
lets the 1 ms pulse end before a vCPU runs]. That fits the higher loss in the regression script (§2), which presses
from playback.

The pinned build delivered every press: 155 half presses and 65 full presses, 65
files, the playback variant included. At the old build's playback rate (7/20) a run of 20 playback cycles without a
loss has a probability below 0.02 %. Over all pinned presses the 95 % upper bound of the loss rate is 1.4 % (220 presses), or 1.1 % with the window build's 40 presses, which use the same GPIO model.

### 5.4 (b) The power-off stall reproduced

The old build stalled in the lever loop. Cycle 5 of the first session (fourth power-off after a wake) recorded
the 0A and 16 exchanges, the 16 reply 1.1 ms after the request, the P2.10 low step, the 30,000 count arm and, 29 us and 42 us
later, **both busy exits** with callback `0x43A4A861` (the BL timer callback). It never suspended (600 s). The
samples at 90 s and 600 s match the specimen of §1a and §19.3 exactly:

| Field | Value |
|---|---|
| BL `0x43D707C8` | 7, 7, 0, 0 |
| Selector request | `0x300E` (power-off), state 6 |
| Sequencer module 0x0C | target `0x0C06`, actual `0x0C07` |
| Channel 10 | CTRL `0x112` (START clear), compare `0x12C`, callback slot `0x43A4A52B` |
| P2.10 poll counter `0x43D7083C` | 1 |
| P2 input | `0x20` (P2.10 low) |

The window build (1 us answer, otherwise pinned) stalled 3 times in 10 power-offs, with the
same busy exits and the same samples each time. Every stall had a busy exit and every busy exit led to a stall
(4 stalls and 4 pairs of busy exits in the 55 power-offs of the old and window builds).

The transmit tail probes added in later sessions measure the margin on the old build (host microseconds; the virtual
clock's rate against host time varies, so the values are indicative): the 30,000 count arm came 303–1330 us (median 618) after the 300 count tail was armed,
and the tail's own callback 218–706 us (median 435) after it. The smallest gap between the callback and the arm was
85 us (median 176, 39 power-offs). A stall needs the arm before the callback. This agrees with the 301–319 us and 88–95 us found for `b5663e8` in
RE_LENS_EMOUNT, whose 55 power-offs on that build did not stall. Together the old answer timing stalled once in
100 traced lever-offs, so it is rare without a wake loop or the 1 us window build.

**Post-wake.** All 4 stalls came after a HOT wake (power-off numbers 5, 2, 2 and 6 of their sessions). The first
power-off of each session (cold boot) passed in all 8 sessions, 6 of them on the old and window builds. Static analysis finds nothing that
carries over a wake (§5.1), and the samples are too small to separate the two cases. The earlier "post-wake"
label is therefore not a separate cause [I].

The pinned build passed all 65 power-offs with no busy exit. The 16 reply came 127–552 ms after the
request (host time, guest idle time compressed). The 95 % upper bound of its stall rate is 4.5 %. With
the 30 power-offs on the fixed build in RE_LENS_EMOUNT it is 3.1 % (95 power-offs).

### 5.5 Verdicts

| Fault | Verdict after the runs |
|---|---|
| 2. No new file after a wake | **Reproduced and traced on the old build.** The S1 press interrupt is not taken while the 1 ms level pulse lasts. The press dies before the key task, so CamMgr and the capture request are never reached. In the playback order the full press then only leaves playback. A wake is not needed. The edge latch fixes it: 0 losses on the pinned build. |
| 1a. Power-off stall at `0x0C06` / `0x0C07` | **Reproduced and traced.** The refused channel 10 arm of §1a is the cause, seen directly at the busy exits. The 549 ms answer closes the window, and nothing else in the HLE can hold the handshake. 0 stalls on the pinned build. |

No model bug was found in the pinned build. The inner commit `1f1b15e` adds only the diagnostic property and was
not needed for a fix.

Evidence (marks, run logs, per-cycle analysis, zstd traces, stall samples, scripts) is kept locally in the
gitignored `packages/emulator/state/recovery/intermittent-wake-2026-12-22/`. The disposable NAND and card images and the build tree
were removed.
