# RE: why the shooting engine "never starts" with a lens attached, and what blocks the first shutter capture (fw 1.10)

Scope: with `lens=ekit` the emulated lens detached about every 8 s, the OSD showed `F--`, and the lens-dependent
parts of the engine never ran. The earlier diagnosis (`RE_LENS_EMOUNT.md` §11.8–11.10, §13) was "the AE-control unit
in av-cam never starts, so the body never sends the per-V blocks 03/04". This document shows that this diagnosis is
wrong. The real cause was the lens model, and it is fixed. The document then follows the shutter release past the
lens, up to the next hardware gate.

Method:
- static: Ghidra on av-cam (VA base 0x43541000, Thumb), capstone;
- runtime: QEMU gdb stub, the `a5ktrace` TCG plugin, QEMU trace events;
- reference: the public LexOptical E-Mount lens emulator (github.com/LexOptical/E-Mount) and its bus captures from a
  NEX-7 / A7 with real Sony and Zeiss lenses (github.com/LexOptical/E-Mount-Traffic-Samples).

Provenance tags: `[V]` = verified in the firmware or at run time, `[H]` = hypothesis or a value chosen by us. QEMU
branch `eng` (worktree `a5k-qemu-eng`), rebased on fid `3afcd23`. Commits:
- `203a607`: sync exchange, IRQ 126 edge;
- `6853091`: 300 µs lead;
- `25c89d9`: power-off exchange.

---------------------------------------------------------------------------------------------------------------------

## 0. Summary

| Question | Answer |
|---|---|
| Does the body run its per-V lens poll? | **Yes, always [V].** BL event dispatcher `43A4AA0C`: event 0 → `436B5EC8(1)` (send Info1 = block 03), event 1 → `436B5EC8(2)` (send Info2 = block 04), then `436B57D0`, the per-V "lens still answering" check. Both events fire every V with or without the fix. |
| Why were 03/04 never sent? | `436B5EC8` sends a class-1 frame only when the Info buffer is non-empty. The Info parts are filled by `436B5320(part)` only for blocks the lens declares in its block-01 capability bitmap (`436CC6B0(id)` = `lensInfo[1 + (id−1)/8]` bit `(id−1)&7`) [V]. **Our lens declared 1, 5–B, D, 10, but not 2/3/4**, so every Info frame had 0 bytes and nothing went on the wire. After 239 V without a sync reply, `436B57D0` detached the lens. |
| Is AE control (`436CFB70`, `4385BDB8`) involved? | No. `436CFB70` builds the lens-control templates for blocks **0x35 / 0x28**, not 03/04 [V]. `4385BDB8` is called from capture-sequence stage handlers (`43A8B0AA` case 3, `43A8AD1E`), not from the V loop [V]. |
| What does a real lens declare? | LexOptical's init block 01 bitmap is `FF 97 78 15 80 40 10`: ids 1–8 all set, then 9, A, B, D, 10, … [V, public capture of a real lens]. |
| What does the lens answer per V? | The body sends class-1 03 (Info1, 29-byte frame), then 04 (Info2, 22 bytes). The lens answers **04** with **two class-1 frames, 05 then 06**, sequence = body sequence + 1 [V, captures]. Block 05 = 1 + 96 bytes, block 06 = 1 + 39 bytes [V]: av-cam's variable-length parser (`436B7110`/`436B7128` → `436B6F74`) with field tables `0x43EDA3C0` (05) and `0x43EDA442` (06) and the stock field bitmap at `0x43E633D3` gives exactly these lengths, and they match the captures. |
| Second fault | GIC 126 (P0.5 = LENS_CS, lens → body) was **level**-triggered, and the GPIO model holds a pin interrupt for 1 ms. So the RX handler `43A4A730`, which takes the RX ring once per interrupt and treats it as one frame, re-ran during a frame and took partial frames: header NG, checksum NG and footer NG from `436B6030` on almost every frame. Made **edge**-triggered [H, same reasoning as for 98/99/101/102/125]. |
| Result | 03/04 every V, and 05/06 accepted every V. `436B6030` errors: **0 in 20 s** (68 before the last fix). **No detach for 75+ s of guest time** in 3 boots (lens state changes only at power-up). After a half press the stock OSD shows **`30"  F1.0  ISO 3200`** (before: `F--`). `F1.0` comes from the zero-filled 05 fields. |
| Shutter release with the lens | S2 now reaches **`CapStart 437C43A8` → `EnterCap 436F94A0`** (task 96). The capture job (task 72, `43853B80`) raises **S2REQ (p10.3)** to the sub-micro and waits forever (`4355DA30`, timeout −1) for the micro's **CaptureStartRes** (CAIF category 3, command 0) [V]. The emulator's sub-micro model has no command exchange, so no answer comes. **This is the next blocker: the "CA" (camera-adapter) side of the release handshake lives in the sub-micro.** |

