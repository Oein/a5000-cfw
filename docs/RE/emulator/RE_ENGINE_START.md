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
| Shutter release with the lens | S2 now reaches **`CapStart 437C43A8` → `EnterCap 436F94A0`** (task 96). The capture job (task 72, `43853B80`) raises **S2REQ (p10.3)** to the sub-micro and waits forever (`4355DA30`, timeout −1) for the micro's **CaptureStartRes** (CAIF category 3, command 0) [V]. The sub-micro model had no command exchange. **Now modelled (§2.3)**: the full CAIF handshake (S2REQ → CaptureStartRes/FocalLength/PupilPosition → exposure → ExposureEnd → read-out → CaptureDataComm/EBCCalc) completes 8/8, two-frame bursts included. The earlier "stall in 1 of 3" was a guest kernel crash caused by the model's own payload overruns (§2.4). After it, the FOPD develop completion (IDT frame end, flag 22 bit 0x400) and the develop CamCore pass also complete. The SA DSP stage is now passed too (§2.5, `RE_SA_JPEG.md`): with the SPICA units and the SA0 doorbell/JPEG HLE [H], a full press writes `DSC0xxxx.JPG` + `.ARW` through the firmware's own file path. |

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
  commands (type 1: 1, 4, 7, 8, B). That is exactly the 8 `>` and 5 `<` names above.
- EN side: `CaifCom::RcvEvent` `43753340(n)` accepts only category 3 / command `n` and stores the data pointer at
  `ctx4968 + 0x20 + 4n`. `CaifCom::SndEvent` `43753224(n)` is a switch over 14 local and outgoing events.
- The full mapping, decoded from `43753224`, the row table `0x43EA7534` (row index `byte_43BDB4D1[13·cat + cmd]`) and
  the log ids [V]:

| `SndEvent(n)` | What it does | Name |
|---|---|---|
| 0 | message 0x13 to the link task → S2REQ (p10.3) high | `(CaptureRequest` |
| 1 | queue cat 3 cmd 1, 22 bytes from `param + 0x40` | `<CaptureSettingNotfy` |
| 2 | set p7.15 | `(ExposureReady` |
| 3, 8 | message 0x12 → S2REQ low | `S2REQ LO` |
| 4 | queue cmd 4, 2 bytes | `<ExposureEndRes` |
| 5 / 6 | set / clear p7.13 | `(ImageReadStartNotfy` / `(ImageReadCompNorify` |
| 7 | clear p7.15 | `(ExpReadyCompCancel` |
| 9 / 10 | queue cmd 7 (4 B) / cmd 8 (10 B) | `<PrefireStartRes` / `<MainfireValueNotify` |
| 11 | queue cmd 0xB, 0xD2 bytes; never sent on this body: its predicate `43A63912` → `43A58EE2` returns 0 | `<DefocusValueNotify` |
| 12 / 13 | messages 0x20 / 0x21 | `FElockStart` / `FElockEnd` |

| Micro → CPU (cat 3) | Name | Minimum allocation (fn1) |
|---|---|---|
| cmd 0 | `>CaptureStartRes`: `data[0] == 0` accepted, bit 0 set = retry (up to 20 times), else error | 15 |
| cmd 2 | `>FocalLengthNotify` | 0x53 |
| cmd 3 | `>ExposureEndNotify` | 10 |
| cmd 5 | `>CaptureDataComm`: parser `43A6377E` copies `data + 0x20`, 0x4B0 bytes, only if `436BA680() == 2` | 0x608 |
| cmd 6 | `>PrefireStartNotify` | 0x18 |
| cmd 9 | `>PrefireEnableNotify` | 10 |
| cmd 10 | `>PupilPositionNotify` | 10 |
| cmd 12 | `>EBCCalcNotify` | 0xE |

In the emulator, `hw/arm/sony_a5000.c` posts category-3
commands 0 and 1 at capture request, 2 and 10 on CPU
command 1, 3 on exposure completion, and 5 and 12 on
readout. The current model has no producer for commands
6 and 9 and no handler for CPU replies 7 and 8. This
leaves the four-message native prefire exchange unmodeled.

