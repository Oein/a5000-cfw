# RE_MOVIE_STANDBY — why Movie mode standby was almost frozen in the emulator

Date: 2026-12-19. Stock firmware 1.10, QEMU `sony-a5000`, deterministic mode (`A5K_DET=1`, `-icount shift=auto`).
Emulator only, no camera. Marks: **[O]** observed, **[D]** derived from model code or arithmetic, **[I]** inferred.

## 0. Answer

Movie standby itself is not broken. It inherits a fault from the screen before it.

1. The mode dial shows a photo for each mode. These photos are unpacked by the LDEC hardware decoder (`hw/misc/cxd90014_ldec.c`).
   The model decoded the whole stream again from the start for every 4-byte word the DMA delivered. One photo cost 10 to 60 s of
   host time, and the virtual clock stood still meanwhile. [O, D]
2. After the dial the virtual clock was 120 to 180 s behind real time. The icount governor then holds the clock shift at its maximum, 4
   (16 ns per instruction, 62 MIPS per core), until the lag is gone. Catching up takes several minutes. [O, D]
3. Movie standby runs more engine work than P. At shift 4 the engine tasks use most of all four cores and the normal-priority UI
   gets too little. P has enough reserve and stays usable with a similar lag. [O] for the loads and delays, [I] for the starved UI.

**The model must decode the stream once, as it arrives.** The patch does this. MENU in Movie standby went from 53 s to 5.5 s for the
first press, and to 0.8–2.1 s after that. The panel updates again.

No interrupt storm, missing completion or wrong movie frame rate was found (section 4).

## 1. Measurements

Same steps in both runs: boot to P, dial, five presses up, Movie, Program Auto, MENU four times, then 12 s of sampling. Keys were
paced in guest time. `in1` is the binary before the patch, `mv1` the same tree with the patch.

| | Before (`in1`) | After (`mv1`) |
|---|---|---|
| Open the dial (5 s of guest time) | 42.8 s host | 5.0 s |
| Each dial step (4 s of guest time) | 11.7–31.2 s | 4.0–4.1 s |
| Confirm Movie (4 s of guest time) | 62.1 s | 4.0 s |
| P to Movie standby | 218 s host for 43.6 s guest | 35.1 s for 34.7 s |
| Clock lag on arrival in Movie | 174.5 s | 0.3 s |
| First MENU press in Movie, until the panel changed | **53.05 s** | **5.5 s** |
| MENU close, open, close | 2.2 / 14.8 / 2.1 s | 2.1 / 0.9 / 1.9 s |
| Panel changes in 12 s of standby | 3, then none for 24 s | 15 |
| icount shift in standby | 4 all the time | 3 and 4, settles at 3 |
| Cores in system time / idle | 64 % / 16 % | 40 % / 40 % |
| Host load average during standby | 6.3 | 8.7 |

All dial frames have the same SHA-256 in both runs, so the decoded pictures are identical. [O]

The load was slightly above 8 in the patched run, which works against the patch. The 5.5 s first press is mostly the first drawing of
the menu. The same press in P took 5.4 s. [O]

### 1.1 P against Movie

Guest CPU ticks (100 per second) for each second of guest time. [O]

| | P, shift 3 | P, shift 4 | Movie, shift 3 | Movie, shift 4 |
|---|---|---|---|---|
| Cores idle | 58–64 % | 33 % | 47 % | 14–16 % |
| `kliro_66` | 11–13 | 28 | 19 | 35–39 |
| `kliro_101` | 1.5 | 3 | 12 | 19–21 |
| `kliro_79` | 6–7 | 13 | 10 | 15–17 |
| `Appframework` | 65 | 90 | 75 | 64–70 |

- The kernel tasks named in the first observation are busy in P too. Their tick counts rise mainly with the shift, because each
  instruction then takes twice as much guest time. They are a symptom.
- Movie adds work in `kliro_101`, `_80` and `_30`, the SPICA interrupt 81 (30 per second) and more P2S interrupts 38 (40–60 per second against about 17).
  This is the extra demand that P does not have.
- The video submit counter at 624 and the buffer value 0xC0000000 were not examined.

### 1.2 The lag is the cause, not the mode

An untouched VM with about 200 s of lag showed no panel change in 29 s, and its shooting data stayed incomplete. In a second VM in Movie
standby the real-time reference of the governor was moved from outside, with nothing else changed. The P row is from a third VM. [O]

| State | First MENU press |
|---|---|
| Lag of 113 s cancelled | Shift 3 at once, 19 panel changes in 12 s, shooting data complete. MENU 5.5 s, later 1.4–3.6 s |
| 100 s lag added again | Shift 4, MENU **17.9 s** |
| P mode with 100 s lag, as a control | Shift 4, MENU 1.3–1.5 s |

## 2. The decoder fault

- While the clock stood still the vCPU thread used 99 % of a host core. Two of three stack samples were in `lz77_stream()`, called from
  `ldec_try()`, `win_write()` and the DMAC copy. The sampled input had reached 37,624 and 61,380 bytes, for 540,672 bytes of output. [O]
- The DMAC copies a page to the LDEC window. QEMU splits it into 4-byte writes, and each write called `ldec_try()`. That allocated and
  cleared the whole output buffer and decoded everything received so far. The cost grows with the square of the stream length. [D]
- A 60 KB synthetic stream in 4-byte writes takes 1.9 s with the old decoder and 0.8 ms with the new one, on the host alone. [O]

## 3. The patch

`movie-standby.patch` (one file, `hw/misc/cxd90014_ldec.c`). It is in `packages/emulator/state/recovery/emu-track/movmode/` with the
measuring scripts and logs. The tested binaries were built on the overlay of commit `bcb72dc`.

- The decoder keeps its input and output position and the output buffer for the length of a job. Each write decodes only the new
  bytes. A group of items that is still short of input is taken again from its flag byte.
- A new job, the end of a job, a reset or a changed page count starts from zero.
- The conditions for done and for error are unchanged, and completion still comes with the same input word. No guest-visible time
  changes.

Checks:

| Check | Result |
|---|---|
| Old and new decoder compared after every write: 3,000 random streams, one in three damaged, writes of 1–4 bytes | 2,687,538 prefixes equal (length, data, chunk end, error) |
| Dial, all seven frames | Same SHA-256 before and after |
| P live view with test bars | Same panel frame before and after |
| Still capture in P (RAW+JPEG) | Saved. All JPEGs decode at 5456 x 3064 with the same pixels before and after |
| MP4 from P with the movie button, `-icount shift=1,sleep=on`, one run each | After: 1440 x 1080 H.264, 225 frames, AAC, 7.5 s. Before: 195 frames, 6.5 s. Same start and stop schedule in host time, both files decode without errors |
| `a5k_regress.sh -n 1 -c` (boot, keys, power save, USB, card, capture, playback) | 0 failed checks, load 12.6 at the start and 6.9 at the end |

