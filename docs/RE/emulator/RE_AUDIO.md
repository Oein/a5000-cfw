# Audio (microphone, speaker, operation beep): static + dynamic RE (fw 1.10)

Scope: what the a5000 firmware uses for audio, who owns it, what happens in the emulator today, and the
smallest model that keeps audio from ever blocking (plus an optional path to host sound).
Addresses are `av-cam.bin` VAs (VA 0x43541000 = PA 0x83541000) unless a module is named. `[?]` = not proven.
Method: Hex-Rays on a private copy of the av-cam IDB (`C:\a5000\emu\audio\`), libObj.so disassembly, string
cross-references, and three boots of the unmodified firmware with the `a5ktrace` plugin plus a scratch
memory-access plugin. Every boot used a pristine NAND clone.

---------------------------------------------------------------------------------------------------
## 0. TL;DR

1. **There is no Linux audio driver.** The kernel has no ALSA/OSS code, and no kmod in `/usr/kmod` touches the
   audio block. Android's `libaudio.so` is `scalar::AudioManagerHardwareDiadem`. It only forwards parameters
   (`microphone-enable`, `microphone-wind-noise-reduction`) to the engine over SDCom and has no PCM path.
   **All audio is owned by av-cam** (the µITRON engine):
   * "ADF" = audio data flow: paths, system sound, pins. Code ≈ 0x43555000–0x4358xxxx.
   * "AVIO" = audio/video I/O manager: 0x43592000–0x4359Bxxx.
   * "AIP"/"AudioIp" = the hardware driver: 0x438A5000–0x438BD000.
2. **The audio hardware is an on-chip block "AudioIp" at PA 0xF3420000–0xF3423FFF.** No IRQ was found for it:
   no `ena_int` call in the audio code. Its periodic handler runs from the AIP task at frame rate and reads
   the DMA position registers. So nothing waits on an audio interrupt.
3. **External codecs are compiled in but disabled on this model.**
   * The "ABB" external-codec SIO path is gated by `sub_438B87DC()`, a stub that returns 0.
   * "HIBIKI" (an SIO-controlled codec class in AVIO) has stub getters that return 0 for channel, CS port and CS
     bit.
   * The AVIO debug help lists the routing modes `"Mode [0:Off 1:Outside(ABB) 2:Inside(PiroshkiOnly)]"`. The
     a5000 therefore uses the **internal ("Piroshki") converters** [?: inferred from the stubs, not proven
     electrically].
   * In the emulator, no audio SIO transfer was ever issued (the probe on the AudioIp SIO sender `438B86B0`
     never fired).
4. **In the emulator today audio initialises fully and nothing stalls.** The catch-all register file under
   0xF3420000 reads back what was written. The av-cam log shows `[ADF][INIT]AUDIOIP INIT COMP` (probe
   `435619B8` hit), `[ADF][SYSND] PS ON`, and 16 system-sound table and volume registrations. The only
   polling loop in the audio bring-up is the audio clock generator 0xF2A01000, which is already modelled
   (`clkgen`).
5. **The boot-dialog navigation did not request a beep.**
   * Arrow/OK keys in the first-boot dialogs call `HighlightManager::playDirectionBeep`, which is an empty
     function in this build (libObj `0x37C3D4`: `push; add r7; pop`).
   * `AppWidgetBase::beepPlay`, `LkmBeepIF::ModelExecute` and every `ObjSystemSound` "BeepPlay" command were
     never called.
   * The later AF-lock test reaches the native sound request and playback dispatch (§4.4).
6. **Minimal plan:** keep the register-file behaviour (it already works). Later, add a `cxd90014-audioip`
   model with three ring-buffer DMA channels that advance their position registers in real time, and send the
   playback channel to a QEMU `audiodev`. Real movie audio additionally needs the **SA DSP** codecs
   (`sa_aaclcenc_nr.bin`, `sa_dd51enc_nr.bin`, …), which are not emulated. That is a separate blocker.

---------------------------------------------------------------------------------------------------
## 1. Hardware

### 1.1 AudioIp block, PA 0xF3420000 (16 KiB)
Evidence: every literal or `MOV32` in the AIP driver (`av-cam.mmio.tsv`: pages 0xF3420000/1000/2000/3000,
104 references). The functions are single-register accessors at 0x438B5E00–0x438B7640 and
0x438BBF00–0x438BC740. The block name comes from the debug strings `[AudioIp]…` / `13AudioIpDfsMgr` /
`10AudioIpLog`.

| Window | Registers (accessor) | Meaning (from the access pattern) | St |
|---|---|---|---|
| +0x0000–0x0010 | `438BC1A0/AC/B8` write +0x00, +0x04, then +0x08/+0x0C/+0x10 together | global config / address triple [?] | H |
| +0x0400 | bit0 R/W (`438BC160/170`) | enable/run [?] | H |
| +0x0410 | R: bit16 (`438BC180`), bit24 (`438BC190`) | status flags; **never read at boot** in the emulator | H |
| +0x0800, +0x0810 | written `1` (`438B60B8`, `438B60AC`), last step of init `438B1E78` | start / reset release [?] | H |
| +0x0C00 | `=1` (`438B7500`), bit0 (`438BC690`) | input-path enable [?] | H |
| +0x0C10 / +0x0C14 | bits1:0, bit8, bits26:16 (11-bit) (`438B6xxx` RMW) | per-channel gain/volume fields [?] | H |
| +0x0C20–0x0C4C | written once at init | path config [?] | H |
| +0x0C50 | 4-bit field, init writes `6` (`438B75E4(6)`) | mode/clock select [?] | H |
| **+0x1000 + 0x400·n, n = 0..2** | generic accessors `438B6030` (write) / `438B6040` (read): `addr = (0x3CD084 + n) << 10` | **three ring-buffer DMA channels** (§1.2) | H (structure S from code) |
| +0x1C00–0x1C60 | Dedicated PIN sample command, start/end pointers, arm, selector and status polling. The stock AF-lock, electronic shutter and self-timer use this window (§4.6–4.9). | PIN system-sound transfer | V |
| +0x2000–0x2444 | DSP parameters written in bulk (`438B6590`, `438B677C`). Reads at +0x2060..+0x206C and +0x2360 (`438B60C4`) are only compared, never polled | processing chain "AUDIO_IP_CONFIG_TYPE_VGS/PR/MF/BANDI/CONS", mixer [?] | H |
| +0x2400–0x2444 | `438B75F0`: +0x404 &=~0x100; +0x408=0x00020001; +0x440=0x09000002; +0x444=0xF30C000C; +0x400 \|=1; +0x404 \|=0x100 | serial-interface / format setup [?] | H |
| +0x2C00–0x2C08 | bits 0,1,4 (+0x2C00), mask 0xFFFFECCC (+0x2C04), bit0 (+0x2C08) | switches [?] | H |
| +0x3000–0x305C | `438B5F50`: 21 words then +0x3000 = byte. Init values 0x18B7, 0xCA4A, 0x21B6, 0x052A, … (boot log) | IIR filter coefficients (low-cut / wind NR) [?] | H |
| +0x3400 | 16 bit-fields packed from a struct (`438BC600`) | filter / ALC control [?] | H |
| +0x3800–0x383C | 16 × 14-bit (`438BC354…4F8`), init 0x3F85, 0x39F2, … | system-sound interpolation FIR, ×4 at boot (§7.3) | V (static) |
| +0x3900–0x3908 | bits 0, 8, 4, 20, 14:12, 24 (`438BC23C…314`) | control [?] | H |
| +0x3C00–0x3C28 | single-bit switches (`438B5EE4…5F44`, `438BC1CC…`) | path on/off [?] | H |

The full boot-time write sequence is in `docs/runtime/io_after_boot.txt` (lines 557–647). It matches the
emulator run exactly.

### 1.2 The three DMA channels (+0x1000 / +0x1400 / +0x1800)
They are reached only through veneers (offset in r1):

| off | access | veneer → users | meaning [?] |
|---|---|---|---|
| +0x00 / +0x04 | R/W pair | `43AB23EA` (read both), `43AB23A4/A8` (write both) | ring **base** / **size** |
| +0x0C | R/W | `43AB239C` (write), `43AB23DC` (read) | software **pointer** (host write pointer for playback). `438B8804` rejects values that are not 64-byte aligned or outside [base, base+size] |
| +0x14 | R | `43AB23D6` | **hardware position** (current DMA address) |
| +0x18 | W | `43AB2394`, e.g. `0xC0000000` | flags |
| +0x1C, +0x3C | R | `43AB23D0`, `43AB23CA` | status / counters |
| +0x2C, +0x38 | W `1` | `43AB23C2` / `43AB2384` | start / kick |
| +0x30 | W | `43AB238C`: `12` = stop (`438B8D58`, all 3 channels), `124` = run (`438B8F30`, ch1) | mode / enable |

* `438B9460`: copies ch0 base/size to ch1, and ch0 +0x0C to ch1. So ch0 and ch1 share one buffer [?].
* `438B9284`: programs ch0.
* `438B8804`: moves the ch2 write pointer. So ch2 = playback (system sound, movie playback) [?] and ch0/ch1 =
  capture plus monitor [?].
* The playback start routine at `438B9138` writes mode `0x7D` on channel 2,
  then flags `0xC0000000` and the two kick registers. The write-pointer
  validator treats the end address as exclusive.
* The opt-in emulator model follows that kick and reads the channel-2
  ring at 48 kHz in stereo S16. It advances the read cursor by the
  bytes accepted by the QEMU audio backend. QTest verified inactive
  default behavior, data availability, a ring wrap, Stop and byte-exact
  PCM in a WAV file. The stock gallery has yet to start channel 2 in
  the native MP4 replay.
* **Periodic poll:** the AIP task dispatch table (`43AB1732`, entry `43AB077E`) calls `438B3984` →
  `438B1950` at frame rate (≈60 calls/s wall-clock in the emulator, consistent with the 60 Hz SYSV VD [?]).
  `438B1950` reads `+0x14` of all three channels and posts the positions to the ADF (queue 0x69000C). In
  the emulator `0xF3421014` is read about 12 000 times per few minutes and always returns 0. Reader found
  with the memory plugin: `pc=438B6046`.
* Memory for the rings comes from the engine memory map table `dword_43B28F20` (keys 0x690000, 0x690200,
  0x690218, 0x69021D, 0x690228 in `438B1E78`).
* Bus arbitration is set by `AicSetDicArb`: `sub_43A97114(80, …)` = read port, `(108, …)` = write port
  (`438B251C`).

### 1.3 Clocks and reset
* Global clock setup reaches `0x438BCCAC` (the probe at `0x438BCCD4`
  hit at boot on `liro-kliro_1`):
  * `0xF29000A4 = 0x100000` (clkrst3).
  * clkgen **0xF2A01000**: `+0x10 = 0`, `+0x00 = (v & 0xFEFFFFC0) | 0x1B`, `+0x160 = 3`, poll `+0x04` bit0,
    `+0x30 = 1`, poll `+0x30 == 0`.

  The QEMU clock register file handles the lock and update polls.
  The callsite is in global clock bring-up. The AudioIp path uses
  the shared `0xF2A21000/0xF2A22000` banks described in §4.7.3.
* `438B251C` (AudioIp HW init):
  * `PblSgSyncSel(19, {1, 2})`: sync-signal-generator selection, ties audio to the system frame timing [?].
  * `PblClkCtl(20, {0x000C0004, 0x00300010})` (`43AB4F98` → clock-register offset 320 of the Pbl clock
    table); `PblClkCtlOff(20)` in `438B23F0`.
* AVIO output frequency diagnostics `asof`/`agof` use enums 0, 1 and 2 for
  32, 44.1 and 48 kHz (§4.7.3).
* Recording volume range: `0-63`. Speaker volume: `0-15`. Speaker mute masks: L/R/both (`asspmute`).

### 1.4 Codec and output routes
| Item | Evidence | a5000 |
|---|---|---|
| **ABB** (external audio codec on SIO) | `438B7714` / `438B7780`: SIO request byte0 = 1, mode 3 or 2, **4 MHz**, 5-byte frames, tx `0x43C10EC5` = `81 00 00 00 00`, tx `0x43C10ECA` = `80 80 00 00 00`. `438B77E8`: generic write. `438B8AEC`: 1 263 158 Hz, 41/49-byte frames. All go through `438B86B0` → SIO server 0x740017. **Channel/CS come from `byte_43E734CE/CF/D0`**. | The predicate at `0x438B87DC` loads the separate byte at `0x43E734D1`, initialized to zero. The stock board-ID init writes the three adjacent configuration bytes. The `0x438B86B0` sender remained idle in the emulator traces. |
| **HIBIKI / HIBIKI2** (AVIO "acl_hibiki", `6Hibiki` class with Input/Output/Power queues) | `43596F40` prints "SIO ch, CS port, CS bit". Its getters `4359424C/58/64` and `43594C2C` return zero. The register dumps in `43598614` print constant zeros. | The stock SystemSound profile runs on this AVIO object and queues output controls (§4.7.5). Its physical codec transaction remains unverified. |
| HDMI audio | hdmi.ko maps "hdmiaudi" 0xF2A20000 (0x2C) (RE_DISPLAY_GPU §6). av-cam `ProcHdmiAudioMonitor` / `ProcPinCtrlHdmiAudio` | output only when HDMI is attached. Out of scope; regfile is enough |
| Speaker amplifier / mute GPIO | AVIO `SetSpMute` (`43593860`) reaches the unsupported-operation branch of the local vtable (§4.7.2) | Physical control remains open |

An earlier SIO channel 1 trace captured about 6,000 repeating frames
with prefixes `00814080` and `6704012B`. The AudioIp external ABB sender
remained idle. These frames have no established SystemSound attribution.

---------------------------------------------------------------------------------------------------
## 2. Software owners and paths

### 2.1 Operation beep (system sound)
```
UI (im.elf / libObj.so)
  AppWidgetBase::beepPlay(id) @0x345164 ─▶ LkmBeepIF helper @0x3865A4 ─▶ ObjSystemSound (libObj, created at boot)
      reads /usr/share/avsystemsound/beeplist.txt + *.bin  (AvbbcFileReader, "FileEnd" seen at boot)
      ExecCmdRsrcAcquired[SysConstraint]BeepPlay[AaLifo]  (resource arbitration, then AVBBC command)
  ──AVBBC queue 0x61003C──▶ av-cam ADF
      AdfCmdSystemSoundCtrl (vtable 0x43E79888) ─▶ AdfSystemSoundRequest:
          REQ BIZ  @0x43566AB4  (APP-type beeps, data in the SDS system-sound table)
          REQ PIN  @0x43566938  (PIN-type beeps: shutter KA/SHA/KASHA, focus lock)
      ─▶ AudioIp PIN sample window for AF lock (§4.6) ─▶ output stage [?]
```
* Boot (seen in the emulator):
  * libObj: `ObjSystemSound_Create`, `InitParam`, `onStarting`, `AvbbcFileReader FileEnd`.
  * av-cam: `SET TABLE` ×16 (`43566F98`), `SET_VOLUME` ×16 (`43567310`), `PS ON` (`43565ED8`).
  * Entering the shooting screen: `ExecCmdGetInfPin`.
* `beeplist.txt` fields: `BeepID_Name, ID, MemoryType (APP|PIN), FileName, RsrcAcsType (AA_RT|AA_FIFO),
  Priority, KindID`.
  * 48 IDs: 0x00 STARTUP … 0x2F RING_CCW. Many have no file (`None`).
  * PIN beeps: 0x01 KA, 0x02 SHA, 0x03 KASHA, 0x04 FOCUSLOCK.
* The 24 installed sample files are 640–9,280 bytes each and divide into
  1,918 records of 32 bytes. At offset zero modulo 32, the observed byte
  values are exactly 0–8 and 16–24. The other positions collectively
  contain 255 distinct byte values. The meaning of the first byte, the
  sample representation and the playback rate remain unconfirmed.
* The UI paths tested (first-boot dialogs, menus) do not beep at all: `playDirectionBeep` is empty, and
  `beepPlay` / `ModelExecute` were never reached. Beeps worth testing later are AF lock (half-press), the
  self-timer, CAUTION, and REC start/stop. They need the shutter keys and recording to work first.
* The user setting "Audio signals" is persisted by `ObjSystemSound::BackupControl` (`CallBackFuncReqSound`,
  `CallBackFuncSetVolume`), and av-cam keeps its own copy via `AbbSysndBackUpCtrl`.

### 2.2 Movie recording audio (capture)
* Internal stereo mic → internal ADC → AudioIp capture ring (ch0/1 [?]).
* `AvcEncAudioModule` (`TskAvcAudio1Thread2Instance`) then encodes on an **SA DSP**:
  * `FUNCID_CORE_SA_LOAD … codectype`.
  * ODL-loaded `/usr/sabin/sa_aaclcenc_nr.bin` (AAC-LC + NR, MP4), `sa_dd51enc_nr.bin` (Dolby AC-3,
    AVCHD) and `sa_integenc_nr.bin`.
* The AIP also drives an **"LPS"** SA program through mailboxes. `438B48D8` `LPS GetMailBox` calls
  `slp_tsk(-1)` until the SA callback wakes it. With no SA emulation that call **would hang forever**. It is
  not executed during boot or in the shooting UI.
* Wind-noise reduction and the low-cut filter go through `AdfCmdInputCtrl::SetLowCutAudioIp` → AudioIp
  +0x3000 coefficients [?].
* Android only toggles mic enable / wind NR through SDCom (`libaudio.so`).

### 2.3 Playback audio
* `AvcDecAudioModule` / `McAvcDecAudio*`: AC-3 parser and `sa_ac3dec.bin`, `sa_aaclcdec.bin`,
  `sa_bd_lpcmdec.bin`; BGM via `bgmdec_audio_*` (mp3).
* Decoded LPCM goes to `McPinAudioEditor` (copies with DMAC link lists) → ADF pin → AudioIp playback ring →
  speaker, or HDMI audio.

### 2.4 S80 playback volume control

The stock and CFW controls previously matched the displayed 0-to-1 step
and group 123 raw 15-to-14. The CFW repeat also observed Backup
`0x0107004A` change from `01` to `02`. That trial measured the setting
path. [S80 menu evidence](<../menu/0013. playback-items-root-cause-and-wiring.md>).

| Stage | Stock static checkpoint |
|---|---|
| Model request | `@M008` command 2 reads `0x12008002`. `libObj.so+0x595494` accepts levels 1–16, calls `+0x594D24`, and writes Backup only when that call succeeds. |
| Speaker message | Thumb disassembly at `libObj.so+0x594D24` shows absolute-set type 0 in parameter `0x1001` and the requested level copied to both channels in `0x1002/0x1003`. The model sends category/message `0x3450/0x1120` synchronously and checks result parameter `0x10001` at `+0x594960`. |
| Speaker sequence | The factory at `libObj.so+0x23C148` creates the Set Vol sequence. Its validator `+0x23C6E4` applies the 1–16 bounds and updates both stored channel values through `+0x230D4C`. The sequence at `+0x23CA08` also issues output-volume subcommands and waits for their result. |
| Engine hand-off | The lower command at `libObj.so+0x23BCE4` checks the channel level, and `+0x23BC44` emits a 12-byte `OUT_SET_VOLUME` request through OSAL queue `0x58003F`. It converts command `0x020F`, writes the volume byte at offset 8 and uses sequence key `0x820F`. Engine message-table entries at `0x43B2A2AC` and `0x43B2D324` pair `0x020F` with internal key `0x69029B`. |
| AVIO level | `av-cam 0x43574538` converts request levels 1–16 to slider levels 0–15 and submits operation 4. The AVIO dispatcher at `0x43591818` calls `0x435914D0`, which clamps the level to 15 and calls the codec-facing setter at `0x4359630C`. |
| Speaker codec | `0x43594270` indexes the runtime table at `0x43E61A98` with `15 - level` when selector word `0x43D3C1E8` is zero. The alternate table is at `0x43E61A42`. `0x43597E20` inserts the lookup result into bits 5:0 of the shadow byte at `0x43E61C18`, and `0x43597E24` stores it. |

#### 2.4.1 Native slider-to-codec trace

A stock M-mode QEMU replay changed all 16 levels using physical keys
in Setup and reversed back to 0. Both directions reached the AVIO
lookup, selected the default table, and wrote the matching six-bit
speaker code. The active lookup matched an independent memory read.

| Displayed level | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 | 11 | 12 | 13 | 14 | 15 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Codec code (hex) | `00` | `04` | `0D` | `11` | `16` | `1B` | `1E` | `1F` | `20` | `21` | `22` | `23` | `24` | `25` | `26` | `27` |

Independent reads of the shadow byte confirmed `00`, `04`, `27` and
`00` at the settled checkpoints. Four words at AudioIp `+0x0C10`
stayed zero at those same checkpoints. The AVIO codec commit path
reached SIO queue submission at `0x43596C92` during the repeat. The
trace identifies the requested shadow code and does not establish the
matching serial payload, physical attenuation or a PCM gain curve.
The power lever suspended the guest. Both FAT32 copies and the six
original media hashes matched after quit. Screen, trace and audit
evidence is under `firmware-re-s80-gain/live/` in emulator recovery.

For the playback comparison, use a clip with a continuous reference tone,
verify advancing playback, then measure distinct repeatable gains for the
same movie timestamps while changing S80. Trace the two model payloads,
the engine command and completion, and the AudioIp playback DMA position
or samples for those timestamps. The established boot register-file
behavior is insufficient to prove PCM output gain.

The retained channel-1 native proof in §4.3 supplies a nonzero
reference fixture: the `MAH06488.MP4` from
`s80-native-gallery-visible-reservation-seven/` and its matching
`native-ch1.wav`. The AudioIp monitor copies the guest DMA bytes
directly to the QEMU sink. Its register-file write path stores
AudioIp register values without applying playback gain to the
output samples. The WAV can therefore detect gain applied in
guest software upstream of that ring. It cannot measure gain
applied by the physical output stage after DMA.

### 2.5 Stock-indexed synthetic movie control

Four existing emulator-recorded `MAH06488.MP4` files were 1,289
bytes each. FFprobe rejected each with an empty sample-description
table. The previously authored AVCHD clip passed host decoding but
did not appear in the stock AVCHD library. [AVCHD admission evidence](<../menu/0012. menu-fix-phase-and-acceptance.md#synthetic-avchd-card-admission-trial>).

A new six-second fixture uses a moving 1440 × 1080 H.264 pattern at
30000/1001 fps and an AAC-LC 48 kHz stereo tone. FFmpeg decoded both
tracks after extraction from the FAT32 image. The clone contained
`MP_ROOT/100ANV01/MAH00001.MP4`. On pinned `a1c673d` stock firmware
created the image database, and Folder View (MP4) indexed one movie
as `100-0001`. The guest also reported the matching view mode
`0x01070079 = 00 00 10 00`. The post-run MP4 matched the input.

Opening that entry reached the native movie screen. The movie picture
stayed black and the timer remained at `0:00:00` across repeated
screenshots. The control panel's speaker button still opened Volume
Settings. One 400 ms Right hold illuminated two slider marks and
changed Backup `0x0107004A` from `01` to `03`. The sampled AudioIp
block at `0xF3421800` remained all zero and the four sampled words
starting at `0xF3420C10` stayed `1,0,0,0`. These register reads apply
to this stalled playback only. Stock media registration and the
in-player control worked. Advancing decoded output and gain on
decoded samples remain open. Reusable card images, screenshots and
host and guest checks are in `s80-volume/` under emulator recovery. The follow-up
[decoder-open trace](<../playback/0001. video-playback.md#8-pinned-stock-mp4-playback-trace>)
locates the first missing acknowledgement before the MP4 reader.

---------------------------------------------------------------------------------------------------
## 3. What happens in the emulator today (3 boots, unmodified firmware)

| Check | Result |
|---|---|
| Audio init | **completes**: `438B251C` (HW init) → `[ADF][INIT]AUDIOIP INIT COMP` (`435619B8` hit once) |
| Busy waits | only clkgen 0xF2A01000 (+0x04 lock, +0x30 self-clear), satisfied by the `clkgen` regfile |
| IRQs | none used by audio |
| MMIO | all AudioIp accesses land in the `io-f0` catch-all regfile (`-d unimp`: ~100 distinct registers, each written once at init, plus the periodic +0x1014 read). No guest error, no timeout message |
| DMA position | `0xF3421014` (ch0 +0x14) always reads 0. The AIP keeps reporting a static position. Harmless while nothing records or plays |
| SIO | no audio SIO transfer (ABB/HIBIKI stubbed) |
| Beep | system-sound tables and volume registered; no request issued by the tested UI flows (§2.1) |
| Movie key | with NO CARD the camera refuses before any audio start (no AudioIp start probe hit) |

---------------------------------------------------------------------------------------------------
## 4. Minimal emulation plan

### 4.1 (a) So that nothing blocks: required now = nothing new
The existing behaviour (regfile at 0xF3420000 + modelled clkgen 0xF2A01000) is already sufficient for boot,
UI, menus and the beep table setup. Keep it.

Optional hardening as a real model, `hw/audio/cxd90014_audioip.c` (`cxd90014-audioip`, PA 0xF3420000, size
0x4000, mapped over the regfile):
1. Register-file semantics for all config windows (read back the last write, reset 0). The boot log is the
   reference.
2. **DMA channels** n = 0..2 at +0x1000 + 0x400·n. On a "run" write (+0x30 = 124 with +0x2C/+0x38 = 1),
   start a timer that advances `+0x14` from `base` through `base+size` and wraps, at
   `rate × channels × bytes/sample`. On +0x30 = 12, stop and leave `+0x14` where it is.
   * For playback (ch2 [?]) never pass the host write pointer `+0x0C`.
   * For capture (ch0/1 [?]) write zeros (silence) into guest RAM as the pointer advances, so encoders see
     real-time data. The `+0x1C`/`+0x3C` semantics are open: read back the last write.
3. Level-meter registers +0x1C00… return 0 (silence). That is the correct "quiet room" reading.
4. Do **not** generate IRQs: none are consumed.
5. The real blockers for movie recording and playback are the SA DSP mailboxes (LPS `slp_tsk(-1)`, codec
   SA open). They belong to an SA HLE, not to this model.

### 4.2 (b) Optional: host sound

The default-off AudioIp playback option opens a QEMU
audiodev for channel 2. It reads 48 kHz stereo signed
16-bit little-endian PCM from the firmware producer
at `+0x0C` up to the ring limit and advances the hardware
consumer at `+0x14` by the bytes accepted by the sink.
The system-sound rate and native movie activation are
separate open checks. See the build guide for the WAV backend.

The exact class-1 recording build with this optional
sink passed a default 426-second stock regression
with zero failed checks. It completed three HOT
resumes, MTP, SD removal and reinsertion, still capture,
playback and the final shell check. All three new
5456 × 3064 JPEGs decoded fully and all three ARWs
unpacked at 5504 × 3656. The four original stills
and both FAT32 copies matched. Evidence is under
`audioip-playback-platform-regression/` in recovery.

The same default stock checks passed in 425 seconds on the
linked AAC/AC-3 overlay with both SA3 codec options and the
AudioIp playback sink disabled. Two new JPEG/ARW pairs
decoded and unpacked successfully. Four original stills and
the two FAT32 copies matched. Both codec options also passed
their individual QTests with the recorded command layouts.
See `audio-codecs-default-regression/` and
`movie-overlay-merge/avchd-ac3-overlay-build/`.

### 4.3 Stock MP4 audio on AudioIp channel 1

The stock MP4 player reaches `ProcAipCmdExecuterPbAudio0` and programs channel
1 at `0xF3421400`. Mode `0x7C` and a `+0x38` kick start from the guest
address at `+0x0C`. The initial `+0x18 = 0xC0000000` is outside the ring.
The native driver then posts the exclusive producer address at `+0x18`.
Mode `0x55` uses the `+0x2C` kick to commit subsequent producer addresses.
The consumer reports its current address through `+0x14`.

The separate default-off `-global cxd90014-regfile.audioip-monitor-playback=on`
uses a QEMU audio backend for this 48 kHz stereo S16LE ring. It consumes
bytes within the published bound, wraps at the configured size, and advances
the consumer only for bytes accepted by the backend. A channel 0 capture
start stops active channel 1 playback so the existing capture cursor mirror
can take ownership.

The isolated linked QTest verified bounds, wrap, mode-specific kicks,
capture handover, and the default-off control. Its WAV intervals matched
samples independently decoded from card AAC. In the physical-key stock
gallery replay, the consumer advanced to the final exclusive address
`0x969B9D40`. The closed WAV contains 16,016 stereo frames. All 64,064 PCM
bytes match a strict independent AAC decode of the source MP4 at byte range
`[0x4B00, 0x14540)`. The first 42,240 PCM bytes also match the captured
guest DMA ring exactly. The movie's visible panel stayed on the same
decoded grayscale frame in the later samples. The camera accepted lever
OFF and the VM was closed by the monitor after the observation window.
Six card media hashes, the two original sources, and both FAT32 tables
passed the offline audit. Evidence is under
`s80-native-gallery-aip-monitor/` and
`movie-overlay-merge/gallery-audioip-channel1-integrated/` in recovery.

### 4.4 AF-lock system sound and Audio Signals (S81)

The stock test used the `8928368` emulator build, P and stock AF-S
(`0x010700AF = 02`), with the existing contrast-peak AF fixture. A
held half press acquired focus with Audio Signals On and Off. The
screenshots show the green confirmation dot and AF frames. The
setting was checked through `0x01070026` (On `01 00 00 00`, Off
`03 00 00 00`). The Off test was repeated after a cold boot and
after changing the synthetic target so the lens reacquired focus.

Both values reached the av-cam PIN request at `0x43566938` for
FOCUSLOCK (ID 4). With Off, the request reached the parser at
`0x43566DFC` and stopped before the PIN playback functions. When
On was restored through the stock picker, the native trace reached
`0x439B43A6` and `0x439B4274`, and the sample-dispatch and
volume-apply functions at `0x439B40F8` and `0x43567394` ran for
ID 4. The receiver alone does not show whether the sound was
allowed to play. Each stock channel-2 WAV contained a header with
zero PCM frames after shutdown. Sampled channel-2 MMIO stayed zero
during both conditions.

The guarded `format-async-release` CFW reproduced this native contrast
after a clean launch and re-sync. With On, both half presses reached
the playback and volume probes. The Audio Signals picker saved Off
as `03 00 00 00` while AF-S stayed selected. With the synthetic
target moved from `0x4B00` to `0x4400`, the autofocus frames went
green and the two half presses again reached the PIN handler and its
parser. Neither reached sample dispatch, volume apply, or the PIN
playback state machine after the change. This verifies the setting
through the native playback-dispatch boundary. The closed CFW WAV
also contained zero PCM frames. Acoustic output remains unverified.
The base NAND SHA-256 matched at guard-up, suspend and after quit.

Logs, captured WAVs and paired screen evidence are in recovery
`goal-s81-audio-signals/`.

---------------------------------------------------------------------------------------------------
### 4.5 Guarded native MP4 volume and PCM

The paired S80 replay used the same six-second synthetic H.264/AAC
`MAH06488.MP4` (`b9f0d4fe…`) as the channel-1 positive control.
QEMU `225ab747…` ran with `movie-play=on`, the color path and
the 48 kHz stereo channel-1 WAV backend. The guarded side used
the ARM release from `1f82aeb` (UI `75a5900c…`, resync
`8f72be8f…`), launcher `a2e6b4a` and typed guard `0bf0f92`.
The stock side opened the native MP4 folder. The guarded side
selected the same file in the CFW gallery and entered the
native player through the normal playback hand-off.

Both players showed advancing decoded color video and time
and reached the natural end. From the paused native clip view,
Down opened Volume Settings. Two Right presses and Confirm
set the displayed volume from 0 to 2. The opening, adjusted
and returned screens matched byte for byte. The full Backup
comparison found only `0x0107004A 01 → 03`, without exclusions.

Both sides played the same clip before and after the change.
A source-aligned four-second PCM interval beginning at source
frame 4,096 matched byte for byte in all four measurements.
It contained 192,000 stereo frames at 48 kHz, with RMS
2,044.19357, peak 3,001 and SHA-256 `ce26ce2a…`. Each
sample differed by at most one S16 unit from the independent
FFmpeg AAC reference. The complete WAVs contain 598,976 and
600,576 frames, so the comparison uses the aligned interval. The channel-1 tap copies guest DMA samples
directly to the WAV backend. These measurements establish that
the volume change leaves the PCM at that tap identical. The
physical post-DMA speaker gain remains open.

Both sessions reached lever suspend. The guarded NAND hash
matched at guard-up, suspend and quit. The stock and guarded
FAT32 copies matched, and all six media files, including the MP4
and its thumbnail, matched the staged inputs. The clean guarded
overlay retained the Volume Settings byte `03`. Evidence is
under `gallery-focus-integration/part2c-s80-volume/` in emulator recovery.

### 4.6 AF-lock sample reaches a dedicated AudioIp window

Stock firmware on QEMU `8928368` (binary SHA-256 `d5c3b1c30a85e09e…`)
ran two held half presses with the contrast-peak fixture. Physical keys
selected AF-S (`010700AF = 02`) and Audio Signals read On
(`01070026 = 01 00 00 00`). The native green frames and confirmation
dot appeared. A passive instruction probe correlated PIN request ID 4 and
its AudioIp command path with 32-bit stores to the AudioIp MMIO window.
Boot-time AudioIp stores provided a positive control for the memory probe.

| Order | AudioIp offset | Value observed on the first lock |
|---|---:|---:|
| Volume apply | `+0x3904` | `0x00104010` |
| PIN configuration | `+0x1c30` | `0x000000f1` |
| Sample window | `+0x1c00`, `+0x1c04` | `0x8fe55800`, `0x00007300` |
| Sample bounds | `+0x1c0c`, `+0x1c18` | `0x8fe55800`, `0x8fe56680` |
| PIN request | `+0x1c2c`, `+0x1c60` | `0x00000001`, `0x00000001` |
| Follow-up | `+0x1c60` | `0x00010001` |

The second lock programmed the same sample bounds and wrote
`0x00010001` on the initial `+0x1c60` store because bit 16 was already
set. The 3,712 bytes at physical `0x8fe55800` up to the exclusive end
matched the installed FocusLock sound asset byte for byte (SHA-256
`691ead99b542…`). No writes to the channel-1 or channel-2 ring windows
were observed during this boot and focus trial. The existing channel-2 tap
reported zero PCM frames, consistent with the separate PIN transfer. The
stock run reached native lever suspension. The six original media
payloads and both FAT32 mirrors matched.

The PIN sample format and rate still need confirmation before the
emulator can produce this sound. The generic AudioIp register file
currently retains the PIN writes. Neither existing PCM backend consumes
the PIN window. Evidence and the passive probe are under
`state/recovery/goal-s81-actual-aip-writes/`.

### 4.7 Firmware dispatch of AF-lock and electronic shutter PIN sounds

A stock P/AF-S replay with Audio Signals On correlated an ordinary
half press with a PIN request for `FOCUSLOCK` (ID 4). In the
native trace, the dispatcher at `0x439b40f8` called the volume
setup for ID 4 and submitted AudioIp operation `0x127`. The
operation buffer has the opcode at `+0` and the incoming
dispatcher word at `+8`, measured as 3 in this run. Volume setup
uses operation `0x112`. Its first argument byte was also 3.
The AudioIp command method is slot `+0x20` of vtable
`0x43e8df48`. Its Thumb entry `0x43ab176e` dispatches the two
operations to `0x43ab0fe2` and `0x43ab0b22`, respectively.
The volume route converges on the three-bit field at
`0xf3423904[14:12]`.

The `0x127` handler calls `0x438ba3d0`. This arms a deferred
AudioIp callback while the PIN service is idle. The callback
at `0x438ba440` reaches `0x438ba1b8` in its playing phase.
Its second argument contained four words at `+8`, `+0x0c`,
`+0x10` and `+0x14`. The native replay followed these words
into writes of `0x8fe55800`, `0x7300`, `0x8fe55800` and
`0x8fe56680` at `0xf3421c00`, `0xf3421c04`, `0xf3421c0c`
and `0xf3421c18`. The same callback path selected `0xf1` at
`0xf3421c30` and set bit 0 at `0xf3421c2c` then
`0xf3421c60`. This hardware handoff uses a dedicated register
window alongside the channel-1 and channel-2 PCM rings.

The descriptor span is 3,712 bytes. A read-only physical
memory snapshot of that span matched the archived
`Dslr_Emnt_FocusLock.bin` byte for byte (SHA-256
`691ead99b542…`). This ties the asset named by the native
beep table to the actual hardware trigger. The converter's
PCM output remains unverified.
The independent stock trace and checks are in
`goal-s81-native-pin-chain/` in local recovery. The same trace
recorded electronic shutter request 3 with bounds
`0x8fe4e500..0x8fe4ee40` (2,368 bytes) and a descriptor word of
`0x7300`, exactly the value used for the 3,712-byte AF-lock sound.

### 4.7.1 Resource backing extent and sample bounds

An independent stock replay traced registration at `0x43567190`,
the resource query at `0x439B2AB8` and the returned pair stored at
`0x43567160`. Each table row keeps the file size separately from
the pair of native backing address and extent.

| Sound | Resource | Sample bytes | Backing address | Backing extent |
|---|---:|---:|---:|---:|
| KA | `0x433` | 640 | `0x8FE3FF00` | `0x7300` |
| SHA | `0x434` | 1,728 | `0x8FE47200` | `0x7300` |
| KASHA | `0x435` | 2,368 | `0x8FE4E500` | `0x7300` |
| FocusLock | `0x438` | 3,712 | `0x8FE55800` | `0x7300` |
| REC start | `0x436` | 3,456 | `0x8C804000` | `0xC800` |
| REC stop | `0x437` | 9,280 | `0x8C810800` | `0xC800` |

The stride between consecutive addresses in each bank matches
the corresponding extent. During dispatch, `0x4356650C` calls
`0x439B44FC` to retrieve the sampled row. It combines the backing
address with the sample offset to obtain the start and adds the
file size to obtain the exclusive end. The outer AudioIp command
`0x10E` carries inner command `0x100` to `0x43AB111A`, which
copies the descriptor into the active context through `0x438BA71C`.
Physical AF-S and full shutter inputs reproduced the chain through
the `0x438BA1B8` hardware call for both FocusLock and KASHA.

The four words are backed by the resource's start, extent, start,
and exclusive end. In the observed single-span assets the two start
words match. Field `+0x1c04` receives the backing extent and sample
bytes equal `+0x1c18 - +0x1c0c`. The native ADF diagnostic at
`0x4356ADCC` calls the fields `buffAdr`, `buffSize`, `StartAdr`
and `StopAdr`. Probe scripts and logs are in
`state/recovery/firmware-re-pin-descriptor/`.

### 4.7.2 Hardware command, status and alternate selector

The trigger at `0x438BA89C` calls `0x43AB31B0` to read state
`+0x1c1c[1:0]` and status `+0x1c34[2:0]`. A nonzero status
returns 2 before a descriptor or selector write. With status
clear, the ordinary `0xf1` branch writes the four descriptor
words, followed by separate read-modify-write operations for
`+0x1c2c[0]` and `+0x1c60[0]`. This branch is selected if state
differs from 1 or the retry argument equals 2. Stock AF lock and
KASHA used this branch.

With state 1 and another argument, the firmware instead selects
`0xff`. It zeros the first two descriptor words, writes the
retained start and end, sets the same arm and enable bits and
pulses and reads back `+0x3908[0]`. This alternate branch is
statically resolved. Its hardware effect remains open. During the
ordinary callback, `0x438BA4EE` calls through `0x43AB31C4` to set
`+0x1c60[16]`, read `+0x1c14` and poll both status fields. This
accounts for the bit already being set at the next playback start.

The deferred PIN command uses its own AudioIp state and
registers. Software mode transitions use `+0x3904[0]`,
volume uses `+0x3904[14:12]`, and `+0x3908[0]) belongs to the
alternate trigger. The AVIO `SetSpMute` diagnostic at
`0x43593860` sends operation `0x10` to `0x43591818`, whose
dispatch case returns `0x1000`. Physical speaker amplifier
ownership and sample clock remain unresolved.
Local callsite analysis is in `state/recovery/goal-s81-pin-ownership/`.