---------------------------------------------------------------------------------------------------------------------

## 1. The per-V lens exchange (BL layer of av-cam)

### 1.1 Body side
- `43A4AA0C(event)` is the BL event dispatcher (`tbb` table at `43A4AA16`):

  | Event | Calls | Meaning |
  |---|---|---|
  | ev0 | `436B5EC8(1)` | send Info1 |
  | ev1 | `436B5EC8(2)`, then `436B57D0` | send Info2, then the per-V check |
  | ev2 | `436B5618` | |
  | ev3 | `43A4A680` | |
  | ev7 | `436B4E38` | send queue |
  | ev8 | `436B8698` | |
  | ev9 | `436B8738` | |

- `436B5EC8(part)`:
  - checks the power class `lensInfo(0x43CC5C30)+0x22 & 3`;
  - swaps the double buffer (`439934F4`, ready flag `0x43E75267`);
  - takes the buffer from `4399359C` and the length from `439935D0` (= `buf[idx+0x24]`);
  - a length of 0 skips the send (path `436B5FAE`) [V].
- `436B5320(part)` fills parts of the Info state at `0x43E2E7B4`:
  - parts sit at +4 / +0xC / +0x14, and state 2 means filled;
  - the writers are `43993478` / `88` / `98`, called with lr `436B5371`;
  - each part's byte count is added only if `436CC6B0(3)` / `436CC6B0(4)` reports the block as supported [V].
- `436B57D0` counts V without a valid sync reply. At 239 the lens is detached [V, run: detach every ~8.3 s].

### 1.2 Lens side (what the model now does)
- Capability bitmap: ids 1–11 and 13 and 16, i.e. 1–8 like a real lens [V captures] plus the ids we already answered.
- On a class-1 frame whose first block is **04**, the lens sends:
  - a class-1 frame with block **05** (97 bytes);
  - then a class-1 frame with block **06** (40 bytes);
  - both with sequence `b4 + 1`, and both with zero-filled fields [H: contents].
- Block 03 gets no answer [V captures].
- Timing per lens frame:
  - LENS_CS rises, data starts after a lead, then LENS_CS falls;
  - the 05 frame uses the existing reply timing;
  - the 06 frame follows 10 µs after the body has taken the 05 frame, with a **300 µs** LENS_CS lead [H]. LexOptical
    uses 40 µs, but at 40 µs about 1 in 5 06 frames were cut in two: the rising-edge interrupt was served after the
    first bytes were already in the ring (the det-mode round-robin quantum).
- RX parser `436B61D8`:
  - accepts class-1 frames;
  - error codes from `436B6030`: 3 = header NG, 4 = checksum NG, 5 = footer NG [V].
- Block 05 field table (`0x43EDA3C0`, bits per field id):
  - `0:8 1:1 2:8 3:3 4:10 5:28 6:2 7:6 8:1 9:2 A:8 B:6 C:6 D:6 E:1 F:6 10:3 11:3`;
  - fields 0–14 are present (stock bitmap `FF 7F`), which gives 96 bytes.
- Block 06 field table (`0x43EDA442`):
  - `40:2 41:11 42:9 43:4 44:6 45:7 46:45`;
  - fields 64–69 are present, which gives 39 bytes.
- After 06 with the current VD stamp, the body may send a class-3 frame through `436B51FC` [V static; not seen at run
  time].