The recording test needs the fixed shift. With `shift=auto` on this busy host the clip stayed empty or did not close in the patched
binary, and a clip recorded after a still was empty (1,289 bytes) in both binaries. This is the known lateness problem of
[movie/0004](<../movie/0004. avchd-segment-end-and-clip-listing.md>) section 9 [I].

### 3.1 Recording from Movie standby

This was unreliable with and without this patch. Cause, fix and test results are in section 6.

## 4. Ruled out

| Candidate | Evidence |
|---|---|
| Interrupt storm | Interrupt rates in Movie are close to P. The largest device source is hwtimer0, 330–360 per second in P and 360–415 in Movie. Only the sources in section 1.1 rise clearly [O] |
| Wrong frame or vsync rate | Engine frame sources 83, 98, 36, 67, 68 and 70 run at 30 per second in both modes, panel sources 101 and 102 at 60 [O] |
| A device that never completes | With the lag removed the same VM ran normally, without any device change [O] |
| Costly emulation in standby | Virtual time equals real time at shift 3. The vCPU thread uses 89–91 % of a host core, against 71–83 % in P [O] |
| GPU worker | 2–3 % of a core in Movie, 22–24 % in P [O] |

## 5. What remains

**The governor can still do this after any long stall.** [D, and the injected lag in section 1.2] A busy host, a debugger stop or another slow
model adds lag, and Movie then stays slow until it is repaid. Virtual time also runs 1.1 to 2.1 times real time while it catches up, so keys paced by
the host arrive at the wrong guest time. A possible rule is to drop lag above a limit, for example 0.5 s, in `icount_adjust()`. Guest time
would then no longer follow real time across a stall. This is in the QEMU accelerator and not in the overlay, and it was not implemented.

Movie standby has little reserve: it needs about 90 % of one host core, so a loaded host can still push it to shift 4.

To check a slow VM, read `timers_state.icount_time_shift` and `last_delta`. A shift that stays at 4 with a large negative `last_delta` is this state.

## 6. Recording from Movie standby (second study, same day)

### 6.1 Answer

Two timing faults of the engine model broke recordings. Neither is related to the LDEC patch or to a lagging clock.

1. **Wrong order of two frame events.** The model raised event sources 29 and 30 in one interrupt. The firmware then handles 30 first. Its
   routine starts the V task on another CPU before the routine of source 29 has stored the new V number. If the task wins this race, it
   takes the V for a late one and drops it. During a recording one lost V can stop the picture chain for good. [O, D]
2. **The engine V ran at half speed.** The model used 33.37 ms. The camera uses **16.68 ms** (59.94 per second). The sound capture ran at
   the right 48 kHz, so it was twice as fast as the engine expected. The firmware's PCM reader then lost its place about every 24 V and
   waited one full lap of the ring, about one second. If the start of the recording fell into such a gap, the sound encoder was never
   started and the file stayed empty. [O, D]

The second fault also explains the clips that were only half as long as the recording, reported in
[movie/0004](<../movie/0004. avchd-segment-end-and-clip-listing.md>) sections 9.6 and 10.

### 6.2 Fault 1, the event order

| Fact | Mark |
|---|---|
| The engine registers source 29, then 30 and 23. It takes the highest free channel each time: 28 → channel 7, 29 → 6, 30 → 5, 23 → 4 (read from `0xF3C30040`) | O |
| The IRQ 83 handler reads the status, clears it, and then calls the routines from channel 0 up. So 30 runs before 29 when both bits are set | D |
| Trace of one normal V: source 30 routine, post to VD_Sequence, source 29 routine, V number stored. The store comes about 35 us after the post (host time) | O |
| VD_Sequence compares the posted V with the stored one at `0x4376BDD0`. Run t3 had 3 mismatches in 2,190 V. In each the posted number was one **higher** than the stored one, so the task was early, not late | O |
| In t3 the mismatch at +16.0 s was the last V with an encoder completion. Pins stopped at +16.7 s, and from +16.8 s every picture buffer request failed (950 times). The panel stayed in recording, the file had 0 bytes | O |
| Run t4, same binary, had no mismatch in 924 V and gave a complete clip | O |

The window is short and depends on how QEMU shares its thread between the four CPUs. That makes the fault random.

### 6.3 Fault 2, the V period

| Evidence for 16.68 ms | Mark |
|---|---|
| The firmware halves every difference of the event counter (`0xF3C300E0`) before it uses it as microseconds, for example for the log text "start delayed ... us". The counter therefore runs at 2 MHz. The V constant `0x8257` = 33367 is then 16.68 ms | D |
| The other two constants, 40000 and 41708, become 20.00 and 20.85 ms: 50 and 47.95 per second, twice 25 and 23.98 | D |
| The PCM reader works with one call per V. It accepts a block of 1,536 samples when the block ends 800 to 1,600 samples ahead. The window is 800 samples wide, which is one V at 59.94 Hz. For the other rates the numbers are 960 and 992, or 50 and 48 per second | D |
| MP4 30p takes one picture every 2 V. With 33.37 ms that gave 15 pictures per second | O |
| The lens check treats 16,666 us after a V as its end, and its reply windows only fit a 2 MHz counter ([fidelity report](RE_EMULATOR_FIDELITY.md) section 17) | D |

What the old period did to the sound (run d1): the DMA passed one block more than the reader every 24 V or so. The reader needs to be one or
two blocks ahead. At a distance of 0 it reports "no data" until the DMA has gone round the ring of 33 blocks. Sound packets therefore came
for about 24 V and were missing for about 32 V. In d1 the recording asked for V `0x782` as its start. The reader had stopped at `0x76D` and
came back at `0x78C`. The start command `0x41` never reached SA3, and the file had 0 bytes. [O]

The earlier report [movie/0003](<../movie/0003. record-dataflow-and-playback-paths.md>) describes the same misses. It looked for the cause in the
ring wrap.

The statement in [RE_LIVEVIEW_PIPELINE](RE_LIVEVIEW_PIPELINE.md) that one V is one engine frame remains right. Only the length of that V was wrong, and
the engine frame has the same factor. The 1 MHz clock in [RE_ENGINE_TICK](RE_ENGINE_TICK.md) was marked as a hypothesis there.