### 4.7.3 Clock setup inherited by native PIN requests

Pinned stock boot traced AudioIp initialization at `0x438B251C`.
The call at `0x438B25C8` selects `PblSgSyncSel(19, {1, 2})`
and writes `0x21` to `0xF340214C`. At `0x438B25F8`,
`PblClkCtl(20)` combines `0x000C0004` with `0x00300010`
and writes `0x003C0014` to `0xF3400148`. The index-20 path
calls through `0x43AB3998` to the once-per-boot initializer
`0x438BCF08` for clock banks `0xF2A21000/0xF2A22000`.
The same helper ran earlier in global clock bring-up.

AudioIp's path wrote mask `1` to `0xF2A20024` and gate/reset
vectors `1, 4, 0x10, 0x100, 0x400` to `0xF3400340`
and `0xF3400140`. The HDMI driver's
`hdmi_core_audio_clock_set` uses mask `0x40000` at
`0xF2A20024`. The boot trace recorded both writes at their
separate call sites. The fixed AudioIp setup also wrote
`6` to `0xF3420C50` and values `0x00020001`,
`0x09000002` and `0xF30C000C` to `0xF3422408/2440/2444`.

Three physical AF-S lock submissions and one KASHA submission
were observed with Audio Signals On. The passive store probes
recorded no update to the selected clock banks, clock selects,
gate vectors or fixed serial configuration from 10 ms before
each descriptor callback to 250 ms afterward. Each ordinary
`0xF1` trigger cleared `0xF3423908` through `0x438BC326`
before writing its selector and descriptor. The pulse in the
`0xFF` branch follows a separate sequence.