### 1.3 GIC / GPIO
- Boot stub (`hw/arm/sony_a5000.c`, `a5k_write_stub`): ICFGR7 = `0x28000000`, so IRQ 125 and 126 are edge-triggered.
  The trace confirms the write (`gic_dist_write` c1c = 0x28000000) [V].
  - HMP `xp` of GICD ICFGR reads back 0, which is a read-side oddity of the debug path [V; not investigated].
- GPIO model `pulse()`: lowers, then raises the GIC line, so an edge inside the 1 ms hold produces a new rising edge
  for edge-configured inputs [H: the real GPIO block forwards each pin edge].

### 1.4 Power-off exchange (exposed once the lens stays attached)
- Before the fix the lens was detached most of the time, so the camera's power-off never talked to it.
- With the lens attached, APO stopped right after the body's last type-2 **0A** frame. The off data were written
  (factor 8), but the lens supply (P3.26) and UART mode (P2 +0x30 = 0x20) stayed on, the VM never suspended, and
  the BL V loop (`43A4AA0C`) had stopped [V, run].
- A real lens at power-off (LexOptical capture, SEL2870 on a NEX-7) [V]:
  - receives `0A` with all-zero data and echoes it back;
  - then receives `16 01` and answers `16 00`, about 550 ms later.
  - Its bitmap declares 0x16 (init01 byte 2 = 0x78).
- Model change:
  - 0A is echoed unchanged;
  - 0x16 is declared and answered `16 00` after the normal turnaround (the 550 ms is not modelled [H]).
- Result: the body sends 0A then 16, the lens is powered down, and the micro reports power off (factor 8, warm); the VM
  suspends 43 s after the 10 s setting was confirmed [V].
- Which of the two changes is strictly needed was not isolated: echoing 0A alone was not enough [V]; adding 0x16
  fixed it.

### 1.5 Not modelled yet (lens)
- Real content of blocks 05/06: focus position, aperture status, AF/MF switch, focal length. The OSD's `F1.0` is the
  zero field.
- The Focus Mode menu shows **MF** in this state. It is not known whether that is the clean-NAND default or forced by
  the lens fields [?].
- Contrast AF needs the lens focus drive plus AF evaluation values that change with the focus position. Neither
  exists, so a half press does not give a focus confirmation.

---------------------------------------------------------------------------------------------------------------------

## 2. The shutter release with a lens attached

### 2.1 Path reached [V, a5ktrace, P mode, MF, card with database]
1. Half press: shutter IRQ handlers `436FCC0C` / `436FCB84` (task 79 / 111) and the dispatcher `436FC844` (task 111).
2. Full press: task 70 (`436FCE40`, `43A5EA06`, …), task 97 (`437C2C28`, `43762D1C`, …), then task 96:
   `437C28D0` → `437C43A8(6, 1)` (CapStart, capture sequence 6) → `436F94A0` (EnterCap) → `437C4914` →
   … → `437CAD84` → `43A59FBC(ctx, 0, 8, 0x13)` → `43A6C240` (posts a job).
3. Task 72 runs the job `43853B80`:
   - progress log `43A59F86(ctx, 0xC0)`;
   - `4385E900(ctx, 1)`;
   - `43753224(0)` (= `CaifCom::SndEvent` cmd 0 = **CAP_REQ**) → `43699F88` sends message 0x13 to queue
     `0x1502C7`;
   - **`43753340(0)` (`CaifCom::RcvEvent`) → `4355DA30(q, &msg, −1)`**: blocks until a CAIF message of category 3,
     command 0 arrives.
4. Task 99 (sub-micro link, `4369A9CC`) handles message 0x13:
   - logs "S2REQ HI";
   - `43AC7734(10, 3)` sets the direction bit of **p10.3** (pin table `43D684C0/43D684C8` = port 10, bit 3), i.e.
     drives S2REQ (`RE_SUBMICRO_LINK.md` §0, row p10.3).