### 6.4 The patch

`movie-record.patch` in `packages/emulator/state/recovery/emu-track/movmode/`, against the working tree. Four files.

| Change | Default |
|---|---|
| `cxd90014_evsel.c`: source 30 is raised when the guest acknowledges source 29. The handler acknowledges before it calls the routines, so the second interrupt always follows them. No time constant is needed | always on |
| `-M v60=on`: V of 16.68 ms in SYSV, 2 MHz event counter, and a doubled Sgc1 clock so that a live-view frame still equals one V | **off** |

`v60` is off by default because it doubles the engine work per second for every mode. **Use it only with a fixed clock rate,
`-icount shift=1,sleep=on`.** With `shift=auto` the guest is overloaded and still capture failed in two of two runs (section 6.5). Recording also
needs the options in `part2c-menu-walk/mp4-args` and, for playback, `-M movie-play=on`.

Not known: the real distance between sources 29 and 30 [I], and the real Sgc1 clock (54 MHz is the value that fits) [I].

### 6.5 Results

**What these clips prove.** The encoder model puts the same stored colour-bar picture into the clip for every encoder completion, and the
microphone is a sine tone. A complete clip therefore proves the recording sequence, the timing and the file structure. It does **not** show
that the live picture was encoded: all frames of a clip are identical. [O]

Acceptance runs. Fixed shift 1, `v60=on`, `movie-play=on`, about 35 s of host time between the two presses, clock lag 0.00 s in every sample. All [O].

| Runs | Binary | Load at start | Result |
|---|---|---|---|
| v1, a1–a8, from Movie standby | fix on the older overlay | 4.4–7.3 | **9 of 9 complete**: 270 to 315 frames, 9.0 to 10.5 s, sound within 0.02 s of the picture, no decode error, back in Movie standby (funcMode 8) |
| f1, from Movie standby | final patch on the current overlay | 5.0 | complete, 315 frames, 10.5 s, funcMode 8 |
| p1, from P | final patch on the current overlay | 4.5 | complete, 300 frames, 10.0 s, back in P (funcMode 2) |

None of these 11 runs had a lost V, a failed buffer request or a System Error. Run v1 counted exactly 2.0 V per picture, and its PCM reader
stayed one or two blocks ahead all the time.

Stock regression (`a5k_regress.sh -n 1 -c`) with the final binary. All [O].

| `v60` | Clock rate | Result |
|---|---|---|
| off (default) | `auto` | **0 failed checks** |
| off | fixed shift 1 | still, playback, power save and USB pass. Only the clock-rate check fails, which a fixed shift must do |
| on | fixed shift 1 | the same as the row above: only the clock-rate check fails. The still was written after 5 s |
| on | `auto` | **4 failed checks in each of two runs.** No still was written in 300 s either time. Other failures moved between the runs: menu steps, wake, playback, shell |

The clock was at shift 3 and 4 in the last case. That is the overload of section 0, so this is a load effect and not a wrong clock. [I], from the
pass at fixed shift 1.

### 6.6 System Error and the LDEC patch

No effect of the LDEC patch on System Error was shown. Both binaries are from before the recording fixes; they differ only in the LDEC patch.

| Recordings from Movie standby, [O] | With the LDEC patch | Without it |
|---|---|---|
| Alternating series: traced, `-icount shift=1`, load 2.9 to 5.0, clock lag 0 | 6 runs: **0 System Error**, 2 complete clips | 6 runs: **0 System Error**, 1 complete clip |
| Earlier runs: no trace, not alternating | 7 runs: 3 System Error | 4 runs: 0 System Error |

- In the earlier runs the error came during the recording (35 s after the start) or at or after the stop, never in standby. [O]
- All runs together give 3 of 13 against 0 of 10. That can be chance (one-sided exact test: 0.16). The two series ran under different
  conditions, so the sum is only a rough guide. [D]
- Recordings failed with both binaries, 4 of 6 and 5 of 6. [O] The causes should be those of sections 6.2 and 6.3; they were not traced again run by run. [I]
- One of the two complete clips with the patch came from a run that was still in the recording mode (funcMode 9) at the end. [O]

A small effect cannot be ruled out with six runs each.

### 6.7 Corrections to other reports

These were not edited.

| Report | Statement | Now |
|---|---|---|
| movie/0004 section 9.6 | no 59.94 V exists, because the table holds 33,367, 40,000 and 41,708 us | those numbers are half microseconds, so the first one is 59.94 V/s. The half speed of 60i clips should have the same cause [I]. With `v60`, AVCHD recordings are complete (section 6.8) |
| movie/0003, PCM gaps | the gap comes from the ring wrap | the wrap sets its length. The cause is the V period |
| RE_ENGINE_TICK, RE_LIVEVIEW_PIPELINE | the event counter runs at 1 MHz, V = 33.37 ms | 2 MHz, 16.68 ms |

### 6.8 Every second MP4 recording failed

Found after the first patch: from P, recordings 1 and 3 of a session were fine, 2 and 4 showed REC without a time and left no file.

**Cause: the SD card model was too fast.** A write took no guest time. The recorder then finished the file before the engine had stopped
its encoder. On that path the stock recorder ends in a state that ignores the next start. The stop of the failed recording leads it out
of that state, so the third recording works again. No engine state was left over from the previous recording.

| Fact | Mark |
|---|---|
| At the second MOVIE press the recorder state machine (`libObj.so`, `ObjMovieRecorderCore`) is in state 14, "stop ready". A working start needs state 1, "idle". State 14 has no entry for the start message | O |
| A stop in P uses the "conclusive" stop (message 0x2005). Its first state drops the event "recording complete" (0x1000000D). If that event comes after the pins are closed, the recorder goes 20 → 18 → 19 → 14 → 1. If it comes before, it goes 20 → 14 and stays there | D, both paths O |
| Model without write time: the last of the 34 writes ends 161 ms after the first. "Recording complete" comes 0.1 ms after the stop answer, before the pins close: state 14 | O, guest time |
| With 10 ms per write the writes take 428 ms. The stop answer comes at write 18 of 34, "recording complete" 233 ms later: state 1 | O, guest time |
| Movie standby uses the normal stop (0x2003), which has no such trap: 3 of 3 recordings worked before the fix | O |
| AVCHD from P uses the conclusive stop too, but its clip database is written after the pins close: 2 of 2 worked before the fix | O |
| The fault does not depend on the length (22, 14, 12 and 10 s) and not on `trick-play.patch`: a binary without it lost recording 2 of 3 | O |

