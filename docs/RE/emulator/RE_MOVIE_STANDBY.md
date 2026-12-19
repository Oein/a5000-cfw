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

### 3.1 Recording from Movie standby is unreliable with and without the patch

Steps: dial to Movie, MENU open and close, movie button, about 35 s host time, movie button. Fixed shift 1. [O]

| Binary | Complete clips | Failed runs |
|---|---|---|
| Before | 1 of 4 (240 frames, 8.0 s) | two 0-byte files, one 1,289-byte file |
| After | 2 of 7 (270 and 240 frames) | one 0-byte file, four 1,289-byte files. One of these runs was stopped by hand |

- The failure exists without the patch, so the patch did not introduce it. The sample is too small to compare the rates.
- Three of the patched runs ended on the panel message "System error". The unpatched runs of this test did not show it. The unpatched
  binary did show it in another test, a clip recorded after a still with `shift=auto`. Whether the patch changes how often it appears is
  **open**.
- No mechanism for an influence is known. The decoder delivers the same data at the same point of guest time. [D]
- The cause of these failures was not investigated.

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