5. Nothing follows. `43853B80` never gets past `43753340`, so the exposure (`43858D80`), the Sgc1 one-shot and the
   develop pipeline of `RE_CAPTURE_COMPLETION.md` are not reached.

### 2.2 The CAIF release handshake (EN = engine, CA = sub-micro side)
Event names, from the log-name table at file 0x69A013 [V]. `(` = local event, `>` = micro → CPU, `<` = CPU → micro:

| Step | Events |
|---|---|
| Release | `(CaptureRequest` → `>CaptureStartRes` → `<CaptureSettingNotfy` |
| Flash | `>PrefireStartNotify` → `<PrefireStartRes` → `>PrefireEnableNotify` → `<MainfireValueNotify` |
| Lens | `>FocalLengthNotify` |
| Exposure | `(ExposureReady` → `>ExposureEndNotify` → `<ExposureEndRes` |
| Cancel | `(CaptureRequestCancl` |
| Read-out | `(ImageReadStartNotfy` → `(ExpReadyCompCancel` → `>CaptureDataComm` → `(ImageReadCompNorify` |
| Other | `ReleaseLock`, `ReleaseLock State`, `FElockStart/End`, `ExpBefore`, `ExpStartComp`, `>PupilPositionNotify`, `<DefocusValueNotify`, `S2REQ HI/LO`, `>EBCCalcNotify` |

These are carried by the sub-micro link's **command exchange**, category 3 (`RE_SUBMICRO_LINK.md` §1.3, §2.1):
- The rows for category 3 have 8 micro → CPU commands (type 2: cmds 0, 2, 3, 5, 6, 9, A, C) and 5 CPU → micro
  commands (type 1: 1, 4, 7, 8, B). That is exactly the 8 `>` and 5 `<` names above [V count; the per-command mapping
  is decoded only for cmd 0].
- **cat 3 cmd 0 = CaptureStartRes** [V]:
  - row 03: fn1 `4369A1E0` allocates max(len, 15) bytes;
  - fn2 `4369A248` copies the 8-byte header in front of the data, sends it to the EN queue and logs 0x121
    (`>CaptureStartRes`);
  - EN side `43753340(0)` checks category 3 and command 0, then stores the data pointer (msg + 8).
- The data layout of CaptureStartRes is not decoded.

So the mechanical release is a **handshake with the sub-micro**: it presumably runs the shutter charge and the
curtains, and it reports exposure end and read-out. On the real camera this is firmware on the micro. In the emulator,
`a5k_submicro_xfer` returns zeros for every 8-byte header phase, and nothing raises p3.17 or strobes p0.12 in answer
to S2REQ.

### 2.3 What has to be modelled next (spec, not implemented)
- In the sub-micro model, watch p10.3 (CPU output, "S2REQ"). On S2REQ high:
  1. raise p3.17, edge p0.12, and answer the header phase with `{x, 3, 0, 0, len, 0, 0, 0}`;
  2. on the next p0.12 edge, send `len` data bytes (RX-only phase) — the CaptureStartRes payload. Its format is still
     to be decoded: the EN-side consumers of `msg+8` after `43753340` in `43853B80`;
  3. drop p3.17, and keep the strobe quiet until the CPU is back in link state 4/1 (`RE_SUBMICRO_LINK.md` §1.3
     step 3).
- Then the later steps in order: read the CPU's queued `<CaptureSettingNotfy` (header byte3 = 2 poll), send
  `>ExposureEndNotify` after the shutter time, then `>CaptureDataComm`, and so on. Each payload needs its consumer
  decoded first. All of this is [H] until a real micro trace exists. This is an HLE of the micro's firmware, the same
  kind as the existing slot A/B replay.

---------------------------------------------------------------------------------------------------------------------

## 3. Tooling note: gdb breakpoints miss hits on CPUs 2/3

With the QEMU gdb stub (det mode, 4 vCPUs), software breakpoints (`Z0`) on code that ran on **CPU 2** were never
reported:
- the shutter IRQ handlers;
- `436FC844`;
- `437C43A8`.