The observed PIN starts inherit the boot clock settings. The
PLL reference, divider to the packed-sample reader and hardware
sample progress are still unknown. The QEMU clock model retains
configuration and models update/lock state. It supplies no PIN
sample cadence. Trace inputs and counts are under
`state/recovery/goal-s81-pin-clock/`.

The AVIO frequency enum and the codec-facing configuration have
separate reads. `AVIO GetOutputFreq` operation `0x35` reaches
`0x439BF07C` and returns the stored word at object offset `0x48`.
Its constructor store `0x4358FC24` initializes it to enum `2`
(48 kHz). `AVIO SetOutputFreq` operation `0x34` records the requested
enum. A changed request reaches the codec control queue when either
of the active output flags in mask `0x06` is set. The consumer at
`0x435968D4` maps enum 0, 1 and 2 to
codes 3, 0 and 2 respectively. `0x43597788` writes the code into
bits 3:2 of the codec shadow byte at `0x43E61C0F`.

A fresh stock replay observed the constructor write, the boot
codec shadow write (`18`, code `2`), and AudioIp's independent
clock setup. Before and after a physical AF-S FocusLock submission,
read-only probes returned enum `2`, shadow byte `18` and the same
AudioIp clock-select word `003C0014`. The PIN arm wrote the standard
3,712-byte sample span. The trace recorded no further AVIO frequency
update or codec rate store. These checkpoints identify an AVIO output
configuration. The clock of the packed-sample reader remains unmeasured.
Trace and memory reads are under `state/recovery/firmware-re-audio-rate/`.

