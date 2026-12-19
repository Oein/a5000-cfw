# SA DSP cores: manager protocol, completion path and a "null SA" model (fw 1.10)

Target: `av-cam.bin` (LIRO µITRON image, VA 0x43541000, Thumb-2). Addresses are av-cam VAs unless noted.
Method: Hex-Rays on a private IDB copy (`C:\a5000\emu\sa\sa.i64`, copied from `sdrepair\gavcam.i64`), plus one emulator
run (`r1`, pristine NAND, `a5ktrace fn=` probes on the SA manager, `-d unimp,plugin`, PLAY pressed at the shooting
screen). `[?]` = not proven.

Related documents: RE_LIVEVIEW_REQUEST.md §3–§4 (found the same SA0 start independently; this document confirms and
extends it), RE_SD_MEDIA_SERVICE.md §3.3 / §7.2 (gate A), RE_AVCAM_IRQ_BOOT.md §1.1 (ISRs), RE_USERLAND_SUBCPU.md §3
(sabin, kernel `cmpr`), RE_AUDIO.md §2.2 (codecs, LPS).

---------------------------------------------------------------------------------------------------------------------

## 0. Summary

* **Both open gates are the same SA call.** The `liro-kliro_90` stack in RE_SD_MEDIA_SERVICE §3.3
  (`4398EA5B ← 4398ECD7 ← 43990C81 ← … 4398DDC5`) is inside **`ZIT ConvZ1C` `43990B2C`**, the imager's sensor
  defect-table conversion. It is not face detection. RE_LIVEVIEW_REQUEST §3 found the same call. "ZIT" is the imager
  defect tool; face detection is a different client (FDT, §6).
* There are two layers:
  1. **Clients** (ZIT, FDT, JPEG, codecs, NR, …) talk to the **SA manager task 44** (`439232BC`, queue 0x101) with
     OSAL messages. Open, load and close are pure software: the program is loaded into DRAM by the userland
     **libOnDemandLoader** (ODL). The emulator already completes them (§3).
  2. **The hardware** is touched only on a function start (cmd 0x41/0x44). The manager programs a core and writes GO.
     The completion comes back **only** through the core's **source-A interrupt** (IRQ 51/54/61/64). The ISR turns it
     into an event that task 44 converts into the client's result message.
* **Only one SA start happens during boot to the shooting screen**: ZIT ConvZ1C on **SA0 (0xF34A0000)**, program id 2.
  It blocks forever because no IRQ 51 comes. PLAY added no further SA access, because the camera user is already
  blocked behind it.
* **The null SA model** (§5) needs four things: the per-core ID string at `+0xF0`, a W1C factor register at `+0x104`,
  an enable mask at `+0x108`, and, a short time after GO, `factor |= 0x01` ("finished") with the source-A IRQ
  asserted. Every result message is built by firmware, so the model never writes guest RAM.
* ConvZ1C accepts the untouched parameter block ("0 output defect points"). That is a valid, empty result (§4.3).

---------------------------------------------------------------------------------------------------------------------

## 1. Hardware map

### 1.1 Cores (accessors `43923E74…43924660`; core index 0..3 → base)

| core idx | base | ID string at +0xF0..+0xFF (`4391B334`) | clock set reg | reset set reg | IRQ A / B / C | src# A / B / C |
|---|---|---|---|---|---|---|
| 0 | **0xF34A0000** | `"ZMA0V1.0SA5_V1.0"` | 0xF34000B0 | 0xF34002B0 | 51 / 52 / 53 | 0 / 1 / 2 |
| 1 | 0xF34B0000 | `"ZMA1V1.0SA5_V1.0"` | 0xF34000C0 | 0xF34002C0 | 54 / 55 / 56 | 3 / 4 / 5 |
| 2 | 0xF34C0000 | `"SA0_V1.0SA5_V1.0"` | 0xF3400130 | 0xF3400330 | 61 / 62 / 63 | 6 / 7 / 8 |
| 3 | 0xF35C0000 | `"SA1_V1.0SA5_V1.0"` | 0xF34004E0 | 0xF34006E0 | 64 / 65 / 66 | 9 / 10 / 11 |

* IRQ numbers are GIC IDs (board `GIC_ID(n) = n − 32`). Task 44 enables 51–56, 61, 63, 64 and 66 (`ena_int` in
  `439232BC`); 62 and 65 stay masked.
* Clock/reset (`43923880` = clock, `43923910` = reset, `439238B0` / `439238E0` = the same registers at +4): init writes
  reset = 0x11 and clock = 5 for all four cores, reads the IDs, then writes 5 / 0x11 to the +4 twins. Each function
  start writes reset = 0x11 and clock = 5 again. This looks like a set/clear pair [? which one gates the core]. The
  block at 0xF3400000 can stay a regfile.

### 1.2 Per-core register map

| offset | access | meaning | evidence |
|---|---|---|---|
| +0x000 | RMW bit0 | run enable. Written 1 just before GO | `43923E74`; r1 trace |
| +0x004 | RMW bit0 | **GO**. Bit0 is read back by `43923EAC` [? busy] | `43923EE0`; r1 trace |
| +0x008 | W | `0x80000000` when a DRAM program is used (ZIT). Otherwise `PA(0x98000000 + core·0x40000)` [? resident program] | `43923F18`, `439208F8` |
| +0x00C | W / RMW | misc. Bytes 0 and 2 written separately | `43923F48/FA8/4008` |
| +0x01C | RMW bits1:0 | from request byte 15 when its bit7 is set | `43924038` |
| +0x030 | W | program entry PA (ZIT: 0x11E10600, inside the ODL-loaded image) | `43924070`; r1 trace |
| +0x084, +0x088 | R | read on completion and printed with the result [?] | `439240A0/D4` in `4391D3BC` |
| +0x0F0..+0x0FC | R | **16-byte core ID** (ASCII, LE words), compared at task-44 init | `4391B334` |
| +0x100 | R | source-A status byte. Copied into the event (b3) | ISR `4391A4C4` |
| **+0x104** | R / **W1C** | **source-A interrupt factor** (byte). The ISR writes back the value it read. Arming writes 0xFF | `439241A8`, `43925FB4` |
| **+0x108** | RW | **source-A factor enable mask** (byte). Arming writes 0xFF, the ISR writes 0 | `43924214` |
| +0x110..+0x11C | RW | host→SA mailbox, 4 words. 0x41: request words +16/+20/+24 and 0. The ISR state-1 path clears them | `43924284`, `439208F8` |
| +0x120..+0x12C | R | SA→host mailbox, 4 words. Copied into the 0x41 result | `439242C0` via `43AC864E` |
| +0x140 / +0x144 / +0x148 | R / W1C / RW | source B status / factor / mask (ISR B writes +0x144 = 0xFF, +0x148 = 0) | `439242F8…439243CC` |
| +0x150..+0x15C, +0x160..+0x16C | RW / R | source-B mailboxes (cleared on the state-1 path) | `4392443C`, `43924478` |
| +0x200 / +0x204 / +0x208 | R / W1C / RW | source C status / factor / mask (ISR C writes +0x204 = 0xFF, +0x208 = 0) | `439244B0…43924584` |
| +0x210..+0x21C, +0x220..+0x224 | RW / R | source-C mailboxes | `439245F4`, `43924630` |

Every accessor takes a core index and switches on the four bases above. Other offsets were not seen.

### 1.3 Interrupt service (`4391A4C4…4391A880`, one per source)
Source A of core n (the others use the same pattern at +0x140 or +0x200):
```
ev = { 8, 0xC1, src#, b3 = rd8(+0x100), b4 = rd8(+0x104), b5 = rd8(+0x108), 0, 0 }
wr(+0x104, (rd & ~0xFF) | b4)      ; ack: write back the factor that was read (W1C)
wr(+0x108, (rd & ~0xFF) | 0)       ; mask all factors
osal_snd_msg(0x101, ev)            ; msg tag 0x930101, 8 bytes (4391A42C)
```
Sources B and C write `0xFF` to the factor and 0 to the mask. So the line behaves as level
`(factor & mask & 0xFF) != 0`, and the ISR's ack and mask clear drop it.

---------------------------------------------------------------------------------------------------------------------

## 2. The manager protocol (client ↔ task 44)

### 2.1 Transport
* Requests: `43AC7D84(0x101, msg, len)`, OSAL valloc + copy + `osal_snd_msg`. Wrappers: `43AC7CAA/7CB6/7CE6` (20 B),
  `43AC7CDA` (28 B), and others in `43AC7C62…43AC7D2E`.
* Results: task 44 `4391B254(hdr, msg)` sends to the queue in request bytes 2–3, using the same `43AC7D84`.
* The ZIT client creates a temporary queue (`43A4EF6C(q, 2, 188)`, id 0x60EB in r1) and blocks in `4398EA3C`
  `rcv_msg_tmo(q, &m, −1)`. **No timeout.**
* Task 44 dispatch (`439232BC`) uses byte0 & 0x7F = length and byte1 = command. A wrong length goes to `43ACAA7C`
  (error). Tags 0xBD017A (ODL reply) and 0x61003C are handled before the switch, and so is a first halfword of 0xEECA
  (`43926F6C`: program install by name, `"SA_PREINSTALLED_PRG:"`, `"SA_JPEG_ENC"`, `"SA_JPEG_DEC"`).

| cmd | len | handler | meaning |
|---|---|---|---|
| 0x21 | 20 | `43AC873A` | **open** (allocate handle, then load through ODL) |
| 0x23 | 20 | `4391D9F4` | **close** |
| 0x41 | 28 | `43AC879E` → `4391CFC0` | **function start / CalcStart** (mailbox from request words) |
| 0x42 | 20 | `4391D694` | [?] (ZIT cmd 66 path in `4398E93A`) |
| 0x44 | 60 | `43AC87CE` | function start with a long parameter list (`43AC9584` fills the mailbox) |
| 0x11/0x12/0x13/0x14/0x18/0x19/0x28/0x29/0x31/0x32/0x54 | 20–24 | `43ACA658`, `43ACA2CC`, `43922710`, `43ACA518`, `4391FDFC`, `4391FA0C`, `4391FCF8`, `43AC9164`, `43ACB6DC`, `43ACB7BC`, `43922710` | other services (memory, program management) [?] |
| 0x81…0x87 | 20/44 | `43AC9800…43AC9D1E` | [?] |
| **0xC1** | 8 | **`43925888`** | **IRQ event** from the ISRs (§1.3) |
| 0xC2…0xCF | 4–52 | `4391AD00`, `4391F13C`, `4391E9EC`, `43921198`, … | internal events [?] |

### 2.2 Message layouts (observed in r1, LE words)

Request (client → 0x101):
```
open  0x21: 60eb2114 00000000 00000200 00000000 00000000
            b0 len=0x14 | b1 cmd | u16@2 reply queue | b8 handle | b9 program id (2) | …
start 0x41: 60eb411c 00000000 03000201 00000000 11cb0000 10a1b000 00000000
            b8 handle (1) | b9 program id (2) | b11 function type (3) | w@16/20/24 → mailbox +0x110/114/118
```
Result (task 44 → client), 20 bytes for 0x21/0x22/0x23, 28 for 0x41:

| byte | 0x21 open | 0x22 load | 0x23 close | 0x41 start done (`4391D3BC`) |
|---|---|---|---|---|
| 0 | 0x14 | 0x14 | 0x14 | 0x1C |
| 1 | 0x21 | 0x22 | 0x23 | 0x41 |
| 2–3 | 0x0101 | 0x0101 | 0x0101 | 0x0101 |
| 4 | handle | handle | handle | handle (from the core table) |
| 5 | program id | program id | program id | program id |
| 6 | error flag | error flag | error flag | 0 |
| 7 | error status | error status | error status | 0 |
| 8 | 0 | **loaded flag (must be ≠ 0)** | 0 | 0 |
| 9–11 | 0 | core info / u16 | 0 | b10 = **int_fact = ev.b4 (factor at IRQ time)**, b11 = 0 |
| 12–27 | 0 | word @12 | 0 | mailbox +0x120, +0x124, +0x128, +0x12C |

Observed: `01012114 00000201 …` (open OK, handle 1) and `01012214 00000201 042b0001 …` (load OK). Errors from
the start path use `43AC82E6`, which sets b6 = 1 and b7 = code.

### 2.3 ZIT acceptance (`4398EA3C`, disassembly 4398EA60…4398EB3A)
* Every result: b1 == expected id and b6 == 0 and b7 == 0, otherwise "Driver Error" (704 + b7).
* 0x21: stores b4 as the handle. 0x22: b8 ≠ 0, otherwise "OPEN Comp Received But SA Load Error".
* **0x41: b10 must be exactly 1**, otherwise "Start Done Received But SA int_fact Error %d mbox %x %x %x %x"
  (720 + b10).

Other clients test the same field the same way. SDF `WrapSaCalcBase` `436532D0` gives the **int_fact encoding**:
**0 = unfinished, 1 = finished, 2 = cancel, 4 = invalid param, other = reserved**. FRC2 `4395F5E4` likewise:
`b6 != 0` is an error, `b10 == 1` is OK, `2` is cancel, `0` is "NOT_FINISH". Factor value **0x01 = finished**.

---------------------------------------------------------------------------------------------------------------------

## 3. Open / load / close: no hardware involved
* **Open** `43AC873A`: looks up the program (`43AC8EEE(prog id)`). If it is unknown, it answers 0x21 + 0x22 with
  error 3. Otherwise it allocates a handle (`439211E8`, 64-slot bitmap), answers 0x21 OK and starts the load
  `43AC84BA`.
* **Load**: `43AC8D32` decides "already resident" or "load". A load sends an ODL request to userland
  (`mq_send(0xBD017A, …)`, seen in r1: `00000001 00000001 00002710 …`). On the ODL reply (tag 0xBD017A in task 44) it
  marks the program state `dword_43E0D4F0[255·core + prog] = 2` (loaded) and answers 0x22 with b8 = 1
  (`43AC813C`). **This already works in the emulator** (r1: open and load results arrive within the same
  millisecond).
* **Close** `4391D9F4`: frees the core slot (`43924CF4`, `4392035C`) and answers 0x23 (`43AC81F6`). No MMIO.
* The program image is executed in place from DRAM: the core gets the entry PA in `+0x030` (0x11E10600 for ZIT).
  There is **no program DMA into the core** to model.