An earlier test with 5 ms per write had failed as well and was first read as a refutation. It was just below the limit:

| `sd-write-us` | Complete recordings (P, MP4 12M, one session each) |
|---|---|
| 0 | 2 of 4 |
| 2000 | 2 of 4 |
| 5000 | 3 of 4 |
| 7000 | 4 of 4 |
| 8500 | 4 of 4 |
| **10000 (default)** | **6 of 6** |
| 20000 | 4 of 4 |

All [O], clock lag 0, load up to 5.4. The limit is a race, so it moves with the number of writes.

The patch gives the SD host model (`hw/sd/sdhci.c`) a card busy time after each write command: "transfer complete" comes when the card
has finished. `-M sd-write-us=N` sets it. The default is 10000, 0 is the old behaviour. The WLAN host keeps 0.
**10 ms is not a measured value of the camera or of a card.** [I] It was chosen with margin above the limit found here. The camera may have
the same trap with a very fast card; that was not tested.

**Results with the fix and commit 57dd575 (the new MP4 picture recorder), all [O]:**

| Session | Result |
|---|---|
| P, MP4, 22 s on / 16 s off, six recordings (binary without the change of 6.9) | 6 of 6 complete, 6.0 to 6.5 s each, no decode error |
| Control: final binary with `sd-write-us=0`, four recordings | 2 of 4 (numbers 1 and 3), so the new picture recorder neither caused nor hid the fault |
| Movie standby, MP4, three recordings (before 57dd575) | 3 of 3 complete |
| P, AVCHD, three recordings | 3 of 3 complete, 2.9 to 3.4 s each (12 s of host time between the presses), no decode error |
| Stock regression (`a5k_regress.sh -n 1 -c`, default options) | 0 failed checks |

**The magenta band** (about 27 lines, top of the live view) is a separate effect. It is not tied to failed recordings: it also showed in
complete ones. It is the diagnostic option `cxd90014-aif.spica-output-marker=on`, which writes `0x5A` into an 88,000-byte SPICA input span. See §6.14.

- Our YC layout turns `0x5A` bytes into exactly the colour on the screen, `#D800F9`. [D, O]
- 88,000 bytes are 61 lines of 1,440 pixels at one byte per pixel, or 27 panel lines. [D]
- With the option: band in 26 of 67 different panel pictures of one session. Without it: 0 of 30, and 6 of 6 recordings complete. [O]

Leave the option out. Nothing in a recording needs it. It has been removed from the example in `packages/emulator/docs/BUILD_LINUX.md`.

### 6.9 MP4 with Audio Recording Off

Audio Recording Off alone (Backup `0x01070789` = 0) is enough to break the recording. Wind Noise Reduction and Auto Slow Shutter were at
their defaults. [O]

| Fact | Mark |
|---|---|
| The firmware records sound in this mode too. It starts the sound capture and sends the normal start command `0x41` to SA3 | O |
| One word of that command differs: the third parameter (`+0x14`) is 1 instead of 0 | O |
| The model accepted only the exact stereo command with 0. It left the command unanswered, so no AAC packet ever came | O, D |
| The MP4 multiplexer needs sound records for every write, also in this mode. Without them it writes no picture either, and gives up after 600 tries in a row. A file with only a header, or with 0 bytes, is what remains | D |

So the guess in the report was right: the model lacked the sound packets that close the stream. The parameter is read as "mute" [I]. The
patch accepts it and encodes silence, for AAC and for AC-3. The multiplexer rule shows that the file must have a sound track. That the
camera puts pure silence into it is [I].

| Session, all [O] | Result |
|---|---|
| Without the fix, on 57dd575 | The recording ended by itself 23 s (host time) after it had started and left 1,289 bytes with a THM. The next MOVIE press started a second one: 1,289 bytes, no THM |
| P, MP4, four recordings | 4 of 4 complete, 6.0 to 6.5 s, silent sound track, no decode error |
| Movie standby, MP4, two recordings | 2 of 2 complete |
| P, AVCHD, two recordings | 2 of 2 complete, silent AC-3 track |

**On the guarded CFW**, merged build, marker option out [O]: four MP4 recordings from P in a row, then Audio Recording Off in our own menu and
two more. All six files are complete and decode without an error. The last two have a silent sound track, and our screen shows
the "microphone off" mark during them. The guarded NAND was the same before and after. The magenta band did not appear.

The patch for 6.8 and 6.9 is `movie-second-rec.patch` in `packages/emulator/state/recovery/emu-track/movmode/`, against 57dd575. The SD
part changes an upstream QEMU file, so it is an edit of `patches/qemu-v10.1.0-sony-a5000.patch`. QEMU must be set up again after it.
The limit of section 6.5 holds here as well: the encoder model writes a test picture, not the live view.

### 6.10 S31 Auto Slow Shutter under controlled stock metering

A disposable stock trial used the 8928368 candidate emulator (SHA-256
prefix `d5c3b1c3`) with electronic-kit lens and live OPD metering. Physical
keys selected Movie Program Auto. The panel showed Movie P with ISO 250,
and Backup read `0x010708BF = 13` and `0x01070314 = 01`. The test changed
the OPD QOM property `x-live-metering` without changing the scene layout.

| S31 and phase | OPD level | First grid cell words | Stock shutter display |
| --- | --- | --- | --- |
| On, bright standby control | 80 | 768, 13360, 14839 | 1/50 s at F3.5 |
| On, dark standby and advancing REC | 1 | 768, 630, 700 | 1/30 s at F3.5 |
| Off, dark standby and advancing REC | 1 | 768, 630, 700 | 1/30 s at F3.5 |

The factory On value `0x01070A5D = 01` became `00` after confirming Off in
the stock menu. Both dark recordings showed the recording counter
advancing. The display renders the shutter from `@M00B` info selector
53, fields `0x1B8/0x1B9`, via `viewUnified2+0x2243E8`. The P2S
packet snapshots lacked complete timing fields, leaving the display
as the measured shutter observable. The separate native apply path
identified statically is the movie model request with parameter
`0x250`, followed by ObjCamera command `0x767C` at
`libObj+0x51B234`.