The `a5ktrace` plugin logged the same addresses on `cpu2` in the same VM [V]. Code on CPUs 0/1 was reported normally
(`43A4AA0C`, `436B5EC8`, `43AC774C`). So **a zero count from a gdb breakpoint proves nothing**. Use the plugin; its
`fn=` file is reloaded at run time, so no reboot is needed. Earlier "never runs" claims made with gdb (for example
`RE_CAPTURE_COMPLETION.md` §6.4–6.7, "S2 detected but no capture") should be re-checked with the plugin.

Differential method used here: load ~41 k BL targets of av-cam as `fn=` probes with `fncap=2` while idle, add a
`#m` mark, press, and list the probes whose first hit comes after the mark. Note that rewriting the file resets the
counters.

---------------------------------------------------------------------------------------------------------------------

## 4. Acceptance (measured)

| Check | Result |
|---|---|
| 03/04 each V | yes, 3325 + 3325 frames in ~110 s (run l9) |
| 05/06 in the same V | yes; 05 is taken in one pull (`105/0/104`), and 06 is `48/0/40` in 753 of 753 after the 300 µs lead |
| RX errors (`436B6030`) | 0 in 20 s (68 before). On the rr-irq-hold base (fid `3afcd23`), counted with the a5ktrace plugin: **0 in 98 s**, 2724 Info2 events, 2724/2724 complete 05 and 06 pulls |
| `436B43BC(5)` per-V mismatch | 54 hits (2 per event) in 2724 V on the rebased build, about 1 V in 100, far below the 239-V limit |
| no detach ≥ 60 s | yes: 2 state changes (power-up) in 85 s (l9), and the same in c1/c2/c3 (> 3 min each) |
| aperture / shutter on the OSD | `30"  F1.0  ISO 3200` (SCN, half press), `1/640` (S), `F1.0 −0.3` (P) |
| lens-dependent menu items | Camera Settings page 3 (Focus Mode MF, Focus Area, AF Illuminator) are shown and selectable; not checked item by item |
| half press AF confirmation | **no** (MF, and no focus drive / AF evaluation model) |
| full press → JPEG | **no**: stops at the S2REQ handshake (§2) |

### 4.1 Regression (binary `b1ea40d5`, base fid `3afcd23`, det mode)
| Run | Result |
|---|---|
| `a5k_regress.sh -n 10 -s <db card>`, `A5K_LENS=ekit` | **0 failed checks**: boot, panel, jiffies/real 0.991, MENU, **APO 10/10** HOT, USB MTP reports ILCE-5000, card in/out, shell alive. 686 s |
| `a5k_regress.sh -n 5`, no lens | APO 5/5. USB failed only because the default `python3` lacks pycryptodome (environment). |
| Power lever OFF → ON, `A5K_LENS=ekit` | **10/10**: factor 7 warm off, HOT on, shell after 2–3 s, uptime continues, the lens handshakes again each time |

**Open: power-off is about 25 s slower with the lens.**
- Times from the key to the power-off:

  | | Lever off | APO (10 s setting) |
  |---|---|---|
  | lens=none | 11 s | 15–22 s |
  | lens=ekit | 34–36 s | 46–50 s |

- With the lens, the body's 0A/16 exchange is finished 1.7 s (guest) after the lever.
- Then nothing happens on the lens lines for about 30 s until the micro gets the power-off request:
  - P5.4 stays low;
  - the lens supply input never drops.
- This looks like a power-off timeout in the BL layer (the `[BL][HS]POWER OFF SEQ TIME OUT` string exists) [H].
- Candidates [H]:
  - the timing or contents of the `16 00` answer (a real lens answers after about 550 ms);
  - a lens-line event after parking that the body waits for.
- Not investigated further.

## 5. Reproduce
```
A5K_DET=1 A5K_LENS=ekit A5K_IRQHOLD= A5K_SD=<db card> packages/emulator/run.sh -M sony-a5000,shoot-mode=p \
  -plugin packages/emulator/tools/liba5ktrace.so,pc=0x437c43a8,pc=0x436f94a0,pc=0x43853b80 -d plugin -D cap.trace
# a5kkey.py key full 1500  -> CapStart / EnterCap / job 43853B80 hit, then nothing
```