- The two exposure lines are GPIO outputs of the CPU: **ExposureReady = p7.15** (pin variables `43D684DC/E0`),
  **ImageRead = p7.13** (`43D684D0/C4`) [V]. This matches the public a6000 decompile, where BIONZ toggles (7,15) and
  (7,13).
- The micro answers ExposureReady on **p0.16** (GIC 144). Handler `4369A970` reads the level through `43AC774C`:
  - high → slot-0 callback, log 0x134 `ExpBefore`. The capture job registers `43A8D776` there (`43753490(0, cb)`),
    which sets bit 0x40 of event flag 0x13;
  - low → slot 1, log 0x135 `ExpStartComp`.
- The two sequencers that drive it [V]:
  - `43A89824`:
    - stage 0: `SndEvent(0)`, `RcvEvent(0)`, check `data[0]`, then `4385E73C` builds the settings and
      `SndEvent(1)` queues them;
    - stage 1: `RcvEvent(2)`, then `RcvEvent(10)` if `+0x607` is set;
    - stage 5: `43A8BEFA` → `4385ECA4` registers the callback, `SndEvent(2)` (p7.15 high), waits for flag
      0x13/0x40;
    - stage 7: `RcvEvent(3)`, then `SndEvent(3)` (S2REQ low).
  - `43A8B554`:
    - stage 6: `RcvEvent(5)`, then wait for flag 0x400000 (timeout 1000);
    - stage 9: `RcvEvent(12)`;
    - stage 0xC: `SndEvent(6)`;
    - stage 0xD: release (`4385F018`).
- Non-flash order, so: S2REQ high → `>0` → poll `<1` → `>2` → `>10` → p7.15 high → p0.16 high, low → `>3` →
  S2REQ low → p7.13 high → `>5` → `>12` → p7.13 low.

So the mechanical release is a **handshake with the sub-micro**: the micro runs the shutter and reports exposure end
and the read-out data. On the real camera this is firmware on the micro, and no image of that firmware exists
(`0630_ca` in the update package is empty).

### 2.3 The model (implemented, `hw/arm/sony_a5000.c`, "CA" block)
An HLE of the micro's side of the handshake. The order is [V] (above); the delays and the all-zero payloads are [H].
- Inputs: the CPU's output latches p10.3 (S2REQ), p7.15 and p7.13 are wired to the model.
- S2REQ rising queues `>0` (15 bytes) and a poll for `<1` (header byte 3 = 2, 22 bytes).
- Each queued item goes out as a command frame (`RE_SUBMICRO_LINK.md` §1.3):
  - raise p3.17 and edge p0.12;
  - answer the 8-byte header phase with `{0, 3, cmd, dir, len, len >> 8, 0, 0}` (`len = 1` for a poll);
  - edge p0.12 again for the data phase;
  - when done, drop p3.17 and wait 1 ms before the next item.
- A received `<1` queues `>2` (0x53 bytes) and `>10` (10 bytes).
- p7.15 rising (while S2REQ is high) pulses p0.16 high for 2 ms, then low, and 10 ms later queues `>3`.
- p7.13 rising queues `>5` (0x608 bytes) and `>12` (14 bytes).
- Frame timing next to the 50 ms slot cycle:
  - the slot tick is held while a capture runs;
  - a command frame is not started in the middle of a slot A/B pair. If the last slot transfer was a slot A
    (128 bytes, first byte not 0x31), the model first gives the slot B strobe with p3.17 low and starts the frame
    2 ms later. Otherwise the CPU is in link state 4/3, sees p3.17 high on the slot B edge and aborts
    ("CamSioSnd InRel H").
- Strobe recovery: a lost strobe in the data phase is retried every 2 ms, and a header phase not answered in 5 ms is
  strobed again.