### 4.7.4 Vertical ticks in PIN arbitration and completion

AudioIp operation `0x127` passes a delay in system vertical ticks.
The handler at `0x438BA3D0` stores the argument at object `+0x68`
and the current vertical count at `+0x6C`. `0x43655B54` obtains
the count from the IRQ 98 snapshot at `0x43D55EF8`, whose first
word comes from `0xF3402098`. At `0x438BA37A` the deferred handler
compares `(current - saved) & 0x00FFFFFF` with the delay. It sets
object `+0x10` to 2 when the threshold is reached. Every fully
observed arming sequence in the stock replay used threshold 3 and
reached that state three vertical increments after the snapshot.
A subsequent request can refresh the arming snapshot before that
comparison succeeds.

A separate counter controls the software completion callback after
the descriptor reaches AudioIp. The first callback after submission
observed zero state and flags and advanced into the tail phase.
At `0x438BA52E` the driver compared its tail counter with the
descriptor halfword at `+0x18`. In stock FocusLock and KASHA
submissions the threshold was 6. The comparison ran once per
vertical increment, starting at zero on the second increment after
submission. Every uninterrupted submission returned zero through
`0x439B4204` on the eighth increment. The FocusLock span was 3,712
bytes and the KASHA span was 2,368 bytes.

One replacement KASHA descriptor arrived while the preceding one
was active. The writer at `0x438BA71C` called the preceding
descriptor's completion with `0x1003` at `0x438BA74A` before
copying the replacement. This callback occurred one vertical
increment after the preceding submission. The replacement then
completed on its normal eighth increment.