---------------------------------------------------------------------------------------------------------------------

## 4. Function start and completion (the part that needs hardware)

### 4.1 Start: `4391CFC0` → per-core `439208F8` (SA0), `43920A40` (SA1, also used as SA0's partner for dual-core jobs), `43920BA4` (SA2), `43920CE8` (SA3)
Order (SA0, confirmed by the r1 `-d unimp` trace, which matches RE_LIVEVIEW_REQUEST §3.3):
1. reset reg = 0x11, clock reg = 5;
2. `+0x110..+0x11C` = request words +16, +20, +24 and 0 (cmd 0x41), or the long parameter list (cmd 0x44);
3. `+0x008` = 0x80000000, `+0x030` = entry PA (`439256E4` resolves the program), `43924D50` / `43924A70` (bus
   windows, outside the core blocks [?]);
4. **arm** (`43925FB4`/`FD8`/`FFC`/`6020` for cores 0–3): `state[core] = 3`, `+0x104 = 0xFF` (clear),
   `+0x108 = 0xFF` (enable all);
5. log reads of `+0x110..+0x11C`;
6. `+0x000 |= 1`, then `+0x004 |= 1` (GO).

### 4.2 Completion
1. The core raises source A (`factor & mask`) → ISR (§1.3) → event `{8, 0xC1, src#, st, factor, mask}` → task 44.
2. `43925888` switches on src#. For a source-A event (src 0/3/6/9) it checks that core's state
   (`dword_43E10FF8` for SA0, `…1004` SA1, `…1010` SA2, `…1018` SA3):
   * **state 3** → state := 0 → **`4391D3BC`**, which builds the 0x41 result (§2.2, b10 = factor) and sends it to the
     client queue. Then, if `factor & 0x3F`, it ends the core job (`4391CE7C/CEF4/CF38/CF7C`). Otherwise it continues
     (`43926044`, [?] multi-part job);
   * states 1, 2, 4, 5 are other job types (state 1 clears all mailboxes and runs the install path) [?];
   * any other state: the event is dropped.
3. Source-B/C events go to the per-source state words `…0FFC/1000/…`, used by other job types [?]. ZIT does not use
   them.

### 4.3 What the caller checks in memory (ConvZ1C `43990B2C`)
The parameter block (40 bytes, VA 0x91CB0000 = PA 0x11CB0000, passed in mailbox word 0) is filled by av-cam before
the start:

| off | content |
|---|---|
| +0x00 | PA of the input defect list |
| +0x04..+0x10 | PA of 4 output buffers |
| +0x14 | u16 input point count |
| +0x16 | format byte (bits1:0 = input format 1 or 3, bit6 = flag, `4` preset) |
| +0x18..+0x26 | 8 × u16 output counters, **zeroed by the caller** |

After a 0x41 OK, ConvZ1C requires `sum(out[0..3]) <= in_count` and then `43AE1A46 → 43AE19A6`: for format 1 the
counts 1–3 must be 0, and every count must be ≤ its buffer capacity. **All zeros passes.** That means "no defect points
to correct", a valid result for an emulated sensor. The model does not need to touch the block.

---------------------------------------------------------------------------------------------------------------------

## 5. Spec: `cxd90014-sa` ("null SA") device

### 5.1 Instances and mapping
* 4 instances at 0xF34A0000, 0xF34B0000, 0xF34C0000, 0xF35C0000. Each is an MMIO region of 0x1000 bytes [? real
  size; the highest used offset is +0x22C], mapped over the `io-f0` catch-all.
* IRQ outputs per instance: A, B, C → GIC IDs (51, 52, 53), (54, 55, 56), (61, 62, 63), (64, 65, 66).
* Property `core-id` (16-byte string) per instance, from the table in §1.1. Its source is the compare strings in
  av-cam `4391B334` (firmware expectation; tag S-like, not V until run).
* Leave 0xF3400000 (clock/reset) as it is (regfile). Do not gate the model on it [?].

### 5.2 Registers
| offset | behaviour |
|---|---|
| +0x000 | RW latch |
| +0x004 | RW latch. **Write with bit0 = 1 → start** (§5.3). Reads: bit0 = 1 while "running", 0 after completion [?: `43923EAC` read sites not traced; 0 after completion is the safe choice] |
| +0x008, +0x00C, +0x01C, +0x030 | RW latches (log on start) |
| +0x084, +0x088 | read 0 |
| +0x0F0..+0x0FC | read-only ID string as 4 LE words (`"ZMA0"` → word 0x30414D5A, …) |
| +0x100, +0x140, +0x200 | status bytes: read 0 |
| +0x104, +0x144, +0x204 | factor A/B/C: read = pending factor bits (byte). **Write = W1C** of the written low byte (writing back the read value, or 0xFF, clears) |
| +0x108, +0x148, +0x208 | enable mask A/B/C: RW latch (byte) |
| +0x110..+0x11C, +0x150..+0x15C, +0x210..+0x21C | host→SA mailboxes: RW latches |
| +0x120..+0x12C, +0x160..+0x16C, +0x220..+0x22C | SA→host mailboxes: read 0 (only printed on error) |
| anything else | RW latch + `LOG_UNIMP` |

IRQ line X = `(factor_X & mask_X & 0xFF) != 0`, re-evaluated on every write to factor or mask (level).

**Pitfall:** the current `io-f0` regfile reads back the 0xFF the arm step writes to +0x104. If such a stale 0xFF were
delivered with an IRQ, the result would carry int_fact = 0xFF and ZIT would reject it (720 + 255). The factor register
must clear on write (W1C).

### 5.3 Start behaviour
On a write to +0x004 that sets bit0:
1. log (trace event) `core, +0x030 entry, +0x008, +0x110..+0x11C`. That identifies the client (§6) at run time;
2. start a one-shot timer, **100 µs virtual** [? real run time unknown; any delay > 0 works]. Do not complete inside
   the MMIO write: the ISR posts to task 44, which is the task doing the write;
3. on expiry: `factor_A |= 0x01` ("finished", §2.3), clear +0x004 bit0 (and +0x000 bit0 [?]), update IRQ A.

Never raise sources B or C. Never write guest RAM. There is no reset dependency beyond device reset (all latches 0,
ID constant).

### 5.4 Expected result (acceptance)
* r1 probe set (§8): after `sa_calc` an `irq_evt` (`43925888`) with src 0, then `start_done` (`4391D3BC`), then an
  `mq_send` to queue 0x60EB of `0101411c …` with **byte 10 = 0x01**; `sa_wait(0x41)` returns 0; `sa_cmd(0x23)`;
  `sa_wait(0x23)`.
* ConvZ1C returns 0 and the imager job clears busy `0x43ED6D67` (RE_LIVEVIEW_REQUEST §4.5).
* `liro-kliro_90` no longer parks in `4398EA5B`. `AV_4067cb` runs for every `AV_4067` (RE_SD_MEDIA_SERVICE §7.2).
* No `!!!ZIT ERROR!!!` text from `AV_err 43894848`.

---------------------------------------------------------------------------------------------------------------------

## 6. Other SA clients, and which ones need real data