- **Payload room** [V constraint, H value]:
  - the receive allocator of each row (fn1, e.g. `4369A1E0` for cmd 0) asks the variable pool `0x43D684A0` for
    `max(len, minimum)` bytes (`4355DAA0`);
  - the driver then writes the 8-byte CAIF header plus `len` data bytes (SIO FIFO copy `43918FB8..43918FC2`);
  - the kernel serves a request of up to 20 bytes from its 32-byte uipc class (`osal_uipc` `3F04BD6C` →
    `3F04DE58`): 12-byte uipc header, so **12 bytes of room**;
  - it serves a larger request from a first-fit area that carves exactly `(size + 0x2B) & ~0x1F` bytes
    (`3F04BD48`, `3F04E0C8`), so the room is that size **minus 0x14**;
  - a longer answer overruns the block. A real micro must stay within the room, so the model sends:

| Command | Minimum | Room | Model sends |
|---|---|---|---|
| CaptureStartRes | 15 | 12 | 12 |
| EBCCalcNotify | 14 | 12 | 12 |
| FocalLengthNotify | 0x53 | 0x4C | 0x4C |
| ExposureEndNotify | 10 | 12 | 10 |
| PupilPositionNotify | 10 | 12 | 10 |
| CaptureDataComm | 0x608 | 0x60C | 0x608 |
- **Burst ordering** [H, required by the firmware]: when S2REQ rises again after `>ExposureEndNotify` but before the
  read-out data has gone out (continuous drive, S2 held), the model answers the new request only after `>12`.
  - Both capture jobs read one EN mailbox, and `RcvEvent(n)` drops a command it does not expect.
  - Answered at once, the second frame's `>CaptureStartRes` reached the first frame's read-out job (task 107).
    `43A8B554` stage 6 then used a NULL CaptureDataComm pointer (`[ctx4968 + 0x30]`) in `43A91560` and the kernel
    oopsed.

### 2.4 The crash that looked like a stall (diagnosis)
About one capture in three stopped somewhere in the handshake. Every time, the guest had died, not hung:
- the serial console showed Sony's exception monitor (`Exception>`);
- the four vCPUs idled;
- the link task no longer took p0.12 events.

The causes:

| Run | Fault | Cause |
|---|---|---|
| kn1, ko3 | `osal_uipc` pool alloc `3F04DE88`: free-list head = `0x241` / `0x253` | free-list link corrupted (below) |
| kq2, kt1 | mailbox ref `3F04B558/570`: mailbox object `0x4B000000` with a garbage lock word | the corrupted link handed the same memory out twice |
| kp1 | av-cam `4394AA00` (memcpy from NULL + 0x20) in `43A91560` | burst ordering (above) |

How the corrupt link was found:
1. An `a5ktrace` alloc/free replay (`3F04DE58` / `3F04DF70` / `3F04DF7C`) showed no double free or double alloc.
2. A store-value watch over the pool (scratch build of the plugin: every store size, every lane) found the only
   32-bit writer of `0x4B000000` to be the mailbox enqueue `3F04CCE0`, a legitimate message address.
3. A byte-level watch of word 0 of every pool block caught the SIO receive copy (`43918FB8`, `…FC0`, `…FC2`) writing
   bytes 0–2 of a **free** block. That block was the neighbour of the cmd-0 receive buffer (`4B2B4480`, data at
   `+0x14`, 15 bytes).
4. With the low three bytes of the next pointer `0x4B2B43C0` cleared, the link read `0x4B000000`.

Fix: the payload room rule above. The same rule showed that FocalLengthNotify at its minimum (0x53) overran its
96-byte block by 7 bytes on every capture, in the first-fit area. DMA models (MDMA, AIF, OPD, DMAC) were checked
with their trace events and never wrote the pool's physical range.

Fixes outside the model that the handshake needed:

| Fix | Why | Tag |
|---|---|---|
| GIC 133 (p0.12) and 144 (p0.16) **edge**-triggered (boot stub, ICFGR8/9) | As level inputs they re-entered about 30 times per strobe while the GPIO model holds the pin interrupt. The device's `/proc/interrupts` (private dump) has 188 298 on 133 and 376 054 on 204 (SIO ch3), exactly 2 per strobe (header + data), and 80 on 144: one interrupt per edge. | [V] counts, [H] config |
| p10.3, p7.13, p7.15 set as outputs at GPIO reset | av-cam drives the out latches but never sets the direction bits; the getter `43AC774C` reads the input register when the direction bit is clear. So the CPU read its own S2REQ back as 0, left command mode, and ran slot transfers in the middle of a capture. On the device the boot loader configures these pins. | [H] |
| SIO ch3 done IRQ after the transfer time (8.25 MHz + 2 µs) | It used to be raised inside the register write that starts the transfer. | [V] clock, [H] 2 µs |

### 2.5 After the handshake: develop, then the SA DSP stage

The capture context is `0x9CAAFE00` (frame 1) and `0x9CABA4E0` (frame 2). Progress is logged by `43A59F86(ctx, code)`.
With the handshake in place, frame 1 runs: exposure, read-out, CamCore start, KickFOPD `439739F0`, the release stage
`4385F018` (code 0x15). Then three gates followed, in this order.

**Gate 1: FOPD (IDT) develop completion, flag 22 bit 0x400.**
- Release stage `438583E0` waits on flag 22 for `0x04000400` (`43A59C7A(bits, 1)` = wait, then clear).
  - `0x04000000` comes from the slot-10 callback `43A59EBE(_, 10)`, from an interrupt path (lr `438D0759`).
  - `0x400` has a single setter, `43A59E6A` (`set_flg(0x16, 0x400)`). It is called only from the IDT event handler
    `43983798` → `43983020` [V]; the KickFOPD callback slot is `0x43E1D590`.
- KickFOPD writes the IDT event enables `+0x444` through `439A9CD0`:
  - `3` only when the job mode (descriptor `0x43E1D3D8 + 0x74`, word 0 of the kick request, `43ADA810`) is 4;
  - `0` otherwise, which is the shutter case [V].
- The old IDT model started a frame only with enables ≠ 0. So the shutter develop pass never ended and the release
  stage waited forever.
- The device's `/proc/interrupts` (private dump) has **82 813 on IRQ 72 against 82 853 on IRQ 36** (one per
  live-view frame), even though live view writes `+0x444 = 0` too.
- Model change (`cxd90014_idt.c`) [H]: event 2 (frame end) always interrupts, `+0x444` bit 0 adds event 1, and any run
  write starts a frame.
- Result: `43A59E6A` fires from `43983798`, the release stage passes, and the IDT interrupts once per live-view frame,
  as on the device.

**Gate 2: develop CamCore pass, flag 22 bit 0x4000 (task 115).**
- `4385B5F4..4385B650` builds a CamCore job with `43A3F4A0(handle, …, callback = 43A59DDA)` and starts it with
  `43A3F6DA` / `43A40058`, then waits for `0x4000`.
- The job's components are unit-1 (`0xF3100000`) memory-to-memory blocks at `+0x800 / +0x900 / … / +0xE00`; there is
  no Iif.
- It completed on the existing `campig` model: `43A59DDA` fired from `43A408C3`. No change was needed.

**Gate 3: the SA DSP stage (passed with SPICA + JPEG HLE, see `RE_SA_JPEG.md`).**
- The SA cores run Sony DSP programs from `/usr/sabin`. The entry PAs were matched against the files:

  | Start | Entry (bus) | Program | Arm | Model result |
  |---|---|---|---|---|
  | SA0 #9, #10 | `0x11E14080` | `sa_dfdet.bin` (face detection) | function, mask 0xFF | finished, no data |
  | SA2 #1, #2 | `0x11EE8200` | `sa_jpeg_enc_1unit.bin` (JPEG encoder) | function, mask 0xFF | finished, **no bitstream** |
  | SA0 after code 0xD7 | `0x11FE8200` | `sa_zima_startup_zma0.bin` (core boot) | install, state 1, **mask 0x80** | see below |