These counts describe firmware scheduling in stock QEMU. The
AudioIp snapshot at `0xF3421C14` read as zero during the observed
polls. The hardware sample rate remains unmeasured.
The read-only trace and parser are in
`state/recovery/goal-s81-pin-cadence/`.

### 4.7.5 SystemSound output profile and AudioIp gates

AVIO handles the output profile and AudioIp owns the packed PIN
transfer. Their native vtables resolve to `6Hibiki` at
`0x43E7B5A0` and `8AbbSysnd` at `0x43E8E048`. The AudioIp
command dispatcher at `0x43E8DF48` has type `3Abb`. The external
ABB serial sender has its own entry at `0x438B86B0`.

The ADF prepares AVIO operation 2 at `0x435666AA` with output
mask `0x08`, named SystemSound in the native output diagnostic.
`0x4359031C` selects that profile on the Hibiki instance.
`0x43566444` restores the output mask saved before the request.
The stock replay observed `SetOutput(0x08)`, a PIN submission
with selector `0xF1`, and a successful completion at `0x439B4204`
followed by `SetOutput(0)`. An attached replay captured three
eight-byte Hibiki profile records queued at `0x4359073E` during
selection and three more during restoration. Background Hibiki
SIO submissions were present before, during and after playback.
Their sampled headers matched across the interval. The trace
identifies the software profile queue and leaves its physical
codec transaction unresolved.