| client (av-cam) | program (`/usr/sabin` or `/system/sabin`) | when | null-SA effect |
|---|---|---|---|
| **ZIT ConvZ1C** (`43990B2C`, imager start job) | program id 2 [? `sa_defect.bin` / `sa_zphdefdet.bin`; the id → file map is in Backup / ODL] | **boot, imager start (only SA start before the shooting screen, r1)** | OK: 0 defect points (§4.3) |
| FDT face detection (`439A8B3C`, `"[FACE]: FDT Int Error"`) | FDT control is in OPD at `0xF3030000`. Its detector program is unverified. | Live view face jobs | The callback can copy a 324-byte result. The stock S28 trace stopped earlier at FDT initialization. See the [FDT initialization trace](../menu/0012.%20menu-fix-phase-and-acceptance.md#fdt-initialization-and-configuration). |
| Tracking (`[TRK] [BT]`, `439AF14C`) | `sa_bayes_tracker.bin` (`+0x200` matches the resident SA2 entry) | Stock Lock-on AF center acquisition | The generic factor-1 timer delivers callback transport without calculating tracker results. See the [BT descriptor and framing boundaries](<../menu/0012. menu-fix-phase-and-acceptance.md#lock-on-af-descriptor-phases-and-framing-boundaries>). |
| JPEG enc/dec (`SA_JPEG_ENC/DEC`, `tsk_jpeg` result ids 0x13–0x15) | `sa_jpeg_{enc,dec}_{1core,1unit}.bin` | capture; **playback / thumbnails** | **needs real data**: no hang, but no image (black or garbage); encode writes no valid JPEG |
| NR / still pipeline (`sa_func_{BFNR,KKNR,LFNR,YKNR,SPICA,STAR,TBOX,CONTP,BOKS,SFTFCS,PreDCV,NFLASH,DUALREC_*}`, GOLFSHOT, SDF, FRC2) | `sa_kknr`, `sa_lfnr_*`, `sa_spica`, `sa_star`, `sa_tbox`, `sa_sftfcs`, `sa_dcv`, `sa_frc2`, … | still capture, scene modes, movie | in-place filters on image buffers: the buffer is left as it is (no NR) → acceptable [?] |
| Movie AVC (`ZIMA`) | `sa_avce_*_zma.bin`, `sa_avcd_*_zma.bin`, `sa_zima_startup_*.bin` | movie record / play | **needs real data** (bitstream / decoded frames) |
| Audio codecs, LPS (RE_AUDIO §2.2) | `sa_aaclcenc_nr`, `sa_dd51enc_nr`, `sa_integenc_nr`, `sa_ac3dec`, `sa_aaclcdec`, `sa_bd_lpcmdec` | movie audio, playback | "finished" with no data = silent / empty frames [?]. `LPS GetMailBox 438B48D8` waits on a mailbox callback that this model never produces [?] |
| Panorama (`ddls_srotate/stitch`) | `sa_sweep_panorama.bin` | sweep panorama | **needs real data** |
| kernel `cmpr` (WBI writer) | `ssboot.bin`, `ssboot_any.bin` | only when writing a WBI | polls instead of using the IRQ (RE_USERLAND_SUBCPU §3). **Needs real data** (compressed image). Out of scope |

Minimal data that satisfies a caller: for every client seen, a result with b6 = b7 = 0 and int_fact = 1 passes the
driver layer. Only the consumers of the output buffers (JPEG, AVC, panorama, cmpr) need real computation. Those
would need either an SA ISA emulator or per-program HLE, which is not needed for boot, menus, AUTOREPAIR or Format.

---------------------------------------------------------------------------------------------------------------------

## 7. Open questions
1. Real SA execution time, needed for realistic timing (§5.3). 100 µs is a placeholder.
2. Semantics of `+0x004` read-back (busy?), `+0x000` after completion, `+0x008` (0x80000000 vs resident base), `+0x00C`,
   `+0x01C`, `+0x084/+0x088`, and the status bytes `+0x100/+0x140/+0x200`.
3. Sources B and C: which job types use them (state machines `…0FFC`, `…1000`, …) and whether any client blocks on
   them (LPS mailbox, SFRA "SA Notify"). The null model never raises them.
4. Consequence of an ID mismatch (`byte_43E78F94`, only a data xref at `43EE0588`). The model returns the expected
   strings, so the question only matters for confirming the strings are right.
5. The program id → file mapping (ODL / Backup), to name the ZIT program exactly.
6. Which SA clients run once live view is up (FDT, tracking). After §5 is in, use the start trace (§5.3 step 1) to list
   them.
7. Gate B (`0x3007`, RE_SD_MEDIA_SERVICE §7.3) is independent of this model **[?]**. Re-test it once SA0 completes,
   since the imager job was its probable predecessor.

---------------------------------------------------------------------------------------------------------------------

## 8. Reproduce
* IDA: `C:\a5000\emu\sa\sa.i64` (copy of `sdrepair\gavcam.i64`; pristine copy `pristine.i64.bak` alongside), query runner
  `q.py` (copy of `sensor\cf_q.py`).
* Probes (`a5ktrace fn=`, `fncap=300,fnr1w=10`, run with `-d unimp,plugin` or the plugin prints nothing):
  ```
  43ac7d84 mq_send   4391a42c isr_post   4398ea3c sa_wait   4398e93a sa_cmd   4398e870 sa_calc
  4391d3bc start_done 43925888 irq_evt   43ac873a h_open    4391d9f4 h_close  43ac879e h_start
  43ac84ba load      4391cfc0 start_core
  ```
* `-d unimp`: grep `f34a0|f34b0|f34c0|f35c0` for core access and `f3400` for clock/reset.

---------------------------------------------------------------------------------------------------------------------

## 9. Implementation status (null SA, `hw/misc/cxd90014_sa.c`)

> **Update 2026-12-14:** SA0 codec commands do not use GO/state 3. They use the doorbell at `+0x00C` with
> mailboxes `+0x110/+0x150/+0x210`. The model now answers them (JPEG encode/strip/sort/decode/fill, [H] HLE that
> writes guest RAM), and a mask-0x80 install arm completes with factor 0x80. See `RE_SA_JPEG.md`. The "guest RAM is
> never read or written" statement below applies to the null-SA start path only.

Implemented as specified in §5 (qemu branch `null-sa`, commit "cxd90014-sa: null SA DSP cores", on top of
`0779785`). Four `cxd90014-sa` instances at 0xF34A0000 / 0xF34B0000 / 0xF34C0000 / 0xF35C0000 (0x1000 each, priority 0
over `io-f0`), IRQs A/B/C = GIC 51–53, 54–56, 61–63, 64–66 (B/C wired, never raised). Properties: `index`, `base`
(log only), `core-id` (16 characters, required), `delay-us` (default 100, hypothesis). Every GO is logged with the
trace event `cxd_sa_start` (core, start number, +0x030, +0x008, +0x110..+0x11C) and a `LOG_UNIMP` line
`cxd90014-sa<n>: start #k entry … mbox …`; completion with `cxd_sa_done`. Accesses to undocumented offsets log
`LOG_UNIMP`. Guest RAM is never read or written.

Run results (pristine NAND clones, `a5ktrace` probes of §8 and RE_SD_MEDIA_SERVICE §8, boots r1–r6):

| check | result |
|---|---|
| SA starts before the shooting screen | **only SA0**, entry `0x11E10600`, `+0x008 = 0x80000000`, mailbox `11CB0000 10A1B000 0 0`. **8 starts per boot** (ConvZ1C is called 8 times by the step-1 loop; §4.5 / RE_LIVEVIEW_REQUEST §4.5 open question: the loop does terminate) |
| completion path | each start: `irq_evt` (`43925888`, src 0) → `start_done` (`4391D3BC`) → `sa_cmd(0x23)` → `sa_wait(0x23)`. No `!!!ZIT ERROR!!!` (`AV_err` strings are only HS overflow / `GetImagerTemperature`) |
| imager job | busy `0x43ED6D67 = 0`, module 10 reaches 0x83 then 0x00 |
| mode sequencer | step **42** of 43 with every `actual == target` (`0102 0202 0302 0405 0502 0602 0702 … 0a00 0b10 0c02`) in r1–r3; `0x43D874F0 = 8040b24a 00000003`, `dword_43D8AF48[0] = 1` (YC output 0 requested) |
| SA1–SA3, sources B/C | never started / never accessed during boot, PLAY or MENU |
| regressions | 6/6 boots (r1–r6) reach the shooting screen; MENU from the shooting screen opens (2/2). MENU after PLAY without a card: 1/3 (the other two stay black after PLAY, see RE_SD_MEDIA_SERVICE §10) |

Where it stops next (not investigated further):
* **YC state 2 / panel YUV.** The EE sequence `43546E40` now runs (Image records from `437E3910`, about one per frame
  while sampled), but `437737D4` (state 2), `VphUpdateYuvCall 43661BC8` and `438F6CF4` get 0 hits. VPH `+0x144 =
  0x03000232` (bit0, YUV layer, clear) and ch51 (`0xF3441220…`) stays 0, so `pattern=bars` shows nothing either. The
  next gate is inside the EE sequence / Image pipeline (RE_LIVEVIEW_REQUEST §5 items 2–3; develop/resize IRQs 67–75,
  VFX 77/78 not checked).
* **After EE stop.** Gate B (`0x3007`, RE_SD_MEDIA_SERVICE §7.3) now passes, see that document's status section. After
  `EE_STOP_CMP` the playback view does not always open (screen stays black).

Pre-rebase note: on the older base (`9c364ce`, without the evsel / SYSV-parity fix) one of four boots stopped at step 29
(module 3 `0x25` vs `0x26`) with a black screen, and module 1 stayed `0x1A` at step 42 in the others. Not seen on
`0779785`.

### Sweep Panorama SA program fingerprint

On pinned `ab6a319`, the native Panorama view (funcMode 12)
accepted half-press and full shutter. It started SA0
ten times at entry `0x11FA0200` with mailbox offsets
`0x11A4E180` and `0x10A1B000`. The first 32 KiB at
PA `0x91FA0000` matched `sa_apollo.bin` byte for byte.
The earlier entry at `0x11FE8200` matched the entire
3,204-byte `sa_zima_startup_zma0.bin` from PA `0x91FE8000`.
The card directory listing was unchanged after the attempt.
The ten Apollo starts do not establish that the separate
`sa_sweep_panorama.bin` stitching program was loaded.

The av-cam first and second Panorama transition calls
return at `0x437D068E` and `0x437D06E6`. The Apollo
wrapper at `0x43819FD4` calls the SA start routine at
`0x4381A014` and later releases its resources at
`0x4381A03A`. It examines output through `0x4381A314`.
The follow-up records the release return values and
workspace pointers across that transition.

In the follow-up, both Panorama transition call sites returned
zero. The Apollo SA release returned zero on every sampled
invocation, and execution reached the output retrieval and
cleanup functions. The previously named `apollo_sa_result`
probe sampled release, so the start return and SA status
still need separate probes. During the run the logged workspace pointer
`0x90A99800` resolved to an 8 KiB region with only two nonzero
bytes. All eight cleanup hits had Thumb return address
`0x43818B25`, from the call at `0x43818B20`.
The failure branch reaches that cleanup directly, and
the success branch also reaches it after dispatch and
the call at `0x43818BB2`. The cleanup address alone
therefore cannot identify failure.

The pinned follow-up observed four Apollo operations
(two each of operation IDs 5 and 6), with zero returns
from DSP start, release and output retrieval each time.
The parameter and result resources opened successfully
on all four. The optional vector handle was `0xFFFF`
and its open was skipped. All four operations reached
the dispatch table at `0x43818ACA`. ID 5 selects the
call to `0x438194FC`; ID 6 selects `0x4381968C`.
The next probes need to check those handlers' output and
the common follow-up at `0x43818500`. That helper's
operation-5 entry goes to its epilogue at `0x4381881C`
after recording operation status. Operation 6 enters a
separate result path at `0x438185E8` and tests the result
codes `0x63` and `0x59` before updating its stored
fields. Those tests are separate from the DSP start and
resource-open return values. The follow-up card still
had the same media inventory after nine polls.

The retrieval function opens the parameter, result and
optional vector resources through `0x4389527C`, using
the halfwords at context offsets `+0x12`, `+0x10` and
`+0x0E`, respectively. Its failure messages distinguish
`SA Prm Open2`, `SA Rslt Open` and `SA Vect Open`.
A vector handle of `0xFFFF` skips the last open. It
returns 3 on an open failure. The three return probes
at `0x4381A334`, `0x4381A350` and `0x4381A374`
can identify which open fails before the caller dispatches
the result to the stitch path.

A stock-key run on the `a1c673d` acceptance binary
selected Sweep Panorama from the on-screen mode dial,
then issued a half-press followed by a 1.6 s full
press. The display entered the stock panorama capture
view and remained at the beginning of the sweep guide
for more than 60 seconds. There was no simulated
camera motion in this run.

After shutter input the trace recorded 18 Apollo
starts at `0x11FA0200`. All 18 start and resource-release
calls returned zero. Operation 5 and operation 6
each had nine dispatches. The ten first-transition and
nine second-transition results also returned zero.
The 8 KiB Apollo workspace at `0x90A99800` contained
two nonzero bytes when sampled after the burst. The
operation-6 status-byte and geometry-branch probes
were armed after this burst and did not sample a later
operation. The trace therefore does not prove that the
result geometry advanced. The four DCIM entries had
identical paths, sizes and SHA-256 hashes before boot
and after QEMU exited. Artifacts are in
`sweep-capture-pinned/` under emulator recovery.

A repeat armed the Apollo status and operation-6
probes before the shutter. All 14 Apollo start
returns were zero and the status byte at the
acceptance check was 1 each time. No call took the
rejection branch. The seven operation-6 follow-ups
read result indices 1 through 7 and all entered the
geometry table update path.

The operation-6 geometry helper at `0x438718D4`
reads pairs of workspace words and passes them to
the converter at `0x43A80AC4`. At workspace offsets
`+0x68`, `+0x98`, `+0x108`, `+0x118` and
`+0x120`, both words were zero on all seven calls.
The 8 KiB workspace at `0x90A99800` was all zero
before shutter and had two nonzero bytes during
capture. The descriptor region at `0x91A4E180`
went from zero to 111 nonzero bytes. The stock
capture display still showed the guide at its
starting position. These observations locate
missing geometry input after accepted SA completion.
The pinned SA start path decodes and logs the
request, then raises completion from a timer.
The Apollo path does not run the DSP program or
supply its geometry output. Artifacts are in
`sweep-apollo-results/` under emulator recovery.

The repeat ran for about one minute after shutter.
The offline card audit again found the same four
DCIM entries and identical SHA-256 hashes.

#### Stock host progress during an Apollo sweep

A pinned `a1c673d` stock repeat correlated the engine trace with
probes placed at the actual `libObj.so` and `viewUnified2.so` load
addresses. Physical keys selected standard rightward Sweep Panorama
and pressed the shutter. Ten Apollo starts returned zero and took the
accepted branch. All five operation-6 updates read zero for both
words at each of the five previously identified workspace offsets.
The stock capture dispatcher ran seven times and the stock sweep
progress handler ran six times. The probed sweep-result handler and
horizontal and vertical guide setters were not observed in the
71-second observation window. The panel guide stayed at its starting
position. The four existing DCIM entries retained their paths,
sizes and SHA-256 hashes. This ties the missing geometry to a run
where progress messages already reach the stock model.

See [the stock notification and save path](<../imaging/0014. sweep-panorama-notification-and-save-path.md>)
for the host call sites. The paired engine and host trace and card
inventory are in `sweep-host-notify/` under emulator recovery.

A second clean-NAND run armed the parameter probes before the shutter.
The stock host read both parameters successfully on nine progress
events. At `libObj.so+0x59C022`, current position in R2 was zero on
all nine events. Maximum position in R3 was `0x003C` on the first
and `0x1D44` on the following eight. The capture dispatcher saw one
type-4 event with low ID byte `00` and nine with `0A`. The latter
matches the `0x100A` branch that dispatches host event `0x851D`.
The separate `0x8553` producer probe saw no hits. Sixteen Apollo
starts reached the accepted branch. All eight operation-6 calls read
zero for both words at each of the five geometry offsets. This
confirms live progress messages with a nonzero maximum and constant
zero current position. After 79 seconds the guide remained at its
initial position. The sweep-result path and guide setters were not
observed. The same four DCIM entries had matching paths, sizes and
SHA-256 hashes after QEMU exited. See `sweep-host-values/` under
emulator recovery for the trace, screenshots and inventory.

#### Apollo operation-6 motion and the capture progress message

The recovered parameter descriptor and result are distinct buffers.
SA0 start mailbox A0 resolves to the parameter descriptor at
`0x91A4E180`. Its observed word at `+0x288` is `0x10A99800`,
the DDR-relative address of the result workspace that operation 6
opens and passes to the geometry helper. Apollo operation 6 reads
the result from that workspace after the SA completion callback.

The geometry helper at `0x438718D4` reads six pairs of signed 32-bit
words from the workspace at `+0x68`, `+0x98`, `+0x108`, `+0x110`,
`+0x118` and `+0x120`. The second word is four bytes after the first.
The converter at `0x43A80AC4` evaluates
`float32(mantissa × 2^exponent)`, using a divide by the positive
power of two for negative exponents. The helper selects or blends
two coordinate pairs and subtracts signed descriptor offsets
`+0x60` and `+0x64`. It also stores the resulting signed displacement
as halfwords at offsets `+0xCA` and `+0xCC` in its panorama context.
The operation-6 caller scales the two floats by unsigned geometry
ratios before passing them to `0x43871B78`.

That consumer rotates or negates the two components according to
the direction at operation context `+0x3C`. It adds the along-axis
component to its cumulative float at `0x43871C42` and accumulates
the cross-axis component separately. It converts the cumulative
along-axis coordinate to an integer, applies the enabled correction,
and caps it at the sweep maximum before returning the pair.
Operation 6 stores those two results at output offsets `+8` and
`+0x0C` at `0x438197FE` and `0x43819800`.
`0x437CFFB2` and `0x437CFFBC` copy them into the capture context
at `+0x51E0` and `+0x51E4`. The notification routine at
`0x437CF044` packs their low halfwords at message offsets `+8` and
`+0x0A`, then sends capture event `0x100A` at `0x437CF086`.
The stock Linux host uses these values as the current and maximum
sweep positions. The position is measured in the engine's scaled
motion coordinates. The pixel-to-angle calibration is still open.

Descriptor words `+0x274` and `+0x27C` contained `0x0CF34000`
and `0x0CE00000` in the saved request. The matching bus offsets
were used by alternating AIF live-view operations in the sweep
trace. A diagnostic run dumped the first 512 KiB of both buffers
before shutter input and again while the sweep view was active.
All four samples contained only zeros. The live trace also
captured the raw type-4 `0x100A` payload at the engine send call.
The first payload had current/maximum `0/60`; the subsequent two
had `0/7492`. Those values matched the corresponding three Linux
host progress updates.

In that diagnostic run, the emulator trace plugin wrote signed
mantissa −32 to both the primary and fallback X fields while
leaving their exponent words at zero. Both geometry reads saw
the supplied values. With zero descriptor offset, the geometry
helper stored X=32 and Y=0. The motion table call read scaled
X≈166.98. The stock rightward sweep still reported current 0.
The four existing card media files matched by path, size and hash.
These writes were diagnostic inputs, and the real SA response
and the movement sign and speed limits still require measurement.
See `sweep-apollo-contract/` under emulator recovery.

A second run replaced the two X mantissas with +4. The engine
stored X=−4 and Y=0, then passed scaled X≈−20.87 to the motion
table. Current position stayed at zero for all three observed
operation-6 results and the matching stock UI updates. The card
inventory again matched.

The same run read both AIF channel register sets. Before capture,
group `0xF3881000` channel 3 programmed `0x400` bytes per row,
`0x80` bytes of row skip and 516 rows. During capture that
channel and group `0xF30A1000` channel 0 both pointed to the
same sampled frame address, with `0x6F0` bytes per row,
`0x10` bytes of row skip and 592 rows. The programmed
`0x700`-byte stride matches descriptor word `+0x278`.
The full `0x103000`-byte spans at each physical address,
`0x8CE00000` and `0x8CF34000`, consisted entirely of zeros
before arming, after arming, and during the sweep. Artifacts
are in `sweep-apollo-contract-small/` under emulator recovery.

A third run wrote mantissa +4 to the two Y fields (`+0x98`
and `+0x120`) with X left at zero. The geometry helper stored
Y=−4. The live direction probe read 0 on all three operation-6
calls. That branch uses +X along the sweep axis and Y across it.
Current position remained 0 in the engine and host. The card
inventory matched again. See `sweep-apollo-contract-y/` under
emulator recovery. The X controls establish that the engine
reads and scales supplied geometry. An input within the accepted
motion range and a frame-driven Apollo result remain unverified.

The two missing inputs for a motion-driven test are successive
textured frames in the live AIF buffers and an Apollo operation-6
response computed from their displacement. A synthetic frame
source with known shifts can establish the accepted sign, scale
and status fields. Sweep completion, stitching and JPEG output
need separate verification.

#### Pixel-derived motion in the opt-in QEMU candidate

Local QEMU commit `086febe` is based on `a1c673d` and adds two
independent controls. `-global cxd90014-aif.lv-source=sweep:4`
supplies a textured packed YC frame at the measured panorama AIF
completion, advancing the sampling position by four luma pixels
per frame. `-global cxd90014-sa.apollo-motion=on` estimates horizontal
translation by comparing luma samples from the two addresses in the
Apollo descriptor. It writes the signed motion mantissa and a zero
exponent into the two candidate X fields. The stock firmware still
computes direction, accumulation, progress, validity and completion.
The model recognizes the measured entry point and descriptor shape.
Both controls are off by default.

Three frame buffers rotated during the trial. Their bus addresses
were `0x0CE00000`, `0x0CF34000`, and `0x0D068000`.
The complete frame dumps each had 192 luma levels. Independently
aligning the pixel dumps found exact four-pixel translation across
523,328 overlapping samples in each adjacent pair, and eight-pixel
translation across 520,960 overlapping samples two frames apart.
The extracted C estimator also passed stationary, ±4 and ±16 pixel
fixtures and rejected ambiguous blank input.

The final candidate observed all six address pair orders. All 58
accepted estimates measured −4 pixels with zero sampled matching
error. The engine's geometry helper read the resulting X as +4 and
passed approximately +20.87 along the sweep axis per operation.
The engine returned positive current position on 55 of 58 measured
operation-6 calls. The stock host read the same positive positions,
starting at 83 and ending at 1210, with a maximum of 7492. In one
frame comparison the guide's left edge moved from panel x=151 in the
zero-motion baseline to x=162. The stock capture dispatcher then
received `0x100B` and called the sweep-result handler. The stock UI
showed a caution asking the operator to move straight in the
direction of the arrow. Lever-off suspended the VM. After HMP
quit, all four existing DCIM entries matched by path, size and
SHA-256. Successful sweep completion and a saved panorama remain
open.

The build replaced two objects and linked against the existing
`a1c673d` build objects, with output in the recovery scratch area.
The initial frame measurements are in `sweep-motion-model/`.
The ring-order test, candidate binary and end-state screenshot are
in `sweep-motion-model-r2/`.

#### Sweep frame budget and terminal result

The original moving trial first reported current/maximum `0/60`.
The first-transition path at `0x437D06B8` obtains that initial
maximum from the frame-budget helper `0x437CF5D4`. The second
transition calls the same helper at `0x437CFF0A` and copies its
low byte to the operation context at `+0x48`. At
`0x43871E0A` the running sweep compares its frame index against
that budget minus two and selects cause 3 at the limit.
The original trace reached index `0x3A` (58) and current 1210
before the end notification. This matches the frame-limit path.

The type-4 end sender at `0x437CF0A0` uses its stage cause to
index a table at `0x43B24EC8`. Cause 3 maps to raw `0xF004`,
which the stock conversion routine at `libObj.so+0x86F5C4`
maps to `PARAMID_SWEEP_RESULT` (`0x961A`) value `0x167`.
The original capture did not sample the raw payload or parameter
value. The mapping and observed frame index constrain the
interpretation of its warning, while the exact result of that
run remains inferred.

Two instrumented +4 repeats stopped receiving sweep work after
seven and nine operation-6 calls. The sampled stage cause remained
zero and neither run produced the end notification.
The second repeat reached current 187/7492. The existing card
files were unchanged after both VMs exited. See `sweep-motion-result/`
and `sweep-motion-result-repeat/` under emulator recovery.

At the observed scale of `4592/880`, +4 pixels per frame advances
about 20.87 output units. Reaching 7492 within 58 operations takes
at least 24.75 input pixels per frame in the same conditions.
A separate candidate (`d380293`) expands the fixture and matcher range to
±32 pixels and tests a straight +26-pixel trajectory, which
projects to 56 operations at the measured scale. Its standalone C
checks recover ±26 and ±32 shifts as well as the earlier controls.
The first live faster trial measured five −26-pixel Apollo results
with zero sampled matching error. The two adjacent DDR frame pairs
also matched exactly at 26 pixels over 510,304 overlapping luma
samples per pair. The host reached 678/7492 before the sweep work
stopped. The last recorded stage cause was zero, with neither an
end notification nor a new card file. See `sweep-motion-speed/`
under emulator recovery.

#### First stopped-frame boundary

A bounded trace on `d380293` used device events and selected stock
instructions, with general unimplemented-MMIO logging disabled.
After the stock display settled at 903 available shots, the +26
fixture admitted three operation-6 calls. The SA completion IRQ
arrived on each call, the stock wrapper accepted status 1, and the
geometry helper read X=+26. The last sweep transition returned zero,
reached its resource-release calls and completed its epilogue.

Before that last transition, the measured RC group `0xF3881000`
started and completed channels 0 and 3. The following coarse resize
group `0xF30A1000` started and completed channels 0 and 1.
The stock coarse resize helper returned zero. Neither group had
an outstanding start bit when sampled after the stall.

The last sensor request was an Sgc1 one-shot with control `0x1`,
V=1336, H=7868 and a modeled duration of 389,320 µs. After the
last operation-6 return, that one-shot still delivered A and B
and cleared the Iif run bit. No new Sgc1 start, armed CamPig
frame completion, sweep AIF start or Apollo start followed.
The live register sample had Sgc1 and Iif run bits clear, A/B
pending bits clear and both interrupt enables set. The separate
free-running SIF frame counter advanced from `0x1DC0` to
`0x1EF1` in the stalled view. The sensor clock and last
hardware transaction therefore completed. The first missing
event in the recorded chain was a new programmed exposure and
the associated next-frame work. The reason for the missing
stock submission remains open.

The trace was under 1 MiB. The four existing card entries had
matching paths, sizes and hashes after shutdown. See
`sweep-frame-boundary/` under emulator recovery.

An otherwise equivalent default MTTCG boot reached the shooting
view and opened the top-level menu. The mode selector did not
finish opening before a watchdog reset. This comparison did not
reach the sweep. See `sweep-frame-boundary-mttcg/` under emulator
recovery.

A deterministic comparison with `A5K_IRQHOLD=0` reached four
operation-6 returns and stock position 542/7492, then stopped
without a terminal event. Three Sgc1 busy-path returns
(`0x108`) occurred during the earlier exposure sequence. The
firmware subsequently programmed further one-shots and completed
more operations, so those returns did not directly terminate the
recorded sequence. The probe saw five invocations each of the
stock A and B callback routines that signal F22 masks `0x100`
and `0x2`. The last programmed one-shot delivered A and B.
After the stall the sensor run and pending bits were clear.

The stock worker threads for tasks 73–76, 107 and 115 were in
`trcv_mbf` at the post-stall sample. Task 72 was in
`osal_rcv_msg_tmo`. These samples place the idle boundary at
the supply of work to the next frame, with no traced worker
stuck inside an in-flight SA or resize operation. Disabling the
interrupt hold did not restore sustained frame submission in
this clone. The SD inventory stayed unchanged and the trace
was just under 1 MiB. See `sweep-frame-boundary-irqholdoff/`
under emulator recovery.

A second +26 trial waited for the stock display to show 903
available frames before arming. It traced the budget helper at
both call sites. The initial value and all eleven operation-side
reads were 60. The matcher again produced five −26-pixel results
with zero sampled matching error. The stock host again stopped at
678/7492, with stage cause zero and no end notification during
the 65-second observation. This reproduces an early interruption
in the frame or sweep work stream while the measured motion is
accepted. After the VM exited the four original DCIM entries
matched by path, size and SHA-256. See `sweep-motion-speed-repeat/`
under emulator recovery.

#### Exposure dispatch after the last completed frame

A separate read-only instruction trace on the pinned `d380293`
+26 clone reproduced the stop at 542/7492. Four operation-6
returns stored completion cause zero. No stock terminal
`0x100B` send appeared.

The stock panorama-stage routine at `av-cam:0x437D07CC`
passed its gate at `0x437D07E0` six times. All six
28-byte submissions returned success at `0x437D0800`. Task
96 consumed all six messages and ran the template callback
`0x437C3861`, advancing the halfword at `0x43DBE160` from
0 to 6. The frame preparation path at `0x437C3F5C`
sampled the same counter and copied values 0 through 5 to
six capture contexts. No later preparation with value 6
was observed.

The exposure route reads the job descriptor byte at
`+0x23`. Stage value 4 in the dispatcher at
`0x43A89734` branches through `0x43A8978A` to the
worker at `0x43A8CEF8`, which calls `CapExpose` at
`0x43858D80`. This route ran five times, on tasks 107 and
72. The first five callback payload addresses matched
the five worker descriptor addresses in order. After the
sixth callback (descriptor `0x43DD3354`), the trace saw
neither another stage-4 dispatch nor another frame
preparation. This leaves the handoff to the next descriptor
stage unresolved after confirmed delivery of the counter
notification. The exposure helper returned `0x108` from
its mode-4 Sgc call on exposures two and five. Further
frames followed the first such return, so the trace does
not establish that the last busy return caused the stall.

The post-stall sample still had counter 6. The sixth
descriptor held stage byte 5 and callback `0x43A8A71B`.
Its static stage-5 arm branches through `0x43A8A76A` to
`0x437D0DB0`. The snapshot narrows the next transition
to inspect without establishing whether that arm ran.
Tasks 96 and 107 were both in `trcv_mbf` at the sample.

The trace was 119,551 bytes. The clone shut down and
all four DCIM entries matched their original path, size
and SHA-256. See `sweep-exposure-producer/` under emulator
recovery.

The next +26 read-only replay traced the template and worker
stage dispatch separately. The engine reached position
949/7492 across seven operation-6 results. The seven completion
causes were zero, and the terminal `0x100B` send never ran.

Stock prepared frame indices 0 through 8, and all nine
producer messages reached the counter callback. All nine
descriptors also entered the template RAW stage at
`0x437D0DB0` and passed its context gate at `0x437D0DBC`.
The first eight reached the first reservation return at
`0x437D0E00` with valid handles and later entered `CapExpose`
and worker stage 7. The ninth descriptor `0x43DD3354`
passed the context gate and its producer message was consumed.
The trace ended without a ninth reservation return or exposure.
Its context `0x9CABA4E0` retained the unallocated `0xFFFF`
handle at offset `0x497C`. The earlier stage-4 workers
each returned zero at `0x43A8CF14`, including the two whose
sensor call returned `0x108` at `0x43858F88`.

Tasks 72, 96, 107 and 115 were back in receive waits after
the stall. The first unobserved transition is inside the
RAW stage between the context gate and the first resource
return. This precedes the next sensor launch. The
four existing DCIM files matched by path, size and hash
after shutdown. See `sweep-stage-five/` in emulator recovery.

The follow-up used the same cloned NAND and card with probes at
`0x437D0DD8`, `0x437D0DF2` and `0x437D0DFC`. All four
prepared contexts passed descriptor setup and precheck and
entered the RAW reservation at `0x437C16C4`. Three returned
handles and reached `CapExpose`. The fourth context
`0x9CAC4BC0` selected the same resource type `0x125` and
returned from the local pool lookup at `0x43754180` with a
zero result handle, as the first three had also done. It never
reached the reservation helper return at `0x437C1758`.
The context handle at offset `0x497C` stayed `0xFFFF`
and task 72 was sampled in `osal_rcv_msg_tmo`.

The zero-handle path calls `0x43A5A612` from `0x43754216`
with the resource type, count one and timeout `-1`.
Its `AsyncAllocNew` routine at `0x438956BC` builds
request `0x0001` with correlation value `0x0055`,
sends through `0x43A4F000`, then calls
`0x43A4F00E` to receive the reply without a timeout.
The expected reply is `0x8001` with the same correlation
value. The replay isolates the asynchronous allocation
path after local pool lookup. A probe at the send and
receive calls is needed to establish where that request
stops. The four existing files remained identical, and
the run produced two operation-6 results with zero
completion causes and no terminal sweep event. See
`sweep-raw-stage-return/{trace.log,summary.txt,task-wchan.txt,stall-registers.txt}`.

The next replay traced the fourth RAW reservation through
the send and into the reply wait. Client `0x00056110`
successfully sent the type-`0x125` request to DMM
`0x0061003C`. No reply returned to that caller.
`/proc/udm/dmm_local_que` retained the request with count
one, timeout `-1` and message `0x00550001`.
`/proc/udm/dmm_timer` showed the matching retry timer
`0x6521`. The earlier three requests returned handles
`0x4117`, `0x413B` and `0x449C`.

The running firmware used the standalone DMM config.
Active tables `0x30 → 0x31 → 0x3A` led to `0x3D` and
`0x3F`. Each leaf table exposed one 20 MiB extent of
type `0x163` for units of type `0x125`. At the stall
both were occupied.

| Handle | Physical address | Extent | Allocating client | Capture context holding the handle at `+0x497C` |
|---|---|---|---|---|
| `0x449C` | `0x96800000` | `0x0240` | `0x00056111` | `0x9CABA4E0` |
| `0x413B` | `0x99400000` | `0x0247` | `0x00056110` | `0x9CAC9F30` |

Each live unit had one allocation and one open reference.
The earliest handle `0x4117` was absent at the stall,
which establishes that the allocator reused an extent
within the same sweep. The two retained handles had
moved from their allocating contexts. The native path
at `0x437CF6E6` can transfer a RAW handle to another
context and clear the source field at `0x437CF736`.
The next trace needs to identify which consumer retains
these two handles and whether its close and free paths
run. This replay used the same cloned media, and all
four existing DCIM entries still matched by path, size
and hash. See `sweep-dmm-125/{trace.log,dmm-after.txt,dmm-after-ownership.txt,stall-owner-fields.txt}`.

The next read-only replay verified seven native transfers
in `Stage_InitializeSweepAndSpoolBranch` at `0x437CF6E6`
and their source-slot clears at `0x437CF736`. Five of the seven RAW handles reached
`0x43A6B650` for slot 0 from call site `0x4385D668`
and then reached the kernel `FreeUnit` handler through
`0x43A5A564` and `0x43895024`. The firmware identifies
the normal caller as SplitResize. It obtains an output
handle at `0x4385D5F8` and releases the input RAW buffer
only when the work routine `0x43556378` returns zero at
`0x4385D64E`. The nonzero branch emits
`SplitResize ERR: %x, %d`.
The other observed release gate at `0x437D2F04` compared
frame indices 0 through 6 against threshold 59, with its
bypass flag clear. That gate issued no slot-0 frees.

The two buffers remaining at the stall held handles
`0x487F` in context `0x9CAAFE00` and `0x44FA` in
context `0x9CAC9F30`. Both were at context offset
`0x497C`, and both output-handle fields at `+0x498A`
were still `0xFFFF`. Descriptor `0x43DD3454` for the
second context had callback `0x43A8938F` and stage byte
0. Its stage-0 branch goes through `0x43A893A4` to
SplitResize at `0x4385D5E4`. Descriptor `0x43DD33D4`
for the first context had a zero callback field at the
sample. The runtime trace verified successful SplitResize
releases for the first five frames and established the
pending descriptor for the last two. The next probe
needs to cover `0x43A89396`, `0x4385D5F8` and
`0x4385D64E` to distinguish missing dispatch, output
allocation and resize execution.

The engine reached 814/7492 and sent no terminal sweep
event. The next DMM request for type `0x125` was queued,
and all four original DCIM entries matched after shutdown.
See `sweep-dmm-release/{trace.log,summary.txt,dmm-after.txt,stall-consumers.txt}`.

The follow-up captured stage-0 dispatch, output reservation
and the resize return on the same cloned media. The first
SplitResize, descriptor `0x43DD3394` and context
`0x9CAC4BC0`, passed the output allocation policy, requested
DMM type `0x12D`, received handle `0x3D23` and returned
zero from the work routine. The firmware freed its RAW
input. Descriptor `0x43DD3454`, context `0x9CAC9F30`,
also reached SplitResize stage 0. On all 95 sampled
retries its output policy returned zero at `0x437C1CD6`.
The output reservation returned `0xFFFF` at `0x4385D5F8`
before either a `0x12D` allocation request or resize work.

The policy helper `0x437C5EFC` selects the RAW memory
queue and `0x43A6C668` checks the requested pair against
the front record. The snapshot showed two entries in
the selected bucket `0x43DC1548`, with both nodes holding
`{0x800000CC, 2}`. The retrying context requested
`{0x800000CC, 1}`, from its sequence word at `+0x49F4`
and frame index at `+0x1C0`. The firmware continued
retrying stage 0 with a nonempty queue whose front did not
match. The missing or prematurely removed index-1 entry
is the next point to trace at the native queue writers.
The DMM queue still held the next RAW request with two
live type-`0x125` units. Two operation-6 calls returned
position 0/7492 and completion cause zero, with no terminal
sweep event or new file. See
`sweep-split-resize/{trace.log,summary.txt,policy-live.txt,dmm-stall.txt}`.

The queue replay captured every append and unlink in the
same RAW memory bucket through the stall. For sequence
`0x800000CF`, operations 3 and 4 each registered one
entry at `0x437C15D0` for frame indices 0 through 3.
Both operations map to bucket `0x43DC1548` and append
through `0x43A6C8F4`. The duplicate pairs therefore came
from two native operation registrations per frame.

SplitResize for indices 0 and 1 passed the head check,
obtained output handles and popped one matching entry.
Task 96 removed the remaining index-0 token. The
index-2 context `0x9CAC9F30` then began retrying with the
remaining index-1 token still at the head. While that
context was retrying, task 96 unlinked the remaining
index-1 token and both index-2 tokens. The actual nodes
were captured at `0x43A6C6F8`. These removals used
mode 2 through `0x4375432A` from the cleanup loop at
`0x43A6FF48`, which scans for the exact key. The next
registration added both index-3 tokens. The stalled
SplitResize still requested index 2 with index 3 at
the head. Across the capped samples, two requests passed
the first policy check and 94 returned `0xFFFF` from
the output-handle call.

The failure frame varied across the replays. Index 1
registered and progressed in this run, and a later frame
lost its entries before its SplitResize finished. The
next trace needs the caller of `0x43A6FF48` and the event
that schedules that cleanup while the destination still
holds the RAW handle. This replay established task 96's
queue mutation and its ordering relative to the
SplitResize retries. It did not identify a missing
hardware completion. Both type-`0x125` extents remained
occupied and the next request waited. No terminal sweep
event or new DCIM file appeared. See
`sweep-raw-queue/{trace.log,summary.txt,fifo-stall.txt,dmm-stall.txt}`.

A follow-up traced all seven purges in a sweep that
reached 949/7492. Task 96 called the same native path
each time. Its callback thunk at `0x43A5D400` dispatched
the parent descriptor to Stage_WaitControl at
`0x437D2AF0`. It took the branch to `0x437D2B54`
and entered the exact-key purge at `0x43A6FF48` with
LR `0x437D2B59`. The three observed gate values were
zero in both successful and stalled cases. They came
from the normalized context flags at `+0x4E60` and
the owning object's fields at `+0x1BB8` and `+0x16EC`.
After each purge, `0x43A6FFD2` set the parent descriptor
to CapSeqID `0x10`.

For indices 0 through 5, SplitResize consumed one queue
entry and released the RAW input before Stage_WaitControl
removed the second entry. RAW index 6 transferred to
child context `0x9CAC9F30` before its cleanup. Its
SplitResize requests initially saw index 5 at the head.
Stage_WaitControl removed the remaining index-5 entry
and then both index-6 entries before SplitResize accepted
index 6. The transfer observed immediately after these
purges was to a different child context, `0x9CABF850`.
The parent descriptor had CapSeqID 7 when its cleanup
callback ran.

The producer is identifiable statically. Phase 6 of
handler `0x43A89E64` branches to `0x437D2F88`, which
passes callback `0x437D2AF1` and the parent descriptor
to `0x437C77E0`. Its call at `0x437C7804` sends the
message through `0x438948B4` to the capture-stage mailbox.
This replay traced callback delivery. A send-side probe
at that call and at the child spool enqueue would establish
the timing between both messages. The trace establishes
native parent cleanup ahead of a successful child resize,
with the hardware timing cause still open. No terminal sweep event
or new DCIM file appeared. See
`sweep-raw-purge/{trace.log,purge-summary.txt,stall-state.txt,dmm-stall.txt}`.

A paired timing replay recorded seven successful sends on
each path to receiver `0x43DBE10C`. The child spool
message used dispatcher `0x437C7145`; the primary parent
message used `0x43A6CC99` with callback `0x437D2AF1`;
the secondary parent message used `0x437C70C5` with
sequence key `0x800000CF`. The primary and secondary
parent sends followed each other and both returned 1.
The receive loop at `0x43894964` calls the mailbox
receive routine and dispatches its two message payloads
at `0x438949AA`. The secondary callback statically
looks up the descriptor's current section before
dispatching with the sequence key.

The repeat lost frame index 5. Times are host trace
timestamps relative to the first RAW allocation return.

| Event | Frame 4 | Frame 5 |
|---|---:|---:|
| Child spool send | 3383.328 ms | 3466.038 ms |
| Parent primary send | 3464.425 ms | 3523.798 ms |
| Parent secondary send | 3464.628 ms | 3524.010 ms |
| First observed resize result for frame 4, or blocked policy check for frame 5 | 3587.500 ms | 3595.730 ms |
| Parent cleanup begins | 4282.540 ms | 4282.966 ms |

Frame 5 first failed against the remaining frame-4 queue
entry. Task 96 removed the frame-4 entry and began the
frame-5 cleanup 0.426 ms later, before frame 5 retried
with its own key at the head. Its two tokens were both
removed by 4285.072 ms. The next spool message was at
4292.035 ms. The observable delay is between the
successful parent send and the cleanup callback.
The engine reached 814/7492, with the next RAW request
queued and no terminal sweep event or new media. See
`sweep-wait-spool-order/{trace.log,summary.txt,dmm-stall.txt,stall.txt}`.

A targeted receiver replay distinguished mailbox delivery
from cleanup execution. Frame 0's primary and secondary
messages reached task 96 at `0x43A6CC98` and
`0x437C70C4` within 63 and 226 µs. The corresponding
frame-1 receivers ran within 408 and 19 µs and its spool
callback ran within 409 µs. Task 96 executed the
frame-0 and frame-1 cleanup callbacks at 422.972 and
423.657 ms relative to the first RAW transfer. Frame 1
still held its RAW buffer and later retried against the
frame-2 queue head. The delay therefore occurred after
the first mailbox receivers ran.

The primary receiver stores a deferred callback through
`0x437C7B38` in one of five slots on the matching stage
record. The secondary receiver calls `0x43A6CFB2`, which
marks sequence-matching records at byte `+0x0B`.
The stage drain `0x43A6CFF2` can invoke deferred callbacks
at `0x43A6D04E` or `0x43A6D0A4`. Its caller
`0x43A6CBE6` is reached from native stage commit
`0x437C745C` and the stage sweep at `0x43A6CC8C`.
The next trace can distinguish these drain triggers and
the record state that allowed both parent cleanups in a
burst. The generic mailbox probes exhausted their
per-address caps before the sweep. The targeted receiver
probes captured all three sets of stage messages in the
replay. The engine recorded two operation-6 returns at
0/7492 with the next RAW request still queued. The four
existing media files matched and no terminal sweep
notification or new file appeared. See
`sweep-mailbox-receiver/{trace.log,summary.txt,dmm-stall.txt}`.


The native queue has distinct front and back insert paths.
`0x437C6184 → 0x43A6C8C8` inserts before the current
head, and `0x437C61DC → 0x43A6C8F4` inserts before the
sentinel at the end. Both store the two-word key at node
`+8` and `+12` in `0x43A6C88E` and link the node at
`0x43A6C760`. A front-only consume at `0x437C6040`
checks both words before unlinking. The separate
`0x437C6068` path searches for and removes a matching
record anywhere in the queue. The unlink helper at
`0x43A6C6F6` receives a pointer to the node pointer.
The enqueue wrapper calls the front and back insert
paths at `0x43A59B28` and `0x43A59B3E`. The common
removal wrapper `0x437542D4` selects between one
matching front removal, all matching records, or one
matching record anywhere in the queue. These static
sites can distinguish an earlier consume from a
request-wide cancellation of index 1.

The task-96 caller's return `0x43A6FF61` is inside
`0x43A6FF48`, which sends mode-2 exact-key removals
to multiple queue buckets. Six direct caller sites
were identified at `0x437D2B54`, `0x437D2BDE`,
`0x437D2E40`, `0x43A70048`, `0x43A70070` and
`0x43A700DC`. Several then use `0x43A6FFD2`,
which sets `context+0x4E5D` and writes CapSeqID
`0x10` into the descriptor. Tracing the entry LR
distinguishes the caller and determines whether
that terminal transition accompanies the purge.


#### Panorama RAW allocation tables

Static parsing with the record layout in RE_STILL_CAPTURE §1.1
maps DMM unit type `0x125` to extent type `0x163`.
In the standalone `DmmConfig.bin`, this type entry is at
`0x10DE8`. Each of tables `0x3D` and `0x3F` defines one
20 MiB extent of type `0x163`, at file offsets `0x4740`
and `0x486C`. Their parents are types `0x22E` (44 MiB)
and `0x26D` (20 MiB), both under table `0x3A` for
type `0x233`. The ancestry continues through table
`0x31` for type `0x330` and table `0x30` for root type
`0x11` at physical `0x92000000`. The 20 MiB extent
sizes are rules for the allocator. They do not prove
which table was active when the sweep stalled.

The kernel module's embedded `ConfigData` at
`.rodata+0x184` also maps `0x125` to `0x163` (relative
entry `0xF2B0`), but its rule `0xBA` defines two
`0x441300`-byte extents under parent type `0x20`.
The differing layouts give a way to distinguish the
active configuration with the guest's read-only DMM
rule, extent and unit tables.

The live extent table confirmed the standalone layout.
Extents `0x0240` and `0x0247` were children of tables
`0x3D` and `0x3F`, respectively.

The stock slot-release helper at `0x43A6B650` addresses
`context + 0x497C + 2 × slot`. For slot zero, it loads
the RAW handle at `0x43A6B664` and skips `0xFFFF`.
Otherwise it calls `0x43A5A564 → 0x43895024` at
`0x43A6B66C` and clears the slot at `0x43A6B676`.
Two static callers pass slot zero with argument 2,
at `0x437CDF00` and `0x437D2F5C`. These sites trace
the context's release path separately from the
previous `0x43A5A6B2` probe.


The WaitControl send at `0x437C7804`, the secondary
send at `0x437C7838`, and the spool send at
`0x437C77AC` use the same task mailbox selected by
`0x437C3590`. The common sender `0x438948B4`
stores the descriptor and callback or sequence key
at outgoing offsets `+0x14` and `+0x18`. Trace the
enqueue call and result at `0x438948F8/0x438948FC`
with the sender return address to distinguish the
three messages and align each with its dispatch.

#### Section 6 release gates deferred Panorama cleanup

An isolated stock retry on the pixel-motion candidate armed
read-only instruction probes just before shutter input. The
first attempt stopped responding before shutter input, so
the retry is the source of the capture evidence.

The section 6 record reaches normal commit at `0x437C7D10`.
When record byte `+0xB` is set, the branch at `0x437C7D40`
marks byte `+8` complete through `0x437C7CA8 → 0x437C7CCA`.
The subsequent finalizer from `0x437C758A` reaches the
section drain, where `0x43A6D010` sees `+0xB = 1` and
retains the completed record and its saved callback.

The later release arrives through the two-argument mailbox
thunk at `0x43A6CB0E`. The native receiver `0x437C72EC`
takes section and sequence in R0 and R1, resolves the
section, then calls `0x43A6CF6C` from `0x437C730C` to
clear matching `+0xB` bytes at `0x43A6CF90`. A successful
match tail-calls the section finalizer from `0x437C7318`
with the thunk return address `0x43A6CB11`, as observed.
The Thumb receiver pointer `0x437C72ED` is stored at
`0x43EE18CC`. The firmware also has a scan route via
`0x43A6CC52`, which did not execute for this batch.

At the stalled boundary, the first record was marked at
2.569 s and the next record for sequence `0x800000C9`
at 2.625 s. A normal section 6 drain blocked after each
commit. At 3.189 s the release cleared both records,
and `0x43A6D04E` dispatched the two saved WaitControl
callbacks 0.283 ms apart. Their task-96 removals used
sequence index 3 and 4 respectively. The trace recorded six
spool transfers, four successful SplitResize returns and
five operation-6 progress samples, ending at 678/7492.
The card's still inventory was unchanged and no native
sweep completion appeared. The remaining causal trace is
the sender of callback `0x437C72ED` and what controls its
enqueue timing relative to the next SplitResize request.

See `sweep-stage-drain-retry/{trace.log,summary.txt,queue-stall.txt,after-media.txt}`
under the emulator recovery directory.

The section 6 producer candidate begins at `0x43A701DC`.
It tests the halfword at `context+0x51D8` at
`0x43A701F6` and calls `0x43A6FF72` with section 6
at `0x43A701FC` when it is nonzero. The helper loads the
sequence from `context+0x49F4` and tail-calls
`0x437C78A0` with section and sequence. That wrapper
loads the native receiver pointer from `0x43EE18CC` and
sends through `0x438948B4` from `0x437C78C4`. The send
places section and sequence in R2 and R3, respectively.
Another path through `0x43A6FFB2` can send the same
message after a call to `0x43A6CB2C`. The two paths are
distinguished by tracing both helper entries and the
sender's return address.

The follow-up stock replay confirmed the section 6 producer.
The phase-1 dispatch `0x43A6ECC0 → 0x43A6ECE4` selected
`0x43A701DC` through the one-argument thunk at
`0x43A6C1F8`. Workers on task IDs 73–76 and 115 reached
the gate with counts 0–7. Count zero skipped the send.
All seven other sends returned 1 and delivered
`{section=6, sequence=0x800000C9}` to task 96 in
15–222 µs. No alternate producer was observed.

At the first persistent mismatch, the count-6 release reached
the receiver at trace time `1797490567578202` and examined
the frame-5 record for descriptor `0x43DD3394` with
`+0xB = 0`. The frame-5 WaitControl primary and secondary
then arrived 26.769 and 26.852 ms later. The secondary set
`+0xB` after the matching release. The next frame's secondary
marked both records before SplitResize requested key
`{0x800000C9,6}` and found frame 5 at the FIFO head.
The count-7 release eventually drained both callbacks. The
model investigation now needs the events that schedule
parent WaitControl entry and worker phase 1. Both mailboxes
delivered promptly in the observed failure.

The replay peaked at 949/7492 and produced no new still.
The guest DMM status showed type `0x125` pending with both
20 MiB holders occupied. See
`sweep-section-release/{trace.log,summary.txt,dmm-stall.txt,after-media.txt}`.

A subsequent replay moved the same inversion to frame 1 and
placed the early release inside the parent phase-4 interval.
The parent for descriptor `0x43DD3354` entered phase 4 at
`1797490791539715`. The next worker used descriptor
`0x43DD33D4`, moved from phase 0 to phase 1 in 87 µs, and
delivered the count-2 release at `1797490791581838`. SA0
starts 11 and 12 and their respective completion flags then
appeared before the Apollo result write at
`1797490791640187`. The parent copied the result at
`1797490791643050`, entered phase 5 after 0.675 ms and
phase 6 after another 0.180 ms. The first persistent
SplitResize mismatch requested frame 2 and found frame 1
at the head. This run returned two successful SplitResize
operations and three Apollo progress samples at 0/7492. It
left both 20 MiB holders occupied, one type-`0x125` request
pending and the still inventory unchanged.

The phase-4 parent calls `0x437CFD20`. The observed
`0x437CFFB2` result-copy branch requires local R6=1 and
therefore uses `0x437CFF52 → 0x4381883C` for the motion
call. The release preceded both SA starts in this replay.
The next probe belongs at the motion call and the device
submission boundary upstream of those starts. See
`sweep-parent-worker/{trace.log,summary.txt,dmm-stall.txt,after-media.txt}`.

The submission replay isolated the pre-start interval to the
first sampled mode-5 `SA Acquire` call. Parent phase 4 entered
`0x43819F58` from `0x43818A54` at relative 2033.944 ms.
The next worker reached release count 2 at 2079.956 ms,
while that call was pending. The acquisition returned zero
at 2089.840 ms, after 55.896 ms. Five further mode-5/6
acquisitions returned in 1.460–4.250 ms. The first mode-5 job
then ran, followed by mode 6, before the parent published
progress. Three operation-6 samples remained at 0/7492.
The guest again showed two active 20 MiB holders and a
pending type-`0x125` request. The still inventory matched.

Firmware diagnostic strings identify the stages inside
`0x43819FAC → 0x43953F68`: HW Open
(`0x43953F9E → 0x43AE341E`), SA Open
(`0x43953FB6 → 0x43AD67C6`), InputPrm allocation
(`0x43953FE2 → 0x43955754 → 0x438956BC`), and InputPrm
Open (`0x43954014 → 0x43AD65C8`). The aggregate trace
identifies the acquisition that spans the release. Each
nested call still needs entry/return timing to identify the
wait owner. See
`sweep-motion-submit/{trace.log,submit.txt,dmm-stall.txt,after-media.txt}`.

The nested-acquisition replay found an earlier inversion.
Count-1 release reached task 96 at relative 1132.534 ms.
The frame-0 parent entered phase 4 at 1133.581 ms and
registered its callback at 1324.428 ms. The first mode-5
SA acquisition began on the next frame at 1338.154 ms
and took 4.012 ms. The first SplitResize mismatch
requested frame 1 with frame 0 at the head. The ordering
can therefore fail before the parent acquires either Apollo
job. A later mode-5 acquisition took 24.286 ms, including
21.884 ms in SA Open `0x43AD67C6`. In that call, InputPrm
allocation took 1.327 ms. The InputPrm allocator requests
DMM type `0x174F60`, mapped to extent type `0x130` by
the standalone DMM config entry at `0x10B68`.

Two operation-6 samples returned 0/7492. The two RAW
holders remained occupied, another RAW request was
pending, and the still inventory and hashes matched.
The worker release can arrive during the previous parent's
phase 3 or 4. The next diagnostic needs to pair the worker
and parent enqueue events with the sensor and frame jobs
that precede them. See
`sweep-acquire-wait/{trace.log,submit.txt,dmm-stall.txt,after-media.txt}`.

### Sensor and image ordinals at the early release

In `sweep-sensor-ordinal/ordinals.txt`, frame preparation count
4 ran at 2300.946 ms, the parent entered phase 4 at 2305.906 ms,
and the section-6 release reached task 96 at 2345.652 ms.
All three entries report sensor counts A05/B05, IIF-end count 3,
and matching luma DMA count 3. Both subsequent Apollo geometry
stores returned +26 with those same counts. The worker release
and the two motion results therefore ran within one completed
image interval in this replay. This narrows the next comparison
to the guest dispatch order inside that interval.

At 2499.965 ms SplitResize first requested frame index 2 while
frame index 1 still headed the FIFO for sequence `0x800000CF`.
Later retries still requested 2 after frame 3 became the head.
The trace had no terminal sweep event. The guest-side post-run inventory is empty. Read-only inspection
of the retained FAT image found exactly the original four DCIM
files, and all four matched the pre-run sizes and SHA-256 hashes.
See `sweep-sensor-ordinal/after-media-offline.txt`.

A follow-up in `sweep-ordinal-retry.wld1rc/` reached the
mode-switch prompt. The test process exited with status 143
before it recorded a shutter event. The retry is evidence of
menu navigation only. Its logs are `drive-key-retry.log` and
`boot-key-retry.log`.

The detached repeat reached the mode-switch prompt and then
timed out waiting for the dial or scene picker. The last
capture, `sweep-ordinal-retry.wld1rc/dial-or-scene.ppm`,
shows the shooting overlay with the aperture and shutter
scales. The prompt-only keystroke retry did not apply because
the prompt was no longer visible. There was no shutter event.

The follow-up reached Sweep Panorama through the native Camera
Settings tab, page 1, Shoot Mode. Moving focus up to the page
selector before changing pages made page 1 reachable from page
6. The shooting-screen shortcut sometimes returned to the
ordinary SCN overlay. The successful replay used the visible
Shoot Mode row and confirmed the panorama dial item before
shutter input.

The scheduler probe resolved the active capture queue. The
worker's section-5 descriptor `0x43DD33D4` ran through
`0x43A72C42` with context `0x9CABA4E0` and queue object
`0x43D8955C`. Phase 0 returned zero, so `0x43A72C70`
incremented the descriptor phase and `0x43A72C84` invoked
the queue method `0x437E3A6D`. Another task began phase 1
22 µs after that requeue and sent the sequence release.
The previous parent was still in phase 4 and used the same
queue object when it later requeued its own phase 5 and 6.
The observed progression follows the normal scheduler
return handling. The release and both associated Apollo
results stayed within Sgc A/B count 11 and luma injection
ordinal 6. The replay reached 814/7492 with no new still.
See `sweep-ordinal-retry.wld1rc/{trace.log,native-ordinals.txt,native-after-media.txt}`.

The same replay shows the upstream section-5 producer.
The descriptor `0x43DD33D4` completed section 4 through
the phase-5 handler in the `0x43A8743A` dispatch table.
That handler advances via `0x437CCFE8 → 0x437C7674`.
For a changed section table entry, the latter sends a
message from `0x437C76D2` using callback `0x437C74D1`
from slot `0x43EDE724`. Task 96 advances the descriptor
and commits the old section at `0x437C7548`. The trace
showed this commit at `1797500448354366`, old section
object `0x43DC1630` and new descriptor section ID 5.
The section-5 dispatcher started 4.668 ms later.

The receiver calls `0x43A6CB50 → 0x437C7DE0` before
dispatching the new section via `0x437C7204`. Its admission
predicate `0x43A6D12E` evaluates the destination section's
queue and its own occupancy, limit and grouping fields.
At `0x43A6CD4A` the count byte at `+0x2D` must be
smaller than the limit at `+0x2C`. The optional scan
begins at `0x43A6D0E0` and examines records in the
destination section's list at `+0x14`. The observed
trace does not yet identify the branch values at that
predicate. In the same interval the earlier section-6
parent still ran phase 4 and the long Sgc1 one-shot was
armed without its A/B completion. Neither event had
occurred when the next descriptor entered section 5.

The live admission replay used the native Camera Settings route
with visual checks at the tab, page, Shoot Mode row and panorama
dial. The first boot screen wait expired while the panel was
black. Repeating the wait on the same VM reached the shooting
screen and the verified capture driver exited successfully.

All 19 section-5 arrivals targeted `0x43DC4B58` and returned
one from both the predicate and the admission wrapper. The
ordinary queue was empty, the block byte `+0x24` was zero,
the current count at `+0x2D` was zero against the limit
`+0x2C = 1`, and optional record-scan flag `+0x2E` was
zero. The first entry passed with an empty count and no
active group. Later entries matched group `0x201`.
This destination's single-entry capacity is available while
the previous parent still executes in section 6.

The count-17 release arrived at 26,222.107 ms while the
previous parent had yet to reach phase 6 at 26,247.080 ms.
Both times shared Sgc A/B count 35, IIF end count 18 and
matching luma injection ordinal 18. The firmware later
reached 2442/7492 before the RAW pool stalled with both
20 MiB holders occupied, another type-`0x125` request
pending, and unchanged card inventory. The native completion
event and new still were absent. The confirmed scheduler
gate allows the overlap without an intervening sensor or
luma completion. Changing its capacity would change the
guest's scheduling contract and would require additional
hardware evidence. See
`sweep-admission.xvt4DA/{trace.log,admission.txt,ordinals.txt,dmm-stall.txt,after-media.txt}`.

The RAW availability replay distinguished reservation, capture
completion, and spool ownership transfer. Section 4 phase 2
`0x437D1E38` invokes distortion and cutout geometry routines.
The raw sequence completion observed here was task 96's
`0x437C3B54` call from `0x437C73AE` in the section-advance
handler, with section ID 3 in the descriptor. The same handler
then prepares the section-4 transition at `0x437C73B6`.

At the count-3 inversion, the short Sgc A/B callbacks ran at
13868.571 and 13868.918 ms, followed by matching RC luma
injection 4. A long Sgc one-shot was programmed at 13886.220 ms.
The earlier parent entered phase 4 at 13908.809 ms. Task 96
ran EndRawSeq for the next worker descriptor `0x43DD3354`
and context `0x9CAC4BC0` at 13923.270 ms. Its phase 0 ran
at 13930.965 ms and release reached task 96 at 13934.410 ms.
The earlier parent's cleanup registration followed at
13973.387 ms and the worker's subsequent spool RAW transfer
at 13976.312 ms. The Sgc A/B, IIF end and matching luma
injection counts stayed constant across this interval.
The long Sgc remained armed. Another context's RAW
reservation at 13906.327 ms can be distinguished by its
context pointer `0x9CABA4E0`.

The replay used the verified native Shoot Mode route after
the first boot screen wait expired. The measured progress
peaked at 542/7492. Both type-`0x125` holders remained
occupied and another request was pending. The still inventory
was unchanged. See
`sweep-raw-ready.VNUbag/{trace.log,ordinals.txt,dmm-stall.txt,after-media.txt}`.

The sensor cadence has no runtime property in this candidate.
CamPig exposes the instance base and input-unit flag. The
frame tick and Sgc clock are compile-time constants at
33,367 µs and 27 MHz. The follow-up kept these values
and traced the native registration and consumption of the
two RAW memory queue entries.

Section 6 parent phase 0 calls
`0x43A89E84 → 0x43A6EE78 → 0x43A6B536`. The live
producer at `0x43A6B566` selected profile `0x11` and
called the registration loop at `0x437C14E8` once per
frame key. At `0x437C15D0`, that loop registered
operations 3, 4 and 6. Operations 3 and 4 each appended
to bucket 1. Operation 6 used bucket 3. No alternate
producer ran during this replay.

The successful SplitResize consumer checked operation 3 at
`0x437C1CD2`, popped its first matching token at
`0x437C1D86` and then checked operation 4 at
`0x437C1D98`. The operation-4 head check returned one
on the second same-key token. The two entries support
distinct checks in the native consumer. For frame 4, the
operation 3 and 4 registrations came from the same loop
at 3124.850 and 3125.472 ms, across a short sensor A/B
generation increment from 10 to 11. The matching luma
injection count stayed at 5. Other keys registered both
operations at the same sensor and DMA counts.

The native menu driver recovered from a delayed tile move
by resuming from the current menu. It completed capture
and reached 2170/7492. Both RAW holders remained
occupied, another RAW request was pending, and the
card inventory matched. See
`sweep-token-producer.4nH1n9/{trace.log,ordinals.txt,dmm-stall.txt,after-media.txt}`.

A scheduler timing comparison used the same binary, pixel
fixture, cloned media seed and stock UI route. Its only QEMU
option change was the deterministic TCG round quantum from
100,000 ns to 25,000 ns. Sensor, AIF and SA model settings
were held fixed.

The count-6 release reached task 96 at 5533.968 ms. The
earlier parent's phase 6 began at 5575.502 ms, 41.534 ms
later. Both shared short/long Sgc event counts A/B=13,
IIF end count 6 and matching luma injection ordinal 7.
The two Apollo results around that boundary also shared
those counts. The first stuck SplitResize continued to
request frame index 6 while the RAW queue advanced.
The shorter quantum still produced the ordering inversion,
so the 100,000 ns quantum is unnecessary for this failure.
Other clock and device timing hypotheses are still open.

The replay reached 949/7492. It left the two 20 MiB RAW
holders occupied and a type-`0x125` request pending.
The terminal event and a newly saved still were absent.
The pre- and post-run card inventories matched.
See `sweep-rr-quantum.jIcw3m/{trace.log,ordinals.txt,dmm-stall.txt,after-media.txt}`.

An AIF timer comparison used the original 100 µs TCG quantum
and changed the global `cxd90014-aif.delay-us` property from
2000 to 500 µs. The board's direct starts on `0xF3002000`
and `0xF3102000` complete on frame pulses. Timer-driven
groups observed after the first one-shot were
`0xF30A1000` (25 completions), `0xF3800000` and
`0xF3891000` (18 each), `0xF3881000` (8), and
`0xF30B1000` and `0xF3020000` (1 each). Load-descriptor
starts can also arm the timer. The global comparison
therefore includes the matching RC luma transfers and
several other groups.

The count-6 release reached task 96 at 4449.140 ms.
The same section-5 worker then invoked GMV resize at
`0x437D25A4` from 4453.039 to 4459.650 ms and returned
zero. The previous parent published its Apollo result
at 4471.918 ms and entered phase 6 at 4475.792 ms.
These events shared Sgc A/B count 11, IIF end count 6
and luma injection ordinal 7. The GMV resize belongs
to the worker's phase 2 through `0x43A6ECEE` and follows
its phase-1 release. This placement explains why making
that job finish sooner cannot reverse the observed
ordering. The global timer change still reproduced the
FIFO stall at 949/7492. RAW type `0x125` was pending
with both holders occupied, the terminal event was absent
and the card inventory matched. See
`sweep-aif-delay.4M0ll9/{trace.log,ordinals.txt,dmm-stall.txt,after-media.txt}`.

An isolated CamPig comparison added 33,367 virtual µs to both
A/B deadlines for the short Sgc1 one-shot with V=1336, H=202
and A at line 1335. It retained the original A-to-B spacing,
firmware register values, long one-shot, periodic frame clock,
AIF and SA timing settings. The trace verified three short
one-shots at 43,362 µs and four long one-shots at 389,320 µs.

The shot reached the native Sweep Panorama view and shutter
through the Camera Settings route. In the first persistent
mismatch, the short-shot B callback ran at 2096.950 ms.
The long shot was armed at 2122.134 ms. Task 96 entered
EndRawSeq for the next worker at 2162.607 ms and received
its count-2 release at 2182.846 ms. The previous parent
reached phase 6 at 2231.123 ms, 48.277 ms later. Both
release and registration remained within Sgc A/B count 5,
IIF end count 2 and matching luma injection ordinal 3.
SplitResize requested frame 2 while the frame-1 token
still occupied the FIFO head. Moving the short exposure
deadline by one modeled frame did not eliminate this order.

Three Apollo results were at 0/7492. Both RAW holders stayed
occupied with another type-`0x125` request pending. The
terminal event and a new still were absent, and the card
inventory matched. See
`sweep-short-sg-phase.VnOKEf/{trace.log,ordinals.txt,short-sg-phase.diff,qemu-sha256.txt,dmm-stall.txt,after-media.txt}`.

The read-only resource-generation comparison logged the
matching AIF buffer address and its pixel-generation ordinal
after each DMA write. It also logged the exact two address
words read by SA from descriptor offsets `+0x274` and
`+0x27C`. The stock SA start wrapper `0x43954244` opens
the two input handles through `0x43955EEC`, adds their
request offsets from `+0x1C` and `+0x20`, and writes
the descriptor words at `0x4395432A` and `0x4395436A`.

The native frame preparation at `0x437C3F60` copies
the global frame counter at `0x43DBE160` into
`context+0x51D8`. It copies the global sequence at
`0x43DBE128` into `context+0x49F4` at `0x437C3F74`.
The RAW queue registration derives its key from context
sequence and frame index through `0x43A6B512`; the
section-6 release sends the sequence and section number.
The observed payload was `{6, 0x800000C1}`. The shared
sequence identifies the active capture, while AIF writes
and SA address selection identify the image generations.

All five observed Apollo comparisons used consecutive
generations, from 0/1 to 4/5. The release inversion
occurred while generation 4 was already resident. The
previous frame-3 parent's SA start 16 read generations
2/3 at bus offsets `0x0CF34000/0x0CE00000`. The frame-4
parent's start 18 then read generations 3/4 at offsets
`0x0CE00000/0x0D068000`. No intervening matching AIF write
was needed because the ring already held both pairs.
Thus equal DMA completion counts across the two jobs
still corresponded to different input pairs.

The replay reached 678/7492. RAW type `0x125` was
pending with both holders occupied. The terminal event
was absent and the still inventory matched. The trace
does not support suppressing repeated motion inputs or
changing DMA buffer availability for this inversion.
See
`sweep-resource-generation.MTWyGZ/{trace.log,generation.txt,ordinals.txt,resource-generation.diff,dmm-stall.txt,after-media.txt}`.

The two longest baseline prefixes agree on the transition
that made the FIFO wait persist. In the 2442/7492 replay,
frame 16 passed with head 16. Release counts 16 and 17
were 53.837 ms apart, and count 17 found the parent
cleanup record before its mark. Count 18 later cleaned both
frame 16 and still-retrying frame 17. The next requests for
frame 17 then found frame 18 at the head. The 2170/7492
replay did the same two-frame cleanup for frames 14 and 15
after a 57.767 ms release pair. Both resumed releasing the
older token. The failed key had already been removed, so
the persistent retry could no longer pass its exact FIFO check.

A long-only timing comparison moved both A/B deadlines of
the verified V=1336, H=7868 Sgc1 one-shot by one modeled
frame period, 33,367 virtual µs. It retained their spacing,
the short one-shot, periodic frame clock and all guest
scheduling. The trace confirmed five long shots at
422,687 µs and four short shots at 9,995 µs.

The timing comparison reached the native panorama shutter
through Camera Settings. Release count 2 cleaned frame 1,
then count 3 arrived only 93.557 ms later with no cleanup.
Count 4 cleaned both frame 2 and the still-retrying frame 3.
Across 87 samples, the frame-3 request saw heads 2 and 4.
The same state transition therefore persisted with the
changed long exposure boundary. Progress reached 542/7492.
The card inventory matched and another RAW allocation was
pending with both 20 MiB holders occupied. See
`sweep-long-sg-phase.nNzmMT/{trace.log,ordinals.txt,baseline-prefixes.txt,control-prefix.txt,long-sg-phase.diff,dmm-stall.txt,after-media.txt}`.

A paired exposure-ready trace located the separate F22 waits
in section 3. Exposure setup initializes `context+0x4D7C`
at `0x438588E8` and adds flags according to the capture
configuration. Phase 13 waits for bit 1. The CamCore unit-1
completion wrapper `0x43A408AA` invokes the registered
callback at object `+0x84`, in this case the bit-1 setter
`0x43A59D86`. In phase 14, `0x438583FA` waits for the
remaining mask from `context+0x4D7C`. The sampled repeat
mask was `0x04000200`. The bit-0x200 callback was invoked
from firmware setup through `0x43A5DD16`, before the long
Sgc one-shot was armed.

In a regular generation, phase 14 used `0x04000200` at
4223.151 ms and returned at 4223.186 ms. Release reached
task 96 at 4243.346 ms after the preceding long B. In the
compressed generation, the new long shot was armed at
4264.393 ms. Phase 13 waited for bit 1 at 4277.888 ms.
The unit-1 completion callback set it at 4299.838 ms while
the long shot was still armed. Phase 14 used the same
remaining mask and resumed in 23 µs. EndRawSeq and
section-5 release followed before the previous parent
registered cleanup. The model's periodic CamPig service
currently delivers unit-1 armed status independently of
the long sensor deadline.

This read-only replay reached 678/7492, with no terminal
event or new still and matching card inventory. See
`sweep-exposure-ready.ORPHVl/{trace.log,ordinals.txt,dmm-stall.txt,after-media.txt}`.

A unit-1-only comparison held its armed completion status
while the measured long input Sgc transaction was active.
The trace verified retained status `0x03000000` at hold
release, with periodic frame pulses and AIF service intact.
During the compressed count-7 generation, the F22 bit-1
callback still ran at 5828.427 ms while unit 1's hold was
active, immediately after the `0xF3000000` unit-0 status
`0x0C000000` fired. Phase 14 then resumed and task 96
received release at 5843.239 ms with the long one-shot still
active. This distinguishes the documented unit-1 RAW-develop
callback from the observed Panorama bit-1 delivery.

This comparison still stalled at 1085/7492. Both RAW holders
remained occupied, another allocation was pending, and the
card inventory matched. See
`sweep-unit1-sync.bwU5wT/{trace.log,ordinals.txt,unit1-sync.diff,dmm-stall.txt,after-media.txt}`.

The matching unit-0-only comparison held armed status on
`0xF3000000` while the long Sgc one-shot was active.
Periodic frame pulses, AIF service and the unit-1 path
continued on their original clocks. At release count 18,
long Sgc B released pending unit-0 status `0x0C000000`.
CamCore object `0x43D6A190` then invoked the bit-1
callback at 10172.272 ms. Section-5 release reached
task 96 at 10182.910 ms, after the previous parent's
phase 6 at 10036.559 ms. Task 96 removed the expected
preceding key, frame 17. Subsequent frames continued
through native capture without the earlier RAW stall.

The engine recorded 56 operation-6 results and reached
7492/7492. It emitted capture event `0x100B` from
`0x437CF0EC` with sequence `0x800000BB` and wire status
`0xF008`. The stock UI showed the straight-motion warning
and the terminal DMM local queue had no pending requests.
The SA starts observed during capture used Apollo. The
card still inventory and hashes matched. The control
therefore demonstrates a full sweep and queue retirement,
followed by a separate terminal failure before saving.
The change remains an isolated emulator experiment. See
`sweep-unit0-sync.tgaXiN/{trace.log,ordinals.txt,unit0-sync.diff,terminal.ppm,terminal-dmm-units.txt,after-media.txt}`.

A second run of that binary reached 7492/7492 in 56
operation-6 results. The last motion callback wrote zero to
context `0x9CAAFE00+0x51DA` at `0x437CFFB8`. Task 96 ran
Stage_WaitControl for the same context. Its two gate
returns were zero at `0x437D2B28` and `0x437D2B30`, and
the cause-9 store at `0x437D2B3E` was never invoked. Only
9.439 ms after the motion store, task 73 read cause
`0x000F` at `0x437CF0B8` and emitted `0x100B/F008`
22 µs later. The formatter uses `F008` for causes above 6.
The sole observed owner-latch store at `0x437C3D2A` ran
about 1.899 s after the terminal event.

The finalizer used the same context. Its mode-2 call at
`0x437D096E` returned zero, then the cause test entered
`0x437D098E` for recovery. The stock DMM local queue had
no pending requests after capture.

A repeat capture on the same isolated card and running
guest reached the same progress with 56 motion results.
After the final zero store and WaitControl, the stock
geometry finalizer `0x437C8780` passed its projection
checks and called `0x437C81F8`. Mode 0 returned zero
from that worker. The canvas error latch at `0x43DC4C84` held 2,
and `0x437C8A7E` routed the zero result to the cause-15
branch at `0x437C8AA8`. User-visible status came from the
result store at `0x43A6FEA4`: it wrote 15 to the context
cause halfword 93 µs before the terminal callback read
it. The live trace also showed `0x43A6BDF0` copying
cause 15 among pooled contexts earlier in the repeat.
The final motion write and subsequent finalizer store
establish which producer supplied the terminal value.

Static follow-up located that latch in the stock sweep-canvas
state. Initialization clears it at `0x437C862E`. During
`UpdateSweepCanvas`, `0x437C8EE6` checks the current result
in R4 and `0x437C8EE8` reads the previous latch. The first
nonzero result is stored at `0x437C8EF4` and passed to the
stock `SWEEP_ERROR` log with its request ID. The canvas
path can exit through the two UnitOpen calls, a request
validation branch, the geometry preparer or `seq_brcEncode`.
A replay captured the first failure on request 0. Geometry
preparation (`0x437C8D74`) and composition width validation
(`0x437C9ED6`) both returned zero. The layout call returned
2 at `0x437C9FA2`, composition propagated it at `0x437C8E8E`,
and the latch stored it at `0x437C8EF4`. This identifies the
canvas result that remained active through finalization.
See `sweep-canvas-error.6TiKKr/first-error.txt`.

A second replay reached the SA0 channel-A doorbell for ZIMA JPEG
estimate `0x1B` after the native validation calls returned zero.
The command buffer had 50 MCU columns and 3056 lines, with both
output address and capacity zero. The model completed the doorbell
and wrote report status `0x80`. The native worker returned `0x31`,
which the wrapper mapped to 7, the layout request mapped to `0x100`,
and the canvas converted to error 2. The command and report dumps
are `sweep-canvas-error.6TiKKr/zima-{cb,rpt}-late.bin`.

Both captures left the same four still files and hashes.
See `sweep-terminal-cause.8koQ8f/{terminal-sequence.txt,trace.log,probes.fn,retry-offset.txt,terminal.ppm,retry-terminal.ppm,after-media.txt}`.

#### First UpdateSweepCanvas error

The first stock `UpdateSweepCanvas` request (ID 0) cleared
the geometry and compose-width checks. `seq_brcEncode`
called `0x43A862D2` and got error 2 at `0x437C9FA2`.
That result returned through `0x437C8E8E`, and task 74
latched it at `0x437C8EF4` in `0x43DC4C84`.
The latch had been cleared at `0x437C862E`. It carries the
first canvas error into the terminal finalizer.

The only SA start between compose-width validation and
the layout failure was the ZIMA startup entry
`0x11FE8200`, with all four source-A mailbox words zero.
The model delivered factor `0x80` under mask `0x80`.
The fingerprint above identifies a startup image. The
start therefore does not establish execution of the
BRC operation. See
`sweep-canvas-error.6TiKKr/{first-error.txt,first-trace.log,probes.fn}`.

A deeper cold replay traced the operation after successful
unit open and parameter validation. SA0 source A received
command `0x1B` at command buffer `0x8FE5CB00` and raised
completion. The worker returned `0x31`, translated to
wrapper status 7, native BRC status `0x100`, then canvas
status 2. The command supplied 50 MCU columns and 3056
lines, input offset `0x17C00000`, quantization bytes, and
report offset `0x0FE5D000`. Its output and capacity fields
were both zero. The model routed it through the shared
JPEG encode helper, which requires output-adjacent headers
and capacity. The retained report at `0x8FE5D000` was
`{0, 0x80, 0, 0}` (buffer full). The two control captures
retired all 56 motion results, emitted `0xF008`, and left
the card media hashes unchanged. See
`sweep-canvas-error.6TiKKr/{zima-estimate-sequence.txt,zima-cb-late.bin,zima-rpt-late.bin,after-media.txt}`.

An isolated QEMU candidate retained the unit-0 synchronization
experiment and split estimate command `0x1B` from the encoder.
It counted the existing synthetic JPEG scan using the command's
dimensions and quantization value. The first 800×3056 request
produced estimates of 56,287 and 64,644 bytes, both with native
status zero. Stock then issued `0x14` and encoded a 63,546-byte
scan at `0x9200024B`. The trace recorded 114 estimates and 57
canvas encodes, with no canvas error latch writes.

The sweep reached 7492/7492 in 56 motion results. The terminal
formatter emitted `0x100B/F000`, and the finalizer entered the
zero-cause branch. SA2 then started at `0x11EF3600`. A read-only
physical dump at `0x91EF0000` matched all 18,948 bytes of the
stock `sa_sweep_panorama.bin`. The first bounded observation
recorded seven `0x11` decodes and 30 `0x19` strip encodes, with
the processing dialog still visible at the end of the sample.
This confirmed that native stitch work continued after the
terminal callback. See
`sweep-zima-estimate.uCSui8/{bounded-trace.log,stitch-fingerprint.txt,stitch-mbox-0.bin,stitch-mbox-1.bin,processing-final.ppm,after-media.txt}`.

The longer repeat captured the native JPEG header at
`0x92000000`. SOF0 at offset `0x22A` specifies 8192×1856,
8-bit, three components. The repeat emitted three successful
strips totaling 160 pixels and then stopped encoding while
guest uptime and SA2 completions continued. Inspection of the
bounded trace likewise found repeating ready calls after its
30th strip. The first successful ready command and later
repeated ready commands used the same fields, and the native
ready callback still returned `0` and header length `0x24B`.

The SDF parent entered `ModulePanoramaCcnrEncode::Exec`
for fresh requests and reset the module's ready flag at
`0x4363A462`. Its child `ExecVfxEffectTransferStart` failed
before the encode and size-retry branches. At `0x438E06FE`,
the transition diagnostic reported prior VFX channel-0
state 2 and requested state 1. Semaphore acquisition had
succeeded. This transition was rejected and surfaced as 7
at `0x4364185C` and as `0x80000000` at `0x43639FD0` and
`0x4363AE98`. The card audit still matched all four original
files, and no sort command appeared. See
`sweep-zima-estimate.uCSui8/{long-panorama-header.txt,long-stitch-sequence.txt,trace.log,long-after-media.txt,long-processing-final.ppm}`.

#### VFX interrupt routing and native save

The unwired control completed VFX AIF transfers (25
completions with channel mask `0x1B` and one with `0x0B`),
but neither stock VFX handler ran. It encoded 26 strips,
then repeatedly rejected the VFX state-1 request because
channel 0 still held state 2. The card inventory remained
unchanged. See
`sweep-vfx-status.AbUX0R/{trace.log,after-media.txt}`.

The isolated comparison ported the board IRQ topology
from QEMU `514eb53b` onto the same unit-0 and estimate
candidate. The five enabled channel outputs of each VFX
AIF group feed an OR gate and then GIC IRQ 77
(`0xF3800000`) or 78 (`0xF3900000`). The port also uses
the equivalent GLib console token replacement from
`0719e58` for compilation. No VFX status or guest state
was written by the test harness.

The stock IRQ 77 entry received IRQ ID `0x4D`. Four
sampled channel-0 callbacks successfully moved state 2
through state 3 to idle. The sweep reported
`0x100B/F000`, reached the native `0x1A` sort, and wrote
`DCIM/100MSDCF/_DSC6488.JPG` to the cloned card.
The 458,752-byte still decoded fully at 8192×1856 in
YCbCr 4:2:2. Its SHA-256 is
`e573891af14937d216d2d4719a9c4b7b93a93f608d36c13869c3cdc76e393d7b`.
All four pre-existing stills retained their hashes.
This verifies the stock completion and save flow with
the model's synthetic JPEG scan. Stitch pixel fidelity
remains outside this result. See
`sweep-vfx-wired.65Y1Hq/{completion-sequence.txt,trace.log,after-media.txt,jpeg-probe.txt,jpeg-decode.framemd5,decoded-media/_DSC6488.JPG}`.

#### Guarded CFW settings and save comparison

Both clones booted from the same Panorama fixture on the IRQ-wired
candidate. Physical keys selected Wide and then Left through each UI.
Backup property `0x0107010C` moved from `00` to `01` and
`0x0107010A` from `01` to `00` on both clones. Key selection
restored Standard and Right before capture, matching the horizontal
motion fixture. During the CFW capture, the guard reported `state=UP`.

Both runs returned `0x100B/F000` and saved one new
`_DSC6488.JPG` of 458,752 bytes. Strict offline decoding produced
identical 8192×1856 YCbCr 4:2:2 frames. The complete file hashes
differed, with 311 differing bytes outside the identical 366,953-byte
compressed JPEG scan. The four pre-existing stills retained their
hashes on both clones. The CFW NAND hash matched the guard-up
checkpoint before lever-off, at suspend and after QEMU quit. The
offline card overlay had a clean header and retained the restored
settings. The JPEG scan uses synthetic pixels. This comparison
exercised capture at Standard and Right after checking both menu
changes. See
`sweep-guarded-twin.uXrVFZ/{settings-twin.txt,media-comparison.txt,cfw/overlay.txt,cfw/nand-after-quit.txt}`.

#### Wide and Left capture comparison

Physical keys left both matched clones at Wide and Left
(`0x0107010C=01`, `0x0107010A=00`) through capture. The
reversed 26-pixel input reached the stock 58-frame limit
and reported `0xF004`. An isolated extension accepted
up to 48 pixels of input translation and estimated a
42-pixel reverse fixture from adjacent luma frames.
That reached the wide target `0x2DC4` after 54 motion
results and reported `0xF000`.

The group-OR IRQ comparison then stopped encoding after
31 strips. A final group completion covered only channel 4,
leaving status `0x00010000` enabled under `0x00011000`.
The repeated handler calls read zero for channel 3 and
left the IRQ asserted. A separate candidate routed only
the primary write channel (3) to the VFX IRQ and retained
the channel 4 status for the stock callback to inspect.
This supported the observed capture and remains an
isolated IRQ model comparison.

With that candidate, both twins reached sort `0x1A`
and saved one 622,592-byte JPEG. Strict offline decoding
produced identical 12416×1856 YCbCr 4:2:2 frames and the
549,070-byte compressed scans had identical SHA-256
`8b114045e690f660f96231751ede36cf5444209d11877fb1ffb81ec9d1017b07`.
The four pre-existing stills retained their hashes on both
cards. Capture used synthetic image pixels.

The CFW guard was up during capture. The lever-off attempt
reached factor 7 but did not suspend during the observation.
The guest synced, HMP quit, and NAND matched the guard-up
hash before off and after quit. The offline card overlay
was intact and still held the initial Standard/Right bytes.
This run verifies live selection and save, with Wide/Left
persistence still unverified.

See `sweep-wide-left-twin.cbv1fC/{settings-twin.txt,media-comparison.txt,stock/final-vfx-status.txt,cfw/off-progress.txt,cfw/overlay.txt,wide-ch3-irq.diff}`.

A settings-only guarded repeat used the same Wide/Left
physical menu path, image inputs, staged UI and primary
VFX IRQ candidate. The sub-micro acknowledged factor 7
at lever-off. The kernel passed `cxd90014_pm_prepare`
and `syscore_suspend`, and QEMU suspended. The guard-up
NAND hash matched at suspend and after quit. Offline
parsing found a clean FAT12 settings overlay retaining
`0x0107010C=01` and `0x0107010A=00`. All four original
card media files matched. Thus the settings and IRQ
candidate can complete the physical lever-off path.
The prior failure occurred after capture, before the
sub-micro acknowledgment. That post-capture failure
has not been localized further. See
`sweep-wide-left-off.P3j1L2/cfw/{wide-left.txt,trace.log,boot.log,overlay.txt,nand-suspended.txt,nand-after-quit.txt}`.

The cold repeat first reproduced that settings-only
shutdown and cloned its saved card byte for byte. A new
QEMU process opened stock Panorama with Backup values
`00/01`; the guarded launcher accepted the existing
overlay with `enroll=0` and resynced the engine. A live
dump then read `01/00` without any further menu
changes. A physical shutter captured the restored
Wide/Left settings and saved a 12416×1856 JPEG whose
decoded frame matched the earlier stock Wide/Left
control. The four original card files retained their
hashes.

Three samples 20 seconds apart checked file publication,
an empty DMM queue and an armed guard before the lever
was turned off. The sub-micro acknowledged the request,
`cxd90014_pm_prepare` and `syscore_suspend` ran, and
the VM suspended. The guard-up NAND hash matched at
suspend and after quit. The final offline overlay still
held `01/00`. This verifies the complete cold restore,
capture, shutdown and persistence sequence in one
guarded replay. The role of the additional settle time
in the earlier failure remains unproven.

See `sweep-wide-left-cold.D7efl4/{reload-card-pair.sha256,first/overlay.txt,cfw/stock-cold.txt,cfw/restored.txt,cfw/post-capture-settle-3.txt,cfw/overlay.txt,cfw/nand-after-quit.txt,cfw/jpeg-decode.framemd5}`.

### Scene-derived panorama results

The integrated horizontal model derives motion from live AIF
luma, retains the registered strips, and provides the final
SA0 sort scan. Stock and guarded CFW saved matching decoded
Standard/Right frames. Stock Wide/Left saved JPEGs from both
grayscale PGM and RGB PPM scene inputs in isolated runs.

Stock Up/Standard first waited for factor `0x40` on the
SA2 full-stitch entry at `0x11EF0380`. It then posted a
source B compose request. The measured output was packed
YC, 3872 × 2160 with pitch 4352 and 47 contributing frames.
After factor `0x02`, native SA0 type `0x1A` sorted a
scene-derived scan and stock saved it on SD. The guarded
CFW twin produced the same primary scan bytes and decoded
pixels. The successful guard-up hash and clean overlay were
checked after power-lever suspension and quit. See
[the native save and scene evidence](../imaging/0014.%20sweep-panorama-notification-and-save-path.md).

#### The full-stitch picture is upright (2026-12-19)

The Up/Wide command held 58 frames, `0x870` (2160) at `+0x1C`,
`0x12D8` (4824) at `+0x20`, the output address at `+0x24` and
`0x1100` (4352) at `+0x28`. A pitch of 4352 bytes fits a row of
2160 packed YC pixels. The buffer is therefore an upright picture,
2160 wide, with the sweep length in rows and the pitch in bytes.
The earlier model wrote 2160 rows of 3872 pixels at twice the pitch
and accepted that length only.

The word at `+0x04` points to a table of 16-byte entries, one per
stitched frame, with the first and last row of each strip in 16.16
fixed point. It held 58 entries, evenly spaced, although the model
had compared 59 frames. The stock engine leaves one frame out of a
Wide stitch. The model refused that request, the sweep ended and no
JPEG was saved. It now follows the requested count and length. That
the omitted frame is the newest one is an assumption.

With this change the guarded CFW saved Up/Wide and Down/Wide as
5536 × 2160 JPEGs with EXIF Orientation 6. Sampled pixels matched
the RGB input with mean absolute errors 1.289 and 1.282 over 57
frame steps; the nearest wrong phase gave 3.7 or more. The stock
twins decode to the same pixels.

#### Repeated strip passes after a Wide sweep (open)

Cause found by static analysis: the next strip starts while the AIF control bit is still set. See [RE_INTERMITTENT_FAULTS](RE_INTERMITTENT_FAULTS.md) §3. The fix is not tested yet.

The last stage before the sort `0x1A` is a pass of SA0 type `0x19`
strips, opened by `0x18`. A horizontal Wide pass has 258 strips and
a vertical one 115. If a pass is cut short the stock engine opens a
new one, and the picture is saved after the first complete pass.
The number of passes varies widely in the emulator:

| Run (2026-12-19) | Passes | Result |
|---|---|---|
| CFW Wide/Up | 1 | saved |
| CFW Wide/Left | 2 | saved |
| CFW Wide/Down | 59 | saved |
| stock Wide/Left, second run | 781 | saved |
| stock Wide/Left, first run | 1880 | VM closed before a complete pass, nothing saved |

Passes stop at any strip from the 3rd on, and each strip reports
the same size as in a complete pass, so this is not the buffer-full
case. What cuts a pass short is not known; the spread suggests
timing in the model. A Wide save can therefore take minutes. The
log of the first stock run is in recovery,
`part2c-menu-walk/stock/panoWL-stall-sa.log.zst`.