- Stage `43A8D590` (code 0xD7) leads to the loader `43922E78(0xD, prog 0x30)`. The loader boots SA0 through the
  state-1 arm `43925E44`, which enables only factor bit 7 [V].
  - The null SA raised 0x01, so the boot never completed.
  - The model now raises 0x80 for an arm with mask 0x80 and bit 0 clear [H]. The state-1 branch of `43925888` does
    not test the factor value [V].
- With that, the boot completed, but stage 0xD7 ran again and booted SA0 again: three times in a run. The capture
  then stopped with no DCIM folder on the card.
- **Resolved:**
  - Each SA0 boot was the JPEG driver being re-opened by a **whole-module retry** of the SDF still module.
  - The first failure was the **SPICA** accelerator (0xF3810000, IRQ 81), which was not modelled. `ddl_spica` waited
    20 s (log 0x7053 / 0xEE), and the module failed with 0x6017 / 0x658.
  - Behind it, the SA0 codec takes its commands through a **doorbell** at `+0x00C` (no state-3 GO). The still is
    encoded as three vertical strips (`tanz_ready` / `tanz_encode`) and a `tanz_sort`.
  - Both are now modelled, the codec as [H] HLE. Protocol, model and results: `RE_SA_JPEG.md`.
- The JPEG encoder has already "run" with no output, so even a passing loader would not yet give a file with data.
  This needs an HLE of the JPEG driver (`tsk_jpeg`, `dgi_jpeg_*`, the SA report area) that writes a synthetic
  baseline JPEG and reports its size [open].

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
| CAIF release handshake | **yes**: 8/8 runs through EBCCalc (cmd 12), 4 of them two-frame bursts, no guest exception (loop `loopstall.sh`, 12-byte build) |
| develop gates (flag 22 bits 0x400, 0x4000) | yes: `43A59E6A` and `43A59DDA` fire, release stage passes (runs dn7, dn9) |
| full press → JPEG | **yes** (HLE picture): `DCIM/100MSDCF/_DSC6486.JPG` (5456×3064 + Exif thumbnail + MPF 1920×1080 preview, decodes on the host) and `_DSC6486.ARW` (`RE_SA_JPEG.md` §4) |
| playback | image view with its info (1/1); the preview is decoded (HLE decoder), but the decoded picture does not reach the YUV layer yet (`RE_SA_JPEG.md` §6) |
| auto review | **no** review image after the capture (open) |

### 4.0 Regression after the capture path (eng binary `30fa83c0`, inner commits `40e19a8..b0d0ad6`, det mode)
| Run | Result |
|---|---|
| `a5k_regress.sh -n 10 -s <fresh mksd card>`, `A5K_LENS=ekit`, `PMCA_PY` with pycryptodome | **0 failed checks**: boot 12 s, panel, jiffies/real 0.998, MENU, APO 10/10 HOT, USB MTP reports ILCE-5000, card in/out, shell alive. 686 s |
| the same without `PMCA_PY` | USB fails only because the default `python3` has no `Crypto` module (environment); jiffies/real 1.001, APO 10/10 |
| the same with `-s` = the card that already holds the captured JPG/ARW | the run-time card insert shows "Cannot read memory card", and the guest later restarted (sd + end checks failed). Inserted at boot, the same card is read and played back. No SA command runs at insert, so this is outside the JPEG model; open |
| one run, 1 of about 80 boots in this work | an early kernel hang (klog stops at 1.04 s, no shell in 300 s), as in the earlier stage-1 loader hang; not reproduced on the rerun |
| one boot, 4 full presses (`caploop.sh`) | 5 new `_DSC64xx.JPG` + `.ARW` pairs (6488–6492) |
| power lever OFF → ON × 10, `A5K_LENS=ekit` | **10/10**: off after 34 s (44 s on the first), shell 2–3 s after ON, uptime continues, lens handshakes again each time |

An earlier 10-cycle run on the build before the JPEG work (`6bd30a61`) failed jiffies/real once (1.061); on this build it read
1.001, 0.999 and 0.998 in three runs.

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