The native `ssysmute` and `gsysmute` command table at `0x43ED0F78`
and `0x43ED0F90` identifies `0xF3423908[0]` as the AudioIp
system-sound mute bit. The setter at `0x438B4068` reaches
`0x438BC314`, and the getter at `0x438B4040` reaches `0x438BC33C`.
The ordinary PIN start clears the same field at `0x438BC326`.
System-sound power save has a separate gate. ADF operation
`0x125` maps argument 1 to `0xF3423C0C[0] = 0` and argument 0
to `1` through `0x43AB31A2`. A stock initialization trace
confirmed argument 0 and the resulting store of 1.

Physical AF-S half presses produced the same FocusLock route
once with HDMI disconnected and three times with it connected.
HMP verified HPD and RSEN, transmitter enable and 1920 × 1080
line output for the connected runs. A read-only snapshot of the
submitted 3,712-byte span matched the FocusLock asset byte for
byte. The sampled ordinary PCM ring starts, external ABB sender
and HDMI audio pin methods remained idle over the requests. The
power lever reached native suspension before the VM exited. The
electrical speaker route and native PIN sample rate remain open.
Logs and the sample comparison are in
`state/recovery/goal-s81-pin-sink/`.

### 4.8 Packed sample fields from independent SHA encodes

Across the 24 installed assets (14 distinct byte strings), the first
byte of each 32-byte record takes values `0–8` and `16–24`. Other byte
positions each take 201–219 distinct values. The first 640 bytes of
the KASHA resource match the entire KA resource, including its six
zero-payload tail records. KASHA's remaining 1,728 bytes differ from
standalone SHA in 1,659 positions.

The separately stored SHA passages provide a comparison across
different encodes of the same signal. With the first byte of each
record removed, the best alignment places the standalone sequence
ten payload bytes later in the KASHA suffix. This offset won in
eight independent 200-byte windows. Treating each payload byte as a
signed residual and multiplying it by `2 ** (control & 0x0f)` gave
correlation 0.9949998. The best tested unscaled unsigned-byte and
signed-nibble interpretations gave 0.9633721 and 0.7345304.

Adding the previous reconstructed value times `15/16` when
`control & 0x10` is set raised correlation to 0.9999931 across
1,664 aligned values and reduced the RMS difference from 258.388
to 24.601 in the scaled domain. Resetting predictor history at
each record raised RMS to 3310.577. Resetting only on mode
transitions gave 240.981. A blind coefficient fit on the whole
pair and on two disjoint 800-value windows selected values between
`3841/4096` and `3843/4096`. All three fits round to `60/64` at
six-bit precision.