The bright control established that the stock display responded to a
metering change. At the tested dark level the stock display showed the
same shutter for On and Off. Downstream S31 parity remains open because
this fixture did not yield a distinguishing stock control. The guarded
comparison was skipped. Sony describes the setting as a low-light
recording option in Movie Program Auto and excludes Movie shutter
priority and manual exposure.
[Sony ILCE-5000 Help Guide](https://helpguide.sony.net/gbmig/44879441/v1/en/contents/TP0000226601.html)

Local panel, OPD and Backup evidence is in `goal-s31-exposure/` under
emulator recovery.

### 6.11 S32 native MP4 with Audio Recording On and Off

The paired replay used QEMU `225ab747…`, Manual exposure,
Movie Button Always and the native 1440 × 1080 MP4 profile.
The tested AVC/SA3 model uses a test picture and a 1 kHz
AudioIp capture source. The guarded side used ARM release
`1f82aeb` (UI `75a5900c…`, resync `8f72be8f…`),
launcher `a2e6b4a` and typed guard `0bf0f92`.

Both sides physically confirmed Audio Recording On, then
used the Movie button to start and stop a clip. They
reopened Audio Recording, highlighted Off and confirmed it
before recording a second clip. The full Backup comparison
matched only `0x01070789 01 → 00`, without exclusions.
Read-only snapshots of the active native SA3 start command
`0x41` supplied the recording-side check. Its mute word at
`+0x14` was zero in On and one in Off on both sides.

All four MP4 files passed strict H.264 and AAC decode. Both
On clips carried the nonzero 1 kHz model signal. Both Off
clips retained 48 kHz stereo AAC, with 191,488 decoded
stereo frames of exact silence in each and matching PCM
hashes. The two Off clips each had 120 H.264 frames and
187 AAC frames. The stock and guarded On clips ran for
different durations, yielding 135 and 105 H.264 frames.
The common 105 On frames and all 120 Off frames matched
at corresponding video frame numbers. Both FAT32 copies
matched per card and all four original stills were unchanged.

Both machines reached lever suspend. The guarded overlay was
clean with `01070789=00`. Its suspend and quit NAND hashes
matched. The guard-up launcher completed, and the shell
session ended before writing the initial NAND hash, so this
paired run establishes the media and settings result and
the suspend-to-quit NAND interval. Logs and media audits
are under `gallery-focus-integration/part2c-s32-audio/` in emulator recovery.

A guarded cold repeat on the same card read native On before
launch and restored Off from the SD overlay. The physical On
and Off confirmations each changed only `01070789` across
16,033 Backup properties. Both new MP4s decoded with 120 H.264
frames and 187 AAC frames. On carried the 1 kHz signal. Off
produced the same PCM hash as the paired run. The previous
movies and thumbnails were byte-identical. The FAT32 copies
matched and the overlay was clean with `01070789=00`. NAND
SHA-256 `313d9248d4bc…` matched at guard-up, lever suspend
and after QEMU quit.

### 6.12 S33 Wind Noise Reduction during native MP4 recording

The paired S33 replay used the same stock MP4 profile, 1 kHz
AudioIp fixture and guarded launch bundle as §6.11. Both
sides physically confirmed Wind Noise Reduction On, saved a
movie, highlighted then confirmed Off and saved another.
Audio Recording stayed On. Across all 16,033 Backup
properties, Off confirmation changed only
`01070144 01000000 → 00000000`. Highlighting Off left
the properties unchanged.

The active native SA3 start command `0x41` retained mute
`+0x14=0` for all four clips. Readbacks of the AudioIp
registers at offsets `+0x2c00`, `+0x3000`, `+0x3400`,
`+0x3800`, `+0x3900` and `+0x3c00` and their sampled
neighboring words matched across the two choices while
recording. The same reads distinguished recording from
standby at the path control registers.

All four files strictly decoded as 1440 × 1080 H.264 and
48 kHz stereo AAC. Both stock clips and guarded On had
120 video frames and 187 AAC frames, with identical decoded
PCM. Guarded Off ran longer with 135 video frames and 211
AAC frames. Its first 190,467 decoded stereo frames matched
the other clips, with differences in the final 1,021 frames
of the shorter clips' shared duration. The measured 1 kHz
amplitude was 5217.44 in all four. The first 120 video
frames matched between stock and CFW in each setting.

The generic ADF wind request route uses `libObj+0x19DF80`
to pass the saved boolean to `AdfCh::InSetWindNr` with
notify ID `0x2D0117`. The `libBizFw2+0x22F0C` emitter
encodes ADF `0x2004/0x0441` with the boolean at `+0x08`
of its 16-byte message. The separate low-cut request
uses `0x2004/0x0422`. The av-cam reply helper
`0x43575A04` keeps successful replies in separate
wind and low-cut bytes at `+0x3D` and `+0x3C`.

Both FAT32 copies matched per card and the four seeded
stills stayed byte-identical. The guarded overlay was clean
with `01070144=00000000`. Guarded NAND SHA-256
`4c60b540ea68…` matched from guard-up through lever suspend
and QEMU quit. Artifacts are under
`gallery-focus-integration/part2c-s33-wind/` in emulator recovery.

#### S33 dispatch and the emulator PCM receiver

A passive stock trace in emulated Movie Manual observed both physical menu
confirmations at `libObj+0x50A502`. Off passed `r1=0`, On passed
`r1=1`, and both passed selector `r2=2`. The same two calls reached
`libObj+0x50A58A` with MovieRec command `0x3430/0x2013`. Static
disassembly gives parameter IDs `0x2015` for the boolean and `0x2017`
for the converted selector. The MovieRec initialization path at
`libObj+0x50CD18` reads Backup key `0x01070144` and calls the same
setter with selector 2. The neighboring `0x3430/0x2029` command with
parameter `0x2022` reads Backup key `0x01070CC5` and stayed zero during
entries into Movie mode with either S33 value.

The stock boot trace observed the ADF initialization queries cache wind
`0x0441=0x80` and low cut `0x0422=0x81`. The probes at the generic
ADF emitter and the AV-side reply helper had zero hits during the
physical-setting and recording windows. The positive setting trace
ends at the MovieRec dispatch. The downstream treatment of its
`0x2013` command remains unverified.

Two separate native MP4 recordings started with the physical Movie key
in still Manual. Both selected AudioIp capture mode `0x7C` with DMA
base `0x8FAE0800` and size `0x31800`. Both native SA3 AAC setups
selected the same PCM base `0x8FAE0800`. The recorded AAC start command
and the sampled AudioIp filter register window matched byte for byte.
In `cxd90014_regfile.c`, `audioip_capture_tick` writes the fixed sine
as PCM directly into this DMA buffer, which SA3 consumes at the native
descriptor address. An acoustic attenuation check requires a separately
measured or modeled filter response and suitable low-frequency input.

The two saved files, `MAH06488.MP4` (On) and `MAH06489.MP4` (Off),
strictly decoded to 135 H.264 video frames and 211 stereo AAC frames
each, with byte-identical decoded signed 16-bit PCM. The stock guest
suspended via the lever. Both FAT32 copies and all six original media
files matched after QEMU quit.
Artifacts are under `goal-s33-adf-native/stock/` in emulator recovery.

### 6.13 The native Movie P panel buffer

A passive QEMU comparison kept the §6.11 recording options, kit lens, and
`cxd90014-aif.lv-source=bars`. Physical controls selected Movie Program Auto
from still P. A short trace window recorded `cxd_aif_start`, `cxd_aif_done`
and `cxd_aif_inject`. The panel layer, DMA and sampled physical frame
memory were read with HMP `xp`.

Stock still P showed color bars. RC group `0xF3881000` completed local
channel 3 and the existing bars fixture repeatedly wrote 0x400 bytes by
516 rows to bus `0x0CE00000` and `0x0CF34000`. VPH channel 51 read the
same frame buffers through the DRAM aliases with row padding 0x80.
Its layer register at `0xF3440144` was `0x01000233`.

Stock Movie P standby showed the native OSD over black. RC channel 3
stopped running. Its former descriptor remained programmed, so polling
that descriptor alone would not show the transition. RC local channel 1
started and completed with channel 0 (completion mask 0x3) and alternated
between `0x13D00000` and `0x13FB0800` with 0x600 bytes by 1018 rows. The
existing bars source produced no injections. VPH channel 51 instead pointed
to `0x9D400000` or `0x9D600000`, with 0x5C0 bytes by 1080 rows and layer register
`0x02000233`. That row size and height were also programmed in the VPH
YC decoder. The 96 sampled words per active RC channel 1 destination and per
VPH panel buffer were zero. The same sample of the old still buffers still
had 84 nonzero words. Active REC retained the same geometry and used another
VPH address, `0x9DA00000`.

The recorded AIF starts do not name the producer of the 1080-row plane.
The RC channel 1 destination and geometry differ from the panel descriptor.
Extending the still source to that channel would leave the transport from
its destination to the panel plane unverified.

The guarded replacement matched the stock transition with the same QEMU
binary. In its Movie P sample, all 15 RC jobs used local channel 1 and
completed with mask 0x3. The panel and RC output samples were zero. Physical
controls returned the guarded camera to still P, restored RC channel 3
and the matching VPH DRAM alias, and brought back the bars. See
[replacement §7.49.147](../../../packages/custom-firmware/docs/RUNG2_IMPLEMENTATION_SPEC.md#749147--movie-p-panel-source-parity).

A second stock probe included CamCore descriptors and a three-second trace
during advancing REC. CamCore group `0xF3002000` channel 4 (start control
`0x803`) wrote the same IIB slot 0 that RC group `0xF3881000` channel 0
read (start control `0x2803`). Both programmed IIB address `0x60000000`
and the same descriptor geometry. The still P control used 0xD80 bytes
by 516 rows. Movie used 0xE28 bytes by 1018 rows. RC local channel 1
used the 0x600-byte output width throughout those Movie samples.

SPICA's IIB descriptors selected slots 1 and 2, separate from CamCore
slot 0. The trace showed 33 local channel 2 starts at `0x10A9A980`,
all with a contiguous 0x157C0-byte descriptor and zero stride/count
fields. VPH channel 51 sampled `0x9D400000`. All 715 MDMA copies
in that window went to RC MMIO registers. See §6.14 for the direction
of each SPICA descriptor and the implication for the panel writer.

### 6.14 Movie SPICA DMA direction and the missing panel handoff

The direction byte of the native AIF table at `0x43B278D4` is zero
for memory or IIB reads and one for writes. For the same firmware,
RC `0x1A` is a write to the known still scanout surface, RC `0x17`
reads the CamCore stream, and VPH `0x33` reads the panel surface.
The Movie trace uses the following SPICA unit 0 entries.

| Global AIF channel | Local channel | Descriptor | Direction |
| --- | --- | --- | --- |
| `0x2D` | 0 | `0xF3811200`, IIB selector 1 (`0x10803`) | read |
| `0x2F` | 1 | `0xF3811280`, IIB selector 2 (`0x20803`) | write |
| `0x2E` | 2 | `0xF3811300`, DRAM (`0x3`) | read |

The driver `0x43896374` packs the IIB selector from parameter byte
4, sets control bit 11 and writes the IIB bus address `0x60000000`
when parameter byte 5 is 3. A one-slot match accounts for the
known CamCore-to-RC case, but the selector alone does not identify the
Movie sink. A direction-aware census of the prior active REC
window found 33 starts on both ends of slots 0 and 3. Slot 1
had 33 SPICA reads and no observed AIF writer, while slot 2 had
33 SPICA writes and no observed AIF reader.

On a fresh disposable stock replay, Movie P ran and physical REC
reached a panel descriptor at `0x9DA00000` (0x5C0 × 1080).
A read-only function trace caught 45 calls from the SPICA path-B
programmer `0x43ABC35E` (return site `0x43ABC4E0`) into
`0x438DCB78`, which programs global channel `0x2E` with the
caller-supplied DRAM address and byte count. Of these calls,
44 selected `0x90A9A980` and one selected `0x9DA00000`.
All requested 0x157C0 bytes. The retained active REC sample showed
the `0x10A9A980` bus alias on channel 2 while the panel sampled
`0x9DA00000`. Physical lever OFF reached native suspend.

The earlier panel/encoder-address overlap therefore identifies
shared input allocation for some jobs. It cannot identify SPICA as
a DRAM writer at that address. The old marker diagnostic made those
bytes visible by writing to an input span. It did not exercise the
hardware output route. The outstanding Movie route is the consumer
of the SPICA channel-1 output and its handoff to the 1080-row panel
surface. The follow-up in §6.15 locates its native APL programming.
Read-only artifacts are in
`packages/emulator/state/recovery/goal-movie-plane-descriptors/`.

### 6.15 Movie APL handoff from the SPICA output

A second read-only replay of stock Movie P on QEMU used the same
kit lens and recording options as §6.13. Physical mode and Movie
keys selected the scenario. Entry probes followed the frame
preparation call at `0x437E28C2` from `0x437E270C` to
`0x4369F248`. All 42 sampled APL jobs had input type 3 and selector 2.
The helper at `0x4369E2B4` encodes that pair as `0x62000000`, which
also appeared in the next job's input descriptor. This identifies
the native consumer of SPICA's IIB channel-1 output (§6.14).

For all 42 jobs, the destination in the setup descriptor at
`+0x34` and the native `0x436A2904` queue's translated bus
destination at `+0x08` addressed the same allocation.

| CPU address | Bus address | Jobs |
| --- | --- | ---: |
| `0x9D400000` | `0x1D400000` | 9 |
| `0x9D600000` | `0x1D600000` | 5 |
| `0x9D800000` | `0x1D800000` | 4 |
| `0x9DA00000` | `0x1DA00000` | 12 |
| `0x9DC00000` | `0x1DC00000` | 12 |

The distinct `0x436A260C` queue alternated between auxiliary
`0x1A690000` and `0x1A814400` addresses. Register writers at
`0x436A1328` and its adjacent entries selected the unit-0 bank
`0xF3851C00`. The probe at `0x436A046E` caught 42 starts
with value 1 for `0xF3850500`. Physical lever OFF reached native
suspension. Artifacts are in
`packages/emulator/state/recovery/goal-movie-apl-route/`.

A paired guarded-replacement standby replay used combined ARM host
`e3fb2ee1d6834e8221156f90b03cd72b` and confirmed function mode 14.
The caller's stage wait expired after 150 seconds under host load.
A subsequent read found native continuation receipt status 0, the
running UI and an active guard before physical mode selection. The
filtered trace paired 214 complete APL starts with input type 3,
selector 2 and the translated destinations `0x1D800000` and
`0x1DA00000` (107 each). The separate VPH sample in this run still
referenced the preceding still descriptor. The run verifies the APL
job route without a new Movie scanout frame. Guard-up, suspend and
post-quit NAND hashes matched the baseline, all 12 existing media
payloads were identical, and both FAT copies, guard headers and the
overlay flush marker passed. Artifacts are in
`packages/emulator/state/recovery/goal-movie-apl-guarded/`.

This establishes the native Movie APL submission from SPICA's
selector to the panel/encoder allocation. A complete modeled
transfer still needs a source for SPICA selector 1 and the Movie
APL frame-plane production, byte layout and completion behavior.
The observed APL destination alone does not justify writing a
full frame there from the existing still bars source.

### 6.16 Movie SPICA geometry and selector-1 control

A disposable stock replay traced physical selection of Movie P,
the REC start and stop keys, and the lever through native suspend.
Read-only probes at `0x438DAD68` and `0x438DC3B0` captured 56 complete
SPICA setup pairs. Both endpoint descriptors carried width `0x5A0`
and height `0x438` (1440 × 1080). The IIB initializer `0x43ABC822`
received selector 1 from `0x438DCBE7` for global AIF `0x2D` and
selector 2 from `0x438DCC4B` for `0x2F`. For both endpoints the
firmware supplied `0x2F7600` bytes, calculated as width × height × 2.
The trace gives the stream size and its dimensions. It does not
establish the luma and chroma order within the stream.

Before the physical mode selection, 43 still-view starts on
`0xF30A1000` channel 1 wrote selector 1 and 43 starts on
`0xF3041000` channel 0 read it. That active producer and consumer
both selected slot 3 in Movie P. The resize input read
`0x1A690000` or `0x1A814400` with 0x5C0-byte lines, identifying the
two APL auxiliary destinations in §6.15 as the resize inputs for
the detector path. The Movie interval had SPICA reads on selector 1
and no corresponding AIF write to that selector. The still interval
provides a positive control for detecting such an AIF writer.

The native RC submission at `0x438CB054` from `0x43771E63`
also confirmed the separate Movie DRAM destination. It used
CPU addresses `0x93D00000` and `0x93FB0800`, with geometry
`0x600` bytes by 1018 rows. The `0xF3881000` channel 1 starts used
bus addresses `0x13D00000` and `0x13FB0800` for those allocations.
The RC output and the APL-fed detector branch therefore do not
account for a selector-1 write at their observed AIF endpoints.
The follow-up in §6.17 identifies the producer in the separate RC
strip register bank.

Artifacts are in `packages/emulator/state/recovery/goal-movie-iib1/`.

### 6.17 Movie RC output 2 supplies SPICA selector 1

In a cold stock replay the firmware's IIB allocator at `0x43895F80`
granted slot 0 to owner `0x43` from the resource path at
`0x436FA9B1`. The still detector subsequently acquired and released
slot 1 under owner `0x4E` from `0x437711D9`. In Movie P the native
frame used the resource calls at `0x4377250C` to acquire two owner-`0x43`
leases. The first was selector 1 for RC output 2 and SPICA input.
The second was selector 2 for SPICA output and APL input. Movie
released the pair via `0x436FA093`; the detector moved to selector 3.

The RC packager `0x438D65FC` calls `0x438D4AD8` with the second
output descriptor. During Movie that block carried destination type
2 and selector 1 at `+0x08` and `+0x0C`. The compiler at
`0x43ABB454` selects IIB bus base `0x60000000` for type 2, and
`0x43ABB474` places the selector in bits 16–19 of the output control.
The firmware follows the RC submission with the SPICA call at
`0x437E3170`, passing selector 1 as its input. These are the
observed producer and consumer of the same allocated route.

The internal RC output descriptors are delivered by MDMA unit 1
channel 0 to `0xF388B000`. The first strip in each of two guest frame
descriptors gave the following register image.

| Internal RC output 2 register | First strip | Last strip |
| --- | ---: | ---: |
| Control `0xF388B014` | `0x12803` | `0x10803` |
| Address `0xF388B018` | `0x60000000` | `0x60000B10` |
| Bytes transferred per row `0xF388B01C` | `0x90` | `0x30` |
| Skip after each transfer `0xF388B020` | `0xAB0` | `0xB10` |
| Last row index `0xF388B024` | `0x437` | `0x437` |

Each frame contains 23 contiguous strips, with 21 interior strips
of `0x80` bytes. Every strip covers 1080 rows and the transfer plus
skip equals `0xB40` bytes per row. This is the packed 1440-pixel
stream size independently measured at SPICA in §6.16. The adjacent
output-1 strip descriptor uses the separate `0x13D00000` or
`0x13FB0800` DRAM allocation. Its presence in the generic AIF trace
does not account for the internal IIB output-2 descriptor.

The guest's two native MDMA frame lists contain 94 records each.
The first head `0x91990180` links from its last strip to the second
head `0x91999980`; the second links back to the first. Both lists
have a valid final RC strip. The preparer at `0x43ABB474` uses the
remaining strip or band predicate from `0x43ABB35A` for control
bit 13. This bit is set for the first 22 strips and clear for the
last strip of each frame.

The QEMU MDMA loop copied the first 65 descriptors before returning
to the guest. Its last copy was a control word to `0xF3880044`.
The suspended VM retained next pointer `0x91990590` at
`0xF0103108`, the unprocessed 66th record. The visible RC strip bank
therefore held output 2 at address `0x60000710`, covering only the
first `0x790` bytes of the 2880-byte row when combined with earlier
strips. In the same snapshot, VPH's active Movie descriptor at
`0x9DA00000` used `0x5C0`-byte rows and final row `0x437`.

#### DMA request count and restart

A warm physical replay produced 15 Movie RC starts. Every start
programmed `0x2C` at RC `0xF3880044` via `0x43AB93E2` and called
the list starter `0x43917798` for global DMA channel 8 via
`0x43AB9776`. The starts selected the first and second ring heads
eight and seven times, respectively. The Movie RC stop path
`0x43ABA242` called `0x43AB977C` 15 times. If the DMA enable bit
is set, that helper sets pause bit 18, zeroes the next pointer,
clears pause and clears enable. The stock replay also entered
the RC AIF IRQ 40 handler `0x438CB804` between list starts.

The item builder `0x438D9E0C` adds `(transfer_words + 3) >> 2`
to the request count. The measured first-strip count `0x2C`
equals `1 + 31 + 2 + 2 + 1 + 7` for the six initial records.
Both native frame lists supply `0x0C` for each following strip
(`2 + 2 + 1 + 7`) and `0x2C` for the next frame. The count at
`0xF3880044` therefore describes four-word transfer groups,
with each item rounded up separately. The next link still
points into the ring when output 2 finishes the last strip.

A larger iteration cap would process later frames from the same
cyclic list. The RC can load the next strip in response to its
hardware request. Its timing relative to strip production and
the final AIF status needs verification before changing completion
behavior. The byte order of Movie RC's IIB payload and the SPICA
operation also remain open. The read-only allocator, submission,
DMA and panel artifacts are in
`packages/emulator/state/recovery/goal-movie-iib-lease/` and
`packages/emulator/state/recovery/goal-movie-iib-rc/`.

### 6.18 Movie RC request setup and the separate DRAM interrupt

The Movie RC submitter `0x43ABA5C6` used descriptor object
`0x43DFFFF4` in 17 cold QEMU submissions. All 17 used the same
programming order.

| Step | Firmware entry | Register or action |
| --- | --- | --- |
| 1 | `0x43AB93BE` | Set `0xF3880040` to `2` |
| 2 | `0x43AB93E2` | Set `0xF3880044` to `0x2C` |
| 3 | `0x43AB946C` | Set `0xF3886004` bit 19 |
| 4 | `0x43AB97FC` | Enable the output channel's interrupt nibble in the RC AIF group |
| 5 | `0x43AB9776` → `0x43917798` | Start global MDMA channel 8 (unit 1 channel 0) on the native frame list |

The Movie object never called the standalone start writer
`0x43AB9434`, which writes `1` at the RC sub-bank base. The MDMA
ring subsequently writes `0xF3880044` as shown in §6.17. The
RC stop path visits `0x43AB977C` and clears `0xF3880040`.
In the cold QEMU replay the helper took its already-disabled
branch, since the existing MDMA model had cleared channel enable.

The trace previously associated IRQ 40 with the Movie RC restart.
The more selective replay resolved all 46 IRQ 40 waiter dispatches
in the sampled Movie interval to object `0x43DFFEF4`. Its job
callback at `0x438D3420` used descriptor `0x43E00514`, whose
register map identifies the `0xF3883000` RC sub-bank. The Movie
IIB writer uses the `0xF3886000` and `0xF388B000` sub-banks.
IRQ 40 observed here services the separate AIF output to DRAM.
Its callback and status acknowledgement give no interstrip
ready observation for the IIB writer.

In a warm replay, 25 sets of instruction probes read back
`2`, `0x2C`, and `0x00080000` immediately after programming
`0xF3880040`, `0xF3880044`, and `0xF3886004`. The bit-19 helper
stores the volatile readback to a local stack word and returns.
It has no conditional wait or separate status read. A later
stop helper `0x43AB9444` set and read back `0xF3886008` bit 24.
The firmware's reconfiguration paths `0x438CDB70` and `0x438CEF7C`
each sampled that bit 73 times for the Movie RC object. Each
obtained three zero and 70 one results. The six clear-bit cases
then read `0xF388001C` bits 16–17 and obtained five values of 3
and one of 0. The callers use bit 24, the comparison to 3 and a
pending-job predicate to choose immediate or deferred changes.

An active warm REC snapshot showed `0xF3886004 = 0x00080000`,
`0xF3886008 = 0x01000000`, and `0xF388001C = 0x00030100` alongside
the native VPH `0x9DA00000` Movie descriptor. The MDMA model
still had a nonzero ring link and clear channel enable. The
register echo and the AIF interrupt establish the software
contract around the mode, while the RC hardware's request
assertion, request consumption and interstrip ready transition
remain unobserved. The warm run reached native suspend. Artifacts are in
`packages/emulator/state/recovery/goal-movie-rc-request/`.

### 6.19 One-frame Movie RC DMA diagnostic

A separate QEMU build added a diagnostic option for the observed
RC list. The ordinary model caps each synchronous list at 65
copies. The diagnostic recognizes the Movie RC list's initial
register write and follows it through the output-2 descriptor
whose continuation bit is clear. The existing completion signal
still fires when the synchronous copy loop stops. The experiment
does not model peripheral request pacing or RC pixel data.

QTest used a synthetic list with a second-frame sentinel. The
diagnostic reached the marked end and left the next link intact
without copying the sentinel. With the option off, the same
list hit the 65-copy cap. An ordinary DMA list hit the same cap
with either option value.

Two stock replays used the same diagnostic binary `cc701d661b40…`,
with the option off in the control. The 28 bracketed Movie P bursts
in each run completed 65 descriptors and 15 strips in the control,
and 94 descriptors and 23 strips with the option on. With the option
on, stock reached output address `0x60000B10` with control `0x10803`,
width `0x30` and 1080 rows. The live next link addressed the other
frame's head. The still P scene matched its input in both runs.
The Movie P captures were byte-identical between runs and the scene
remained black. Both reached stock suspension and preserved the full
SD image hash. This isolates descriptor truncation from the remaining
transfer of image data through RC, SPICA and APL.
The local patch, QTest, replay driver and traces are in
`state/recovery/movie-scene-mdma.rNkZ1w/` and
`state/recovery/movie-scene-mdma-control.TO6Zzm/`.