The resource evidence supports one control byte followed by 31
signed 8-bit residuals, a low-nibble binary scale, and a conditional
first-order predictor with continuous history. The reconstruction
predicts 3,596 values for FocusLock, 620 for KA, 1,674 for SHA and
2,294 for KASHA. The paired assets do not resolve integer rounding,
saturation, reset state between jobs, channel layout or sample rate.
Local resource analysis and comparisons are in
`state/recovery/firmware-native-sound-format/`.
From the repository root,
`python3 packages/emulator/tools/inspect-system-sound.py /path/to/avsystemsound`
checks the 32-byte records and reproduces the SHA alignment and
correlation as JSON. The diagnostic reads extracted resources and
reports numerical comparisons without generating audio.

### 4.9 Stock self-timer requests share the PIN output

Stock P-mode replays selected 10-second and 2-second drive modes
through physical keys. Backup read drive and delay pairs `07/01`
and `08/01`, respectively, with Audio Signals On in both. The 10-second
timer issued 13 APP requests and the 2-second timer issued six.
Every APP request reached `0x43566AB4`, had native slot 7 at
packet offset `+0x12`, and reached the PIN dispatcher.

The deferred path wrote the tuple
`{0x8c81d000, 0xc800, 0x8c81d000, 0x8c81dac0}` at AudioIp
offsets `+0x1c00/+0x1c04/+0x1c0c/+0x1c18`. A read-only copy of the
2,752-byte span matched both stock timer assets byte for byte.
`Dslr_Emnt_SelfTimer_RemoteRelease.bin` and
`Dslr_Emnt_SelfTimer_2sec.bin` have distinct names and logical IDs
`0x0D` and `0x2C` in `beeplist.txt` and identical file contents.
The slot alone does not identify the logical ID. The
channel-1 and channel-2 ring start probes remained idle in both runs.

All six 2-second requests returned zero through the AudioIp
completion callback at `0x439B4204`, 64.5–69.1 host milliseconds
after the first descriptor store. The deferred handler uses status
polls. This QEMU register file supplies no PIN sample consumer or
completion IRQ. These observations measure software completion
timing. Both scenarios reached one native CA capture-start and then
a separate KASHA PIN request. The shell did not reconnect for the
2-second test's final file query.
Logs and checks are in `state/recovery/fw-re-selftimer-audio/`.

### 4.10 Android system-sound API boundary

The stock Android media client takes URLs with the optional
`SCALAR_A://` prefix and dispatches names starting with `BEEP_ID_`
to `SystemSoundPlayer` in `libdiadem_mediaplayer.so`. Its start method
at `+0x4AFC` sends one string parameter with ID 0 in SDCom request
`0x0060`. ScalarDaemon chooses `CommandProcessorBeepPlayStart` at
`libScalarDaemon.so+0x109B00`, looks up the string in `gBeepMap`,
issues the native beep request, then completes the SDCom job.

The Android client notifies the listener immediately after a
successful send. Its duration, current-position and audio-sink
methods take unsupported branches. The library therefore supplies
command timing and a logical sound name. It supplies neither frame
counts nor a timed PCM stream for use as a PIN playback reference.

A stock QEMU replay opened the offline Application List through
physical menu keys and exercised the same SDCom request with a
temporary client in the guest's `/android` tmpfs. The single type-3
parameter contained the stock string `BEEP_ID_FORCUSLOCK`.
The reply ID matched `0x0060` with status zero. Passive
instrumentation followed the factory, string lookup and event
issuer. The issuer received mapped ID 5 and the native APP packet
used slot 4 at offset `+0x12`. The AVBBC dispatcher submitted
the same FocusLock PIN span as the physical AF-S test
(`0x8fe55800..0x8fe56680`, extent `0x7300`).

A read-only snapshot matched the native 3,712-byte FocusLock
resource byte for byte. The software completion returned zero
60.4 host milliseconds after the hardware programming function
was entered. This gives a named software fixture for the
same packed resource. The measured interval is callback
latency and still supplies no hardware sample cadence.
The replay and digest are under
`state/recovery/firmware-re-android-sound/`.
The disposable SD image changed during the app-mode session.
The original image retained its checksum. The emulated lever
reached native suspension before the VM and clones were removed.

---------------------------------------------------------------------------------------------------
## 5. Open questions
1. Which additional playback profiles select ch1 or ch2? The stock MP4 route
   exercises ch1 and the capture model uses ch0 with a compatible ch1 mirror.
2. PCM format and rate in the rings; meaning of 0xF3422440/0x2444 and +0x0C50.
3. Speaker amplifier enable / mute GPIO: AVIO `SetSpMute` goes through a vtable that is not resolved. Board
   tables (SSITEM) are the next place to look.
4. Hardware rounding and saturation of the packed system-sound records, and
   electrical confirmation of the 12 kHz rate inferred in §7.4 (§4.8, §7).
5. Owner of the SIO channel 1 traffic seen in the emulator (not audio, but undocumented).
6. Whether any UI flow other than AF lock, self-timer, caution or recording issues a beep on the a5000. The
   menu and highlight beeps are compiled out (`playDirectionBeep` empty).
7. The LPS SA program: when it is opened, and what its mailbox protocol is. It must be HLE'd before movie
   audio can work.

## 6. Reproduction notes
* Probes (a5ktrace):
  * av-cam: `435619B8` (AUDIOIP INIT COMP), `43565ED8` (SYSND PS ON), `43566F98` (SET TABLE), `43567310`
    (SET_VOLUME), `43566AB4` / `43566938` (REQ BIZ / PIN), `438B86B0` (ABB SIO send), `438B3984`
    (periodic).
  * libObj, with `libobj=1` and a never-matching `pc=sys_ioctl,r0=0xdeadbeef` to trigger base discovery
    (base was 0x05909000): `+0x2462B0` ObjSystemSound_Create, `+0x345164` beepPlay, `+0x38656C`
    ModelExecute, `+0x37C3D4` playDirectionBeep, `+0x25B634` / `+0x25BC08` BeepPlay exec commands.
* The `0xF3421014` reader was found with a scratch QEMU plugin that registers memory callbacks and filters by
  vaddr (av-cam maps I/O VA = PA). gdb hardware watchpoints did not work reliably on this SMP machine.

---------------------------------------------------------------------------------------------------
## 7. System-sound packed encoding and PCM conversion

Method: IDA 9.4 on a private copy of the av-cam audio IDB, the boot register
log (`packages/emulator/docs/runtime/io_after_boot.txt`), and an offline
decode of the 24 installed resources with
`packages/tools/scripts/decode_system_sound.py`. No QEMU instance was started.
The emulator has no PIN consumer, so a new capture could only return packed
bytes (see §7.5). Status labels: **V** = verified, **H** = hypothesis.

### 7.1 Where the samples live

| Item | Finding | St |
|---|---|---|
| Storage | `/usr/share/avsystemsound/*.bin` (nflasha15 `share/`), named by `beeplist.txt` (ID, APP/PIN, file). There are 24 files with 14 distinct byte strings. A file has no header and no internal table. The per-sound table is `beeplist.txt` plus the ADF SET TABLE rows (backing address, extent and file size, §4.7.1). | V |
| Runtime copy | PIN sounds sit in the `0x8FE3FF00` bank (extent `0x7300`) and APP sounds in the `0x8C80xxxx` bank (extent `0xC800`). AudioIp reads them in place: the descriptor carries `StartAdr`/`StopAdr` (§4.7.1), and the CPU never reads the residuals on the dispatch path (`0x438BA1B8` only stores four addresses at `0x43DF94D0..DC`, then `0x438BA89C` programs `+0x1C00..+0x1C18`). | V |
| Native span identity | The spans captured in QEMU hash to the asset files: FocusLock `691ead99…` in four stock runs (§4.6, §4.7, §4.7.5, §4.10) and SelfTimer `21782907…` (§4.9). The KASHA span matches only by bounds (2,368 bytes). | V |

### 7.2 Packed record format

| Field | Layout | St |
|---|---|---|
| Record | 32 bytes, no file header; samples = 31 × records | V |
| Byte 0 | control: bits 3:0 = shift `s` (0–8 observed), bit 4 = predictor flag `p`, bits 7:5 = 0 | V (structure) |
| Bytes 1–31 | signed 8-bit residuals `r` | V |
| Reconstruction | `y = (r << s) + (p ? (y_prev * 60 + 32) >> 6 : 0)`. Predictor history carries across records and is not reset. | V (coefficient), H (rounding) |
| Channels | one mono stream | V (by test below) |
| Range | every asset stays within −30,720..30,720 (`120 << 8`), so S16 saturation is never exercised | V |

Evidence (from `--validate`):
* **Shift semantics.** Across the 14 distinct assets, 1,114 of 1,179 records
  with `s > 0` (94.5 %) have a peak residual of 64 or more, and so do all 37
  records with `s = 8`. A smaller shift would not fit those residuals. The
  encoder therefore chose the smallest shift that fits, which matches a
  residual scale of `2^s`.
* **Predictor.** The integer decoder was run on the two independent SHA
  encodes (standalone SHA and the KASHA suffix, offset of 10 samples). With
  60/64 they agree with correlation 0.9999931 and RMS 24.6–24.8 for every
  rounding tested (round-half-up `+32 >> 6`, floor, truncate). The 56/64,
  58/64, 62/64 and 64/64 coefficients give RMS 56.4, 49.0, 177.6–178.8 and
  443.9. The pair cannot separate the rounding variants, because they differ
  by at most one LSB per step.
* **Mono, not interleaved.** Running separate predictors on even and odd
  samples lowers the SHA-pair correlation to 0.9971859 and raises RMS to 404.5.
* The two-filter header (shift nibble plus a filter nibble whose filter 1 is
  60/64) resembles an 8-bit-residual, 31-sample variant of Sony's PlayStation
  SPU ADPCM. This is an analogy only (H). The PSX rounding `+32 >> 6` is the
  decoder default.

### 7.3 Converter chain inside AudioIp (static)

The decode runs in hardware, and no CPU decoder was found on the PIN path. The
AbbSysnd object (`8AbbSysnd`, init `0x43AB2E2A` called from AudioIp HW init
`0x438B251C` at `0x438B2644`) programs the stages after the packed reader:

1. **Interpolation FIR, `+0x3800..+0x383C` (V static).** `0x438BA7C0` asks
   `0x43AB2F70(mode)` for 16 words and writes them through `0x43AB30D8` into
   16 × 14-bit fields. Read as a symmetric 31-tap filter centred on word 15
   (`0x1FFF` = unity in Q13):
   * **Mode 0** (`0x3F85, 0x39F2, 0x3E99, 0x3FF9, 0x022E, 0x037F, 0x02D2,
     0x3FFF, 0x3C2E, 0x3992, 0x3A74, 0, 0x0979, 0x143F, 0x1CC3, 0x1FFF`).
     The taps at distances 4, 8 and 12 are 0, −1 and −7, the zero crossings
     of a **×4 (quarter-band) interpolator**. The response stays within
     +1.2 dB up to 0.11 × the output rate. It is −5.3 dB at 0.125 and at most
     −21.9 dB above 0.15. One coefficient (word 1, −1,550 at distance 14)
     leaves one polyphase branch at a sum of 5,764 against about 8,190 for
     the others. That coefficient's role is unresolved (H).
   * **Mode 1.** Words 2–15 are zero at every even distance, a **×2
     half-band interpolator**: ±0.2 dB up to 0.2, −6.1 dB at 0.25 and at
     most −33 dB above 0.3. Word 0 (`0xCF58`, `0x0F58` after the mask) does
     not fit as a tap.
   * **Boot selects mode 0 (V).** The boot log writes the mode-0 words and
     `0xC8E9` to `+0x3400`. That value is the mode-0 control struct
     `0x438BA78C`, packed by `0x438BC600`. The boot log also shows
     `+0x3904 = 0x00100010` with bit 24 (mode) clear. `0x43AB3078` writes
     `+0x3904` bits 0, 4, 20, 24 and 14:12 and `+0x3900` bits 0 and 8.
2. **Volume, `+0x3904[14:12]` (V).** AudioIp operation `0x112` → `0x43AB2D24`
   rejects levels above 7 → `0x43AB3008` writes field `7 − level` through
   `0x438BC2C8`. The ADF keeps ten `{level, kind}` rows. `0x435672C0` stores
   either one kind or all rows (kind 0), and `0x43567394` sends the row for the
   requested kind. The observed level 3 gives field 4, which matches the
   recorded `0x00104010` (§4.6). The ADF debug `SetVol` defaults to level 4.
   The Audio Signals Backup `0x01070026` acts as a gate before dispatch
   (§4.4). It does not set a level. AbbSysnd also reads engine backup keys
   `0x690222`, `0x690223` and `0x690226` at init (`0x438BA2A4` → `0x43ED130C`,
   `0x43ED1310`, `0x43DF94E4`), and their consumers are untraced. The dB
   size of one step and the polarity of the field (whether 0 is loudest)
   are unknown (H).
3. **Mute and power.** `+0x3908[0]` is the system-sound mute and
   `+0x3C0C[0]` the power save (§4.7.5). Mixing into the output follows the
   AVIO SystemSound profile `0x08`. AVIO reports a `sysndSuperimposed`
   capability (`0x43592A24`), but where the hardware mixes is still open.

### 7.4 Sample rate of the packed stream

**12 kHz (H, two independent supports):**
* The mode-0 ×4 interpolator feeds an output configured for 48 kHz
  (AVIO enum 2 and codec code 2, §4.7.3). The 48 kHz output rate itself
  has not been measured.
* The tonal assets sit on equal-temperament pitches only for rates of
  12 kHz × 2^k. Rec_Start peaks at 0.03667 cycles/sample, which at 12 kHz
  is 440.0 Hz (A4, 0 cents). SelfTimer peaks at 0.04894, or 587.3 Hz
  (D5, 0 cents), and Caution at 0.0183, or 219.5–219.7 Hz (A3, −2 to −4
  cents). A 16/32 kHz rate misses by 2–6 cents for every sound, and
  44.1 kHz by about 47–49 cents. Pitch alone cannot distinguish 12, 24 and
  48 kHz, because those rates differ by whole octaves. The ×4 mode settles
  the choice as 12 kHz.

Durations at 12 kHz: KA 51.7 ms, SHA 139.5 ms, KASHA 191.2 ms, FocusLock
299.7 ms (two pips of about 75 ms at 2,022 Hz), SelfTimer 222.2 ms, Rec start
279.0 ms, Rec stop 749.2 ms and Caution 697.5 ms. The rate is not verified
electrically.

### 7.5 Comparison with the QEMU-captured spans

The decoder is a pure function of the bytes, so byte-identical spans decode
to identical PCM. The decoded S16LE SHA-256 prefixes are:
FocusLock `4e40ed01d4b04097` (3,596 samples), SelfTimer `2d496e6070b9f6fd`
(2,666) and KASHA `24469c6b61806f69` (2,294). The KASHA span was matched by
size only. The original span copies were removed during earlier cleanups,
and their hashes are recorded in the §4.x evidence directories. No new QEMU
run was made. The AudioIp register file only retains the PIN writes, so a
capture would repeat the packed-byte check. It cannot provide an independent
converter output. A sample-exact check of the decoder and FIR needs a tap of
the hardware output.

### 7.6 Status and next steps

| Question | Status |
|---|---|
| Location, record framing, shift, predictor 60/64, mono | V |
| Integer rounding (`+32 >> 6` vs floor/truncate), saturation | H (undecidable from the assets) |
| Reader → ×4 FIR (mode 0 at boot) → 3-bit volume → mute | V static for register programming; signal order H |
| 12 kHz input rate | H (strong) |
| Volume step size, the `0x690222/223/226` consumers, the `0xF1`/`0xFF` selector, the role of FIR word 1 | open |

Next step for emulation: when `+0x1C60[0]` arms, decode `[+0x1C0C, +0x1C18)`
with this format, apply the ×4 mode-0 FIR, and feed a 48 kHz sink. Treat
the volume field as an attenuation step whose size remains unknown.

Reproduction (assets stay private; WAV output must go to a private path):
`python3 -I packages/tools/scripts/decode_system_sound.py --validate <avsystemsound>`
and `… --wav-dir <private dir> <avsystemsound>/*.bin`. IDA query outputs,
FIR and tone analyses, PCM hashes and 12 kHz WAVs are under
`state/recovery/firmware-re-sysnd-pcm/` in emulator recovery.
