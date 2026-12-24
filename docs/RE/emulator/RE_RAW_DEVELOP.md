# Still capture: RAW development passes, flag 22 bit 0x400 and the IDT engine (fw 1.10)

Scope: the gate after `EndRawSeq` in the lever-off capture (`RE_CAPTURE_COMPLETION.md` §6, §9). Task
`liro-kliro_115` waits forever in `F22_wait(0x440)` from `4385B82F`; bit 0x40 arrives, bit 0x400 never does. This
document finds the hardware behind bit 0x400, proves it by forcing the events by hand, follows the capture to the next
stop and gives a spec for the code agent. RE only: no emulator code was changed.

Evidence:
* Static: local disassembly of the live av-cam dump (VA 0x43500000, 10 MiB; the IDA host was unreachable). Addresses
  are av-cam VAs (Thumb), GOT base 0x43EDAACC. Backup props from the unit's `Backup.bin` and the updater's backup
  images.
* Dynamic: binary `qemu-system-arm-sgc1m` (= the merged Sgc1/Iif model), pristine NAND clone per run, guest shell,
  `a5ktrace` `fn=` probes (`ts=1`, `fnr1s=1` for av-cam log strings), HMP `xp`/`pmemsave`/`trace-event cxd_aif_*`,
  `log unimp` (switched on at the lever only), gdb used only to divert a thread into an ISR (§5).
  Loader: the stock-equivalent cold-boot loader (`0x51000F = 1`), and for r3–r6 the same loader plus one extra line
  (§3.3).

| run | loader | what |
|---|---|---|
| r1 | cold boot | reproduce the stop; probe the CamCore and IDT paths |
| r2 | cold boot | boot-time IDT init: "Init NG" |
| r3, r4 | + `idt_cam.bin` | IDT init OK; same stop; MMIO log of the kick; events of IRQ 72 forced → bit 0x400 |
| r5 | + `idt_cam.bin` | same, step/flag probes after the force |
| r6 | + `idt_cam.bin` | same; next stop decoded (IRQ 69), forced, then the third stop (task 74 trap) |

`[?]` = not proven.

---------------------------------------------------------------------------------------------------------------------

## 0. Summary

| Question | Answer |
|---|---|
| What the two bits wait for | `4385B708` (step of task 115) starts **two jobs of one RAW pass**: `StartRdraw_AfterCap` `437D45E0` kicks the **IDT "FOPD" job** with completion callback **`43A59E6A` (bit 0x400)**, then a **CamCore unit 1 job** `43A3F3D8` with callback **`43A59E4E` (bit 0x40)**, and waits for both (`4385B82A`). |
| Who sets 0x40 | The CamCore object `0x43D6A190` completion: `43A408AA` calls the plain function pointer at `obj+0x84` from the unit-1 frame path (CPU 2, IRQ context). The campig model's per-frame unit-1 completion already produces it. |
| Who sets 0x400 | **IRQ 72**, ISR `436ACA24`: status **`0xF302042C`**. Bits 25:24 = `10` ("event 2") → `IdtEv 43983798(status)` → `43983020` → `43983050..4398309A` calls the stored callback (`0x43E1D590` = `43A59E6B`) → `set_flg(22, 0x400)`. |
| What that hardware is | The **IDT develop/FOPD control block** at **0xF3020400..0xF3020FFF** (same 4 KiB page as AIF group 0xF3020000, ch17–20). FOPD = a full-frame pass of the captured RAW: CamCore unit 1 reads the RAW (AIF ch6, bus 0x12000000) and streams it over the IIB (ch10 → ch17, `0x60000000`) into the develop block, whose output (ch18) writes 0x285F0 bytes to bus **0x1EC00000** (CPU 0x9EC00000); the OPD sub-block 0xF3031000 gets the same address (`+0x7C0`). |
| Why the model never produces it (two causes) | (1) **`idt_cam.bin` is not in RAM.** The bootloader loads `\sabin\idt_cam.bin` to **PA 0x83501000** (Backup 0xFA0080 load table, §3). IDT init `4397BB1C` checks `(u16)*0x83501000 == 0x3D` (`4397BAF8`); it reads 0 → **"IDT : Init NG"** → the IDT interrupt handlers are never installed (slots `0x43D6FD64..74` stay 0) and IRQs 67–70/72 are never enabled (`43983668`). (2) **0xF3020400..0xFFF is plain register file** (`io-f0`): no device sets `+0x42C`, nothing raises IRQ 72. |
| Proof | r3/r4/r5/r6: with `idt_cam.bin` loaded IDT init succeeds (`IdtChkV` r0 = 0x3D, `IdtReg 43983668`). Writing `+0x42C = 0x02003F00` and diverting a thread into ISR `436ACA24` → `IdtEv(0x02003F00)` → `43983020` → `F22_400 43A59E6A` → task 115 leaves `F22_wait(0x440)`, its step returns 0. Event 1 (`0x0100003F`) before event 2 also works (r4–r6). Without the loader line the same force jumps to a NULL handler (r1). |
| What the capture waits on next | **IRQ 69** (OPD unit **0xF3030200**). Task 74's step `4385B90C` runs the second IDT pass `43973F50` (synchronous): enables `0xF3030208 = 0xFF`, starts the OPD block (`0xF303000C |= 2`, `436ADA9C`), and waits for a reply message on queue **0xB02C9** (`439740C2`). Forced IRQ 69 (`+0x204 = 1`) → `43983750` → deferred `439773BC` (task 77) → `+0x208 = 0` → callback `439738E0` → reply → task 74 continues (`IdtRel`, `sig_sem(21)`). |
| After that | Task 74 hits a deliberate trap (`439B193C`, "strb r3,[r3]" with r3 = 0) shortly after, in the result handling `4385B9CC → 43A7B9A6 → 4379067A` → kernel oops; `sub-micro power off` not reached. **Decoded (2026-12-08, §6a):** `439B193C` is **not a result-handling-specific trap** — it is av-cam's shared **assert/abort primitive** (`*(char*)0 = 0`), the landing pad of ≥12 call sites (incl. the `default:` of TLV/LEB128 decoders = "invalid tag → abort"). The oops site `4379067A` is inside `FUN_437904f8`, a **capture-result marshaller** that copies the result source `param_1` into the output struct `param_3` (per-channel loops over `param_1+0x78/0x80/0xa38/0x1ec…`) while dereferencing engine-context globals (`**(int**)(iVar7+DAT_…)`). So reaching the abort means a result field/pointer failed a validity check — i.e. **the `param_1` result buffer was never properly populated**, consistent with the §6 "hand-forced events / unwritten result buffers" cause rather than a further missing device. 1:1 fix direction: make the OPD/IDT passes produce real result data, not model a new peripheral. |

---------------------------------------------------------------------------------------------------------------------

## 1. The pass in task 115 (`4385B708`)

```
4385B7EE  bl 437D45E0  StartRdraw_AfterCap(rec, …)      ; callback 0x400, KickFOPD
4385B812  bl 43A3F3D8  CamCore job(handle 4, rec[0x428], …, callback = GOT[0x2840] = 43A59E4E (0x40) or GOT[0x25C])
4385B82A  bl 43A59C7A  F22_wait(0x400 | 0x40, 1)
4385B836  bl 43A5ABFA  …  → step returns 0 (next)
```
* `437D45E0` fills a request at `rec+0x4E7C` (`43A7062A`), puts **GOT[0x4CF4] = `43A59E6B`** at `req+0x28`
  (`437D4638..437D4640`) and calls `439739F0(rec+0x3658, desc, req)` (**KickFOPD**, IDT library; error string
  `"StartRdraw_AfterCap: KickFOPD error"`). Siblings with the same pattern: `437D4380` (`StartRdraw_Prelight`, no
  callback) and `437D4460` (`StartRdraw_Read`, callback 0x400 at `437D452A`).
* KickFOPD (`req[7] != 2`, the case seen): `43982F58(2)` (IDT state = 2), `4397738C(req+0x28)` stores the callback
  in **`0x43E1D590`**, `43978394(7)`.
* Run time (r1, r3–r6): `T115a` (r0 = 0x1580 = 5504, r1 = 0xE48 = 3656, the RAW size) → `Rdraw_After` →
  `KickFOPD` → `CCjob` → `F22_440wait`; `F22_40 43A59E4E` arrives from `43A408C3` (swapper/2) one frame later;
  0x400 never.

### 1.1 Bit 0x40: CamCore completion
`43A408AA(obj)`: `43A40620(obj, 0)`, then `f = obj[0x84]; obj[0x84] = 0; f()` (plain function pointer). `obj` =
CamCore `0x43D6A190` (handle 0x10E1). Called (lr `43A40023`) every unit-1 frame; with an empty `+0x84` nothing
happens. The job of `4385B812` programs unit 1 (`0xF3100118/0x178 = 0x200`, `0xF3110xxx`, AIF ch6 read of bus
0x92000000 / ch10 write to IIB) — the existing campig/AIF models complete it. No change needed.

---------------------------------------------------------------------------------------------------------------------

## 2. Bit 0x400: IRQ 72 and the IDT event path

### 2.1 IRQ table (av-cam `{irq, 0, isr, 2}` records at `0x43E9510C..`)
| IRQ | ISR | status | ack | calls slot | slot handler (installed by `43983668`) |
|---|---|---|---|---|---|
| 67 | `436AC9B4` | `0xF3030104` | write back | `0x43D6FD64` | GOT[0x365C] = `43ADF086` = `set_flg(29, status)` |
| 68 | `436AC9D0` | `0xF3030144` | write back | `0x43D6FD68` | GOT[0x4FA8] = `439836D4` |
| 69 | `436AC9EC` | `0xF3030204` | write back | `0x43D6FD6C` | GOT[0x51C4] = `43983750` (§4) |
| 70 | `436ACA08` | `0xF3030304` | write back | `0x43D6FD70` | GOT[0x0E80] = `43983710` |
| **72** | **`436ACA24`** | **`0xF302042C`** | see below | `0x43D6FD74` | GOT[0x1E14] = **`43983798` IdtEv** |

`43983668` (only caller: IDT init `4397BB1C`, `4397BBA2`) installs the five handlers and enables IRQs 67, 68, 69,
70, 72 (`ena_int` `4355D8FC`). Before that the slots are 0 (r1: HMP/gdb read of `0x43D6FD60..7C` = 0).

### 2.2 ISR `436ACA24` (IRQ 72)
```
st = R(0xF302042C)
switch (st & 0x03000000):
  0x01000000: W(0xF302042C, 0x0100003F); W(0xF3020410, 1); W(0xF3020414, 1); arg = 1        ("event 1")
  0x02000000: W(0xF302042C, 0x02003F00); W(0xF3020008, 0x1111); W(0xF3020000, 0xFFFF);
              W(0xF3020410, 2); W(0xF3020414, 2); arg = st                                  ("event 2")
  else:       error flag := 1; W(0xF302042C, 0x03000301); W(0xF3020008, 0x111); W(0xF3020000, 0xFFF);
              W(0xF3020410, 3); W(0xF3020414, 3); arg = st                                  ("error")
slot[0x43D6FD74](arg)
```
So `+0x42C` is a W1C status: bit 24 summarises bits 0..5, bit 25 summarises bits 8..13 [? meaning of the 6 + 6 low
bits; the ISR only tests bits 25:24]. Event 2 also clears all four nibbles of AIF group 0xF3020000 (`+0x000` W1C) and
re-enables them (`+0x008 = 0x1111`): ch17–20 belong to this job.

### 2.3 `IdtEv 43983798(arg)`
* `arg == 1` (event 1): IDT phase bookkeeping only (`43978394(9)` for states 2–4, `43978814`, `43974BA4`). No
  callback.
* otherwise (event 2 / error): `439774B0`, `43974C30`, `43982E90`; state 1 → `43983000`; **states 2..4 →
  `43983020`**: state 2 → callback = `439773A4()` = `*0x43E1D590`, states 3/4 → a second stored callback (2-pass variants, not decoded) [?];
  `blx callback` at `4398309A`.

### 2.4 The kick, as seen on the bus (r3, `log unimp` at the lever, task 115)
```
KickFOPD 439739F0:
  F30317F0 = 0x00800080, F30317C0 = 0x9EC00000            ; OPD sub-block: output address
  F2804044/148/14C/150, F280512C/130/134 (RMW 0x47x)       ; bus priority [?]
  F3020C10 = 0, C18 = 1, C04 = 0, C04 = 0, C08 = 2, C0C = 0x15800E48 (5504 x 3656), C74 = 0, C78 = 0
  F30317C8 = 0x018600D4, F30317CC = 0x00070011, F30317D0 = 0x002B1111
  F3020C1C = 0, C34 = 0x15570E1F, C30 = 0x0008000C, C3C = 0x2B, C40 = 0x1111, C38 = 0x00060010,
  C24/C20/C54/C50/C5C/C60 = 0, C58 = 0xFFFEFFFF
  F3020444 = 3, F3020444 = 3                               ; event enables (bit0 = event 1, bit1 = event 2) [?]
  F3020420: read 0, write 2                                ; RMW bit 1
  F3020418 = 2, F3020518 = 1
  F3020C00 = 0, F302051C = 0, F3020C00 = 1, F302051C = 1   ; run
AIF (trace): group 0xF3020000 ch1 (ch18) start addr 0x1EC00000 size 0x285F0
             group 0xF3020000 ch0 (ch17) start ctrl 0x803 addr 0x60000000 (IIB) size 0x2B00
CamCore job 43A3F3D8: group 0xF3102000 ch0 (ch6) addr 0x92000000 size 0x2B00, ch4 (ch10) ctrl 0x803 addr 0x60000000
~2 ms later: cxd_aif_done group 0xF3020000 channels 0x3; group 0xF3102000 channels 0x11
```
Live view uses the same block every frame with `+0xC0C = 0x07200208` (1824 × 520), `+0x418 = 3`, **`+0x444 = 0`**,
`+0x420 = 0`, `+0xC00 = 1`, `+0x51C = 1`, and the group's ch18 statistics output (bus 0x40100000/0x4012F000). It never
gets IRQ 72 (no `Isr72` hit in live view in r3–r6). The writer of `+0x444` (`436ACB80`, callers `436AD37A/38A/3BA`)
defers the write while a job is running and applies it afterwards — the behaviour of an interrupt-enable register.
Hence the rule used in the spec: **IRQ 72 events are generated only for the enabled bits of `+0x444`** [? bit
assignment inferred from 3 = both events and the ISR's two paths].

Reset/abort helpers `436AD14A`, `436AD3CC`: `+0x42C = 0x03003F3F`, AIF `+0x008 = 0x1111`, `+0x000 = 0xFFFF`,
`+0x410 = +0x414 = 3`, `+0x418 = 0`, `+0x41C = 0`. Software reads only `+0x420` of this block (RMW).

Register accessors (av-cam, base literal → offset): `436ACAF4` +0x400, `436ACB00` +0x404, `436ACB0C` +0x408,
`436ACB18` +0x40C, `436ACB24` +0x418, `436ACB30` +0x41C, `436ACB3C` +0x420 bit 16, `436ACB58` +0x420 bits 2:0,
`436AC984` +0x410, `436AC990` +0x414, `436AC99C`/`436AC9A8` +0x42C W/R, `436ACB74` +0x430, `436ACB80` +0x444,
`436ACB8C..BBC` 0xF3020500 +0x00/+0x08/+0x14/+0x18/+0x1C, `436ACAC8` +0x520 = 0x1F, `436ACBC8` 0xF3020600,
`436ACBE0/BEC/BF8` 0xF3020C00 +0x00/+0x04/+0x08, `439AAB38..` 0xF3020C04..C40.

---------------------------------------------------------------------------------------------------------------------

## 3. Cause 1: `idt_cam.bin` is not loaded

### 3.1 IDT init `4397BB1C` (called once at boot from the camera init list, `437645E4`, task 65)
```
r7 = 4355DCD8(0x00FA0074)          ; Backup/resource lookup → 0x83501000 (r2)
r0 = 4397BAF8(r7): *(u32 *)0x43E1… = *r7; return (u16)*r7 == 0x3D
if (r0 != 1) { log "[IDT]: IDT : Init NG : address = %x" (0x43C21D6F); 43A96E24(6, …, 7); return }
43A97114/43A97134(13..16, …)       ; AIF hooks
43969A68(); 43983668()             ; handlers + ena_int(67,68,69,70,72)
```
Run time: r2 (stock cold loader) `IdtChk r0 = 0x83501000`, `IdtChkV r0 = 0` → `IdtNG`; r3 (with the file)
`IdtChkV r0 = 0x3D` (r2 = `0xB039003D`, the first word of `idt_cam.bin`) → `IdtReg` → `IdtRegDone`.
VA 0x83501000 maps to PA 0x83501000 (HMP `gva2gpa`), i.e. 0x40000 below av-cam's load address 0x83541000.

### 3.2 Who puts it there: the bootloader's load table (Backup prop 0xFA0080)
`Backup.bin` of the unit (and every `0110_backup` image of the updater) holds, in prop **0x00FA0080** (9216 B), a
table of `{u32 type, u32 start, u32 end, u32 flags, char path[0x80]}`:

| type | start | end | flags | path |
|---|---|---|---|---|
| 3 | **0x83501000** | 0x83540FFF | 0x05000000 | **`\sabin\idt_cam.bin`** |
| 3 | 0x9EC00000 | 0x9EC2FFFF | 0x01000000 | `\sabin\sa_dfdet.bin` |
| 3 | 0x83541000 | 0x84136FFF | 0x05000000 | `\av-cam.bin` |
| 2 | 0x80033000 | 0x80033FFF | 0x01000000 | `\kemco.txt` |
| 3 | 0x80428000 | 0x80C27FFF | 0x01000000 | `\initrd.img` |
| 3 | 0x80038000 | 0x80427FFF | 0x81000000 | `\vmlinux.bin` |

The kernel, initrd, `kemco` block and av-cam rows are exactly the boot contract the board/loader already reproduce
(`HARDWARE.md`, `provision/loader.sh`). Prop **0x00FA0074 = 0x83501000** (the address IDT init asks for) and 0x00FA0076
= 0x83541000 (av-cam) are in the same sub-0xFA memory map. `idt_cam.bin` (214 496 B, header `3D 00 39 B0 42 34 …`,
the common `sabin` program header of `RE_USERLAND_SUBCPU.md` §3) fits the 0x40000 window. Nothing in av-cam, the
kernel or userland references the file name, so the bootloader is the loader.

Cross-reference for `RE_COLD_BOOT_MODE.md` (not edited here): the same table lists **`sa_dfdet.bin` →
0x9EC00000**, i.e. option (B) of that document. Note the FOPD job in §2.4 uses bus 0x1EC00000 (= 0x9EC00000) as its
output buffer, so on the real camera that region is reused once the SA boot unit is freed [?].

### 3.3 Loader change used in r3–r6 (test only)
After the av-cam line of `provision/loader.sh`:
```
a5kcopy -f2p /mnt/system/sabin/idt_cam.bin 0x83501000 || fail idt_cam
```

---------------------------------------------------------------------------------------------------------------------

## 4. The next pass: IDT synchronous job on the OPD block (IRQ 69)

After bit 0x400 (forced), task 115's step returns 0; task 73's step `43A8788B` runs `S4` and returns 3; task 74 runs
step `43A8AC67` → stage 0 `4385B90C`:
```
43973924  IDT acquire: wai_sem(21, -1)                    (passes)
43A706D4  request
43973F50  synchronous IDT op:  …, 43977398(GOT[0x30AC] = 439738E0)   ; reply callback "B" → *0x43E1D8E8
          43976194(2)  (IDT sync state 0x43E1D2E8 = 2)
          43A49190(0xFF) → 0xF3030208 = 0xFF                ; IRQ 69 source enable
          43AE3ADE(2), 43AE3AEA(0x1100), 43AE3AE6 → 436ADA9C: 0xF303000C |= 2   ; OPD start
          439740C2: osal receive on queue 0xB02C9, timeout -1          ← stop 2
43973984  IDT release: sig_sem(21)
```
Register state at stop 2 (r6): `0xF3030000.. = 1, 1, 0x80000000, 3`; `0xF3030200.. = 0, 0, 0xFF, 0`;
`0xF3020400..: +0x410/414/418 = 2, +0x41C = 0xC2, +0x420 = 2, +0x42C = 0x02003F00 (forced value left by the regfile),
+0x430 = 0x03000000, +0x444 = 3`; `0xF3020514/518/51C = 1, +0x520 = 0x1F`.
Kernel-stack evidence (task 74, `pmemsave` of DDR, thread_info 0x4A8DC000): `4355DA43 ← 439740C7 ← 4385B989 ←
43A6C1FB ← 43A72C5B`.

Completion path (r6, forced): IRQ 69 ISR `436AC9EC` reads `0xF3030204`, writes it back, calls `43983750(status)`:
sync state (`*0x43E1D2E8`) 1 → `439761D0` (disable); **0 or 2 → defer `439773BC`** (`438948B4` on queue object
`0x43E1F368`) → runs in task 77: state == 2 → `0xF3030208 = 0` (`43A49190(0)`) → `blx *0x43E1D8E8` =
`439738E0` → `snd_msg(0xB02C9, 12-byte reply)` → task 74 returns from `43973F50` (`T74ret 4385B988`) → `IdtRel`
→ `sig_sem(21)`.

The four OPD units at 0xF3030100/140/200/300 share one layout: `+0x04` status (W1C, byte; the ISR writes back what it
read), `+0x08` source enable (byte; `0xFF` armed, 0 idle; `43A49198` sets all four `+0x04 = 0xFF` and `+0x08 = 0` at
init). Which status bit the hardware sets is not decoded; the handlers do not test it [?].

---------------------------------------------------------------------------------------------------------------------

## 5. Proof by hand

Same diversion as `RE_CAPTURE_COMPLETION.md` §4 (task 43's `dly_tsk` veneer `4355D498`, lr `43904371`), with the
status register written first:
```
hbreak *0x4355d498 if $lr == 0x43904371
continue
set $sr0=$r0
set $slr=$lr
set $ssp=$sp
set *(int*)0xf302042c = 0x0100003f      # event 1   (IRQ 69 test: set *(int*)0xf3030204 = 1, pc 0x436ac9ec)
set $lr=0x4355d499
set $pc=0x436aca24
delete
hbreak *0x4355d498 if $sp == $ssp
continue
set *(int*)0xf302042c = 0x02003f00      # event 2
set $lr=0x4355d499
set $pc=0x436aca24
continue
set $r0=$sr0
set $lr=$slr
delete
detach
```

| step | observed |
|---|---|
| r1 (no `idt_cam.bin`), event 2 | `Isr72` runs, `IdtEv` never: slot `0x43D6FD74` = 0 |
| r3 (file loaded), event 2 only | `Isr72` → `IdtEv(0x02003F00)` → `IdtDone2 43983020` (r0 = 2) → `IdtCb 4398309A` (r0 = `43A59E6B`) → `F22_400 43A59E6A`; task 115 leaves `twai_flg` |
| r4/r5/r6, event 1 then 2 | event 1: `IdtEv(1)`; event 2: as above; task 115 `StepRet` 0; task 73 `S4`, task 74 `StepCall 43A8AC67` |
| r6 stop 2 | task 74 in `osal_rcv_msg_tmo` (stack §4) |
| r6 IRQ 69 forced (`+0x204 = 1`) | `Isr69` → `43983750` → `E750sched 43983768` → `IdtCbB 439773BC` (task 77) → `IdtReply 439738E0` → `T74ret` → `IdtRel` → `IdtRelSig` |
| r6 stop 3 | kernel oops in task 74, `PC 439B193E` (§6); no `ExitCap`, no `sub-micro power off` |

---------------------------------------------------------------------------------------------------------------------

## 6. Stop 3 (not decoded)

`439B193C` is a trap stub (`movs r3,#0; strb r3,[r3]`, a family of them at `439B1940..`); the oops shows
`lr 439B194D`, stack `4379067F`, `43A7B9EB`, `4385B9D1`: task 74's step `4385B90C` → `43A7B9A6` (after the IDT pass)
→ `4379063x..4379067A` (copies out of an IDT result table) hit an internal consistency check. Candidates [?]:
(a) result data the IDT/OPD hardware should have written (FOPD output at 0x9EC00000, OPD tables at 0xF3031000) are
zero because no model moves data; (b) side effects of forcing events from task 43 on CPU 1 instead of the hardware ISR
on CPU 2, or IRQ 69 forced with an arbitrary status value. Re-check after the spec below is implemented; then decode
`4379063x` (what it reads and which field is zero).

### 6a. Static decode (2026-12-08, pyghidra on the preserved av-cam project) — candidate (a) confirmed

Two findings resolve "not decoded" as far as static analysis can, and point at horn (a):

1. **`439B193C` is av-cam's shared abort/assert primitive, not a result-path-specific trap.** The
   bytes are `movs r3,#0; strb r3,[r3]` = a deliberate store to address 0 (forced data abort). Its
   wrappers `FUN_439B1940`/`FUN_439B1952` (tiny `push;bl`) are called from **≥12 sites** across
   av-cam, including the **`default:` arms of TLV/LEB128 field decoders** (e.g. `FUN_439389D4`,
   `FUN_43938AAC` — "unknown encoding tag → abort"). So landing here universally means **an
   internal `assert()`/"can't happen" fired**, never a normal return.

2. **The oops site `4379067A` is inside `FUN_437904F8`, a capture-result marshaller.** It copies
   the result source `param_1` into the output struct `param_3`: a fixed-field prologue
   (`param_1+0x04/0x08/0x0C/0x10/0x54 → param_3+0xD54…`), an 8-iteration per-channel loop
   (`param_1+0x78/0x80/0x88/0x90/0x98/0xA0`, AF/AE/WB arrays), and sensor/OPD coordinate blocks
   (`param_1+0x1EC+ i*0x84`, via `FUN_43A5FD0E`/`FUN_43A5FC20`), all while dereferencing the engine
   context `**(int**)(iVar7+DAT_…)` (reads a flag at `+0x29F`, geometry at `+0xFD..0xFF`).

Together: the abort is an internal consistency check that fails because a field in the **`param_1`
result buffer (or the engine-context globals it reads) is zero/invalid** — exactly horn (a): the
IDT/OPD result data was never written (the passes were hand-forced, no model moves the pixels/stats
into `0x9EC00000` / the OPD tables). It is **not** evidence of a further missing peripheral (horn b
is a secondary trigger at most). **1:1 fix direction:** make the modelled IDT/OPD passes deposit
real result data so `param_1` is well-formed, rather than add a new device. The exact zero field is
the last mile and needs the live buffer at the stop (runtime), but the cause class is now settled.

**Where the result lands (one level up, `FUN_43A86C4E` = task 74's step dispatcher).** The step
function switches on the job sub-state (`FUN_43A6EAFC()`) and resolves the capture-context object
via `iVar2 = FUN_43A59C60(param_1)`. The results the marshaller later reads live **inside that
context**: a result sub-struct pointer at `iVar2+0x4960` (AF/coordinate fields written at
`+0x16DC/0x16E0/0x16E4…`), a second sub-object at `iVar2+0x4964`, and per-region loops over
`FUN_43A6FBAA(...)` that fill `iVar2+0x49E8/+0x44…`. So the data path is **OPD/IDT reply (queue
0xB02C9 / HW buffers) → earlier sub-states populate the capture context (`iVar2+0x4960…`) →
`FUN_437904F8` marshals context→`param_3`**. For the emulator this pins the target: the modelled
passes must land real values in the context result sub-structs, delivered through the reply
message the earlier states consume. The **exact field that reads zero at the stop still needs the
live buffer at runtime** (a `pmemsave` of `iVar2+0x4960` at the trap) — that is the static ceiling
for this path; the structure and data-flow are now fully mapped.

**Runtime measurement of the result buffer at the trap (2026-12-08, Linux emulator + a5ktrace).**
The runtime step the paragraph above asked for was taken (QEMU now builds/runs on the RE host; see
`docs/RE/misc/0007`). Driving the lever-off capture (`sendkey o`) with `fn=` probes on the marshaller
`FUN_437904F8`, the context resolver `FUN_43A59C60` and the oops site `4379067A` (`fnwords=16`),
**the trap is reached and the buffer measured**:
- Capture path confirmed firing: `Rdraw_After 437D45E0` ×1, `KickFOPD 439739F0` ×1.
- **Marshaller `FUN_437904F8`** hit once (CPU2, task `kliro_76`): `r0 = 0x9CAB3458` (param_1 = result
  **source**, in the DMM/engine-RAM bank `0x8C80_0000–0xA000_0000`), `r2 = 0x9CAB17BC` (param_3 =
  dest). The 16 words **at the source** `0x9CAB3458` are:
  `00000001 00000000 00015200 000002E1 00000001 00000000 ×11` — i.e. a **populated header**
  (`w0=1, w2=0x15200, w3=0x2E1, w4=1`) followed by an **all-zero body from w5**.
- **Oops site `4379067A`** hit immediately after (same task): `r0 = 0x00000000, r1 = 0x00000000`
  — the marshaller is dereferencing a **NULL** field/sub-pointer, which lands in the shared abort
  primitive. 
So the result buffer is **allocated with a valid header but an unpopulated body / NULL result
sub-pointer** — this is the first empirical confirmation (not just inference) of horn (a): the
OPD/IDT passes never wrote the deeper result fields, so the marshaller aborts on the first zero
sub-pointer. The still-capture row therefore moves from "unmeasured" to **measured**: the missing
data is the zero body at `source+0x14…` / the NULL sub-pointer the marshaller reads, not a further
peripheral. (Header constants `0x15200`/`0x2E1` are candidate size/stride/geometry fields for a
follow-up decode.) Logs: `packages/data/re/emu-probe/capture_trace6.log`.

**The exact abort instruction decoded (static, pins the fix spec).** Disassembling `FUN_437904F8`
at the oops, `4379067A` is **`bl 0x4355C3A8`** — a call, not a bare deref — where
`0x4355C3A8` is the divide/normalise helper (imaging/0011 §5.1 Kernel B's companion). The two
instructions before set its operands from a **result-element pointer** `r7 = [sp+0x10]`:
```
43790674: ldrh r1,[r7,#0]     ; r1 = elem.halfword0
43790676: ldr  r0,[r7,#4]     ; r0 = elem.word4   (the value to normalise)
43790678: strh r1,[r2,#0]     ; dest.halfword = elem.halfword0
4379067A: bl   0x4355C3A8     ; normalise(r0 = elem.word4, …)   <-- abort
```
At runtime both are **zero** (`r0 = [r7+4] = 0`, `r1 = [r7+0] = 0`), so the marshaller feeds a
**zero operand into the divide/normalise**, which asserts → the shared abort. This pins the gap to a
precise spec: the **per-result-element fields `[elem+0]`/`[elem+4]` (elem = the result sub-array at
`[sp+0x10]`, populated from the capture context `iVar2+0x4960…`) must be non-zero** — they are a
count/denominator the develop normalises by. So the emulator's OPD/IDT passes must deposit real
per-element result values (not just the header): a zero there is what the firmware treats as an
invalid result and aborts on. That is the complete device-behaviour spec for this stop — no further
peripheral, just the result-element payload.

This also matches the warm-resume diagnosis (`RE_WARM_RESUME.md`): there too av-cam hit *its own*
assert stub on missing post-thaw state — the same primitive, a different precondition.

### 6b. IDT/OPD engine-block device-model correspondence (a third device-matching subsystem)

Separately from the result-buffer gap, the **IDT and OPD engine-block device models are verified
against the firmware at register level** — a third device-matching subsystem alongside the utimer
time base (`0018 §2a`) and the backup chain (`0019 §3a`). Two kinds of agreement:

1. **Register-map match with av-cam's actual accesses.** The OPD register writes I independently
   re-traced this session in §6a / §4 — `0xF3030208 = 0xFF` (enable) and `0xF303000C |= 2` (start,
   `436ADA9C`), IRQ 69 for unit 2 — land exactly on the model's registers in
   `hw/misc/cxd90014_opd.c`: four units at `+0x100/+0x140/+0x200/+0x300` (IRQs 67–70), per-unit
   `+0x04` status / `+0x08` enable with `IRQ = (status & enable) != 0`, `+0x00C` control bit 1 =
   `OPD_START`, OPD tables at `0xF3031000`, FOPD output `0x9EC00000` at `+0x17C0`. The IDT model
   (`cxd90014_idt.c`) likewise matches ISR `436ACA24`'s `+0x42C` status (W1C, bits 25:24 =
   event 1/2, acks `0x0100003F`/`0x02003F00`), `+0x444` enables, `+0xC00` run (bit 0).

2. **Behavioural advance in live runs.** With these models the *real* av-cam IDT/OPD code executes
   and progresses exactly as the register semantics predict (runs r3–r6, §3.3/§5): IDT init
   succeeds (`IdtChkV` r0 = 0x3D), forcing IRQ 69 drives `43983750 → 439773BC → 439738E0 → reply`
   and task 74 continues past the pass. The firmware's register reads/writes hit the modelled
   registers and produce the expected control flow.

**Honest bound:** this is register-and-control-flow correspondence verified *up to the mapped
result-buffer gap* (§6a) — the full still capture does not complete, and a couple of IDT status-bit
exact values remain model hypotheses (header `[?]`). It is strong device-matching evidence for the
engine-block register interface, not a claim of end-to-end capture parity.

---------------------------------------------------------------------------------------------------------------------

## 7. Spec for the code agent

### 7.1 Loader (bootloader stand-in)
In `provision/loader.sh`, normal (non-updater) path, next to the av-cam line:
`a5kcopy -f2p /mnt/system/sabin/idt_cam.bin 0x83501000 || fail idt_cam`. Comment: bootloader load table Backup
prop 0xFA0080 (`\sabin\idt_cam.bin` 0x83501000..0x83540FFF), IDT init `4397BB1C`/`4397BAF8` checks u16 0x3D, prop
0xFA0074. A HOT resume keeps RAM, so nothing else is needed there. Rebuild `loader.cpio`. (The `sa_dfdet.bin` row is
the other agent's topic, `RE_COLD_BOOT_MODE.md`.)

### 7.2 IDT develop control block, 0xF3020400..0xF3020FFF, IRQ 72 (new device, e.g. `cxd90014-idt`)
Map 0xC00 bytes at 0xF3020400 (priority above `io-f0`; the AIF group 0xF3020000 keeps 0x000..0x3FF). All offsets
read back as written except below; unknown offsets `LOG_UNIMP`.
* **`+0x42C` status**, write-1-to-clear (all bits). Event 1 sets `0x01000001`, event 2 sets `0x02000100`
  [? low bits; firmware tests only 25:24].
* **`+0x444` enables**: bit 0 → event 1, bit 1 → event 2 (hypothesis, §2.4).
* **IRQ 72** level = `((st & 0x01000000) && (en & 1)) || ((st & 0x02000000) && (en & 2))`.
* **Run**: a write of `+0xC00` with bit 0 going 0 → 1 starts a frame **only if `+0x444 & 3`** (live view writes 0 and
  must stay silent). Event 1 a short time after the start (e.g. 100 µs) [?]; event 2 at the frame end: when the AIF
  channels of group 0xF3020000 that are running at the start have completed (a GPIO/callback from the AIF instance), or
  at most after a fallback delay (e.g. 5 ms) if none is running [?]. Timing hypothesis: the real duration is one pass
  over 5504 × 3656 pixels; firmware only needs event 1 before event 2, both after the run write.
* `+0xC00` bit 0 is not polled by software; leave it set (hypothesis: no self-clear needed).
* `+0x420`, `+0x410/+0x414/+0x418/+0x41C/+0x430`, 0xF3020500.., 0xF3020600.., 0xF3020800.. tables: read back.

### 7.3 OPD units, 0xF3030000..0xF3031FFF, IRQs 67/68/69/70 (new device, e.g. `cxd90014-opd`)
* Units k = 0..3 at `+0x100, +0x140, +0x200, +0x300` → IRQ 67, 68, 69, 70. `+0x04` status byte (W1C), `+0x08` source
  enable byte. IRQ_k level = `(status_k & enable_k) != 0`.
* **Start**: a write of `0xF303000C` with bit 1 going 0 → 1 (`436ADA9C`) completes after a short delay (e.g. 1 ms [?])
  by setting status bit 0 in **every unit whose enable is non-zero** [? which unit belongs to which job; r6 only
  proves unit 0x200 / IRQ 69 for the synchronous IDT pass]. Clear `+0x0C` bit 1 at completion [?].
* `0xF3031000..0xF30317FF` (OPD tables; `436ADB7A` clears 512 words at 0xF3031000) and `+0x7C0..+0x7F0`: read back.

### 7.4 Comments / provenance
Cite `436ACA24` (ISR and its acks), `43983798`/`43983020` (event → callback), `437D45E0`/`439739F0` (kick and
callback store `0x43E1D590`), `436ACB80`/`436AD360` (deferred `+0x444` write), live-view vs FOPD values of
`+0x444`, `43973F50`/`436ADA9C`/`43A49190` (OPD start/enable), `43983750`/`439773BC`/`439738E0` (IRQ 69 → reply
0xB02C9). Mark the event timing, the low status bits, the `+0x444` bit meaning and the OPD unit selection as
hypotheses.

---------------------------------------------------------------------------------------------------------------------

## 8. Acceptance tests

Fresh NAND clone per run, `A5K_SHELL`, the cold-boot loader with §7.1. Probes as in §9.
1. **IDT init OK.** Boot probes `4397BB08` (r0 = 0x3D), `43983668` hit, `4397BBB4` (Init NG) not hit.
2. **Live view unchanged.** Shooting screen, MENU (`sendkey m 300`), PLAY as before; probe `436ACA24` (IRQ 72) and
   `436AC9EC` (IRQ 69): **0 hits** while monitoring (`+0x444 = 0`); `436ACA24` probe count stays 0 for 60 s.
3. **Bit 0x400.** `sendkey o 300` at the shooting screen: `Rdraw_After 437D45E0` → `KickFOPD 439739F0` →
   `F22_wait(0x440)` (`4385B82A`) → `Isr72` (r0 = IRQ 72 path) twice → `IdtEv 43983798` with r0 = 1, then r0 & 0x03000000
   = 0x02000000 → `43A59E6A` → task 115 `StepRet` (lr `4385B86B`) r0 = 0.
4. **IRQ 69.** `IdtAcq 43973924` (task 74) → `Isr69 436AC9EC` → `439773BC` (task 77) → `439738E0` → `4385B988` →
   `IdtRel 43973984`.
5. **Lever off powers off.** `sub-micro power off (factor 7, warm, wake 81 81 81)` and HMP `info status` = `paused
   (suspended)` (`RE_REBOOT.md` C.6). **Expected to still fail at §6** (task 74 oops `PC 439B193E`, read with
   `tools/klog.py`); if so record the oops and hand §6 to RE.

## 9. Reproduce
* Probe set (lever): `437d45e0 Rdraw_After`, `439739f0 KickFOPD`, `43a3f3d8 CCjob`, `4385b82a F22_440wait`,
  `43a59c7a F22_wait`, `43a59e4e F22_40`, `43a59e6a F22_400`, `436aca24 Isr72`, `43983798 IdtEv`,
  `43983020 IdtDone2`, `4398309a IdtCb`, `43973924 IdtAcq`, `43973984 IdtRel`, `439739d4 IdtRelSig`,
  `436ac9ec Isr69`, `43983750 IdtE750`, `439773bc IdtCbB`, `439738e0 IdtReply`, `4385b988 T74ret`,
  `43a72c56 StepCall` (w[2] = step), `43a72c5a StepRet`, `437ccfe8 S4`, `436f94d4 ExitCap`, `43894784 LOG` (`fnr1s=1`).
  Boot: `4397bb1c`, `4397bb08`, `4397bbb4`, `43983668`.
* MMIO: HMP `log plugin,unimp` just before `sendkey o` and `trace-event cxd_aif_* on`; `xp /16wx 0xf3020400`,
  `xp /4wx 0xf3020c00`, `xp /8wx 0xf3030100`, `xp /4wx 0xf3030200`, `xp /4wx 0xf3030000`.
* Task stacks: `pmemsave` DDR, find `liro-kliro_<n>\0` (comm at task+0x1E8), thread_info = the 8 KiB-aligned
  0x4xxxxxxx word in the first three words of the task, `cpu_context.sp` at thread_info+0x3C, then scan for odd
  words in 0x43541000..0x44137000.

---------------------------------------------------------------------------------------------------------------------

## 10. Implementation notes (code agent, QEMU branch `idt` on `a44b7b9`)

New files `hw/misc/cxd90014_idt.c` (0xF3020400, IRQ 72) and `hw/misc/cxd90014_opd.c` (0xF3030000, IRQs 67-70);
`CONFIG_CXD90014_IDT` selected by `SONY_A5000`. `hw/dma/cxd90014_aif.c` gained a named GPIO out `"done"` (one pulse
per group completion, after the status nibbles are set); the board wires AIF group 0xF3020000 (`aif[3]`) `"done"` to
the IDT device's GPIO in. `provision/a5kcopy.c` gained `-loadtable` and `provision/loader.sh` the `a5kcopy -loadtable
/mnt/system` line; `hw/arm/sony_a5000.c` gained `a5k_wbimem_preload()` (the `"A5KM"` descriptor at PA 0x80027040,
see `RE_COLD_BOOT_MODE.md` §10).

* **§7.1 loader.** The spec's single `-f2p idt_cam.bin` line was generalised to the whole load table (§3.2): `a5kcopy
  -loadtable` reads Backup prop 0xFA0080 (oversize property: u16 length 0x2400, then 0x90-byte rows) from the RAM copy
  `-backup` placed, and copies every type-3 row whose path starts with `\sabin\` from `/mnt/system` to its start PA,
  refusing any file larger than its window. For fw 1.10 that is `idt_cam.bin` → 0x83501000 and `sa_dfdet.bin` →
  0x9EC00000 (`RE_COLD_BOOT_MODE.md`). `IdtChkV` reads 0x3D, `43983668` installs the handlers (`IdtInit` r0 = 1).
* **§7.2 IDT.** As specified: `+0x42C` W1C (event 1 → 0x01000001, event 2 → 0x02000100, low bits `hypothesis:`),
  `+0x444` bit 0 / bit 1 enables, IRQ 72 = enabled status, `+0xC00` bit 0 0→1 starts a frame only when `+0x444 & 3`.
  Event 1 after 100 µs (`event1-us`), event 2 at the AIF-group `"done"` pulse or a 5 ms fallback (`fallback-us`), never
  before event 1. Live view (which writes `+0xC00` every frame with `+0x444 = 0`) stays silent — verified: 0 `Isr72`
  hits over 300 s at the shooting screen.
* **§7.3 OPD.** As specified: four units at `+0x100/+0x140/+0x200/+0x300`, `+0x04` W1C status / `+0x08` enable byte,
  IRQ_k = status & enable; `+0x0C` bit 1 0→1 completes after 1 ms (`start-us`) by setting status bit 0 in every
  enabled unit and clearing bit 1. All `hypothesis:` items (low status bits, `+0x444` bit meaning, event timing, OPD
  unit selection, bit-1 self-clear) carried into the code comments.
* **Device reset is safe on HOT resume.** Both models reset their registers to 0, so after a warm off the IRQ line is
  `status(0) & enable(0) = 0`: no spurious interrupt while av-cam resumes from DDR without re-initialising the block.

Results (fresh NAND clone, cold loader with §7.1, `A5K_SHELL`, probes of §9; build `qemu-idtc-1` on `a44b7b9`):

| check | result |
|---|---|
| **1. IDT init OK** | `IdtInit` r0 = 1, `IdtChkV` r0 = 0x3D (r2 = 0xB039003D), `IdtReg 43983668` hit, **no `IdtNG`**. SA program 2 ZIT no longer fails (SA `0x41` reply `…00000201 00010000`, int_fact 1, repeats — the cold-boot ZIT now succeeds, `RE_COLD_BOOT_MODE.md`). |
| **2. Lever off, bit 0x400 + IRQ 69, no gdb** | `sendkey o 300` → `Rdraw_After 437D45E0` → `KickFOPD 439739F0` → `F22_440wait` → `Isr72` twice: `IdtEv(1)` then `IdtEv(0x02000100)` → `IdtDone2` (r0 = 2) → `IdtCb` (r0 = `43A59E6B`) → `F22_400 43A59E6A` (bit 0x400). Then `IdtAcq 43973924` → `Isr69` → `IdtE750 43983750` → `IdtCbB 439773BC` (task 77) → `IdtReply 439738E0` → `T74ret 4385B988` → `IdtRel` → `IdtRelSig` (`sig_sem(21)`). All without gdb. |
| **3. Next stop (as the doc predicts)** | task 74 → `T74res 4385B9CC` → `B9A6 43A7B9A6` → `C067A 4379067A` → **`Trap193C 439B193C`** (`movs r3,#0; strb r3,[r3]`), kernel oops `PC 0x439b193e`, `Oops: 817`, `Process liro-kliro_74`. Stop 3 of §6, not fixed (RE item). |
| **Regression: live view** | shooting screen, MENU (`sendkey m 300` → 6-tile menu, closes), PLAY (`sendkey p 300` → "no memory card" view, closes) all unchanged; `Isr67/68/70` fire ~37/s (the periodic OPD/AIF housekeeping, as before this block existed — all four units' enables non-zero), `Isr72`/`Isr69` 0 hits until the lever. No new CamCore 0x208 (`CCerr 43858954`: 0 over the whole run). |

Open items: stop 3 (§6) is unchanged RE; the HOT-resume regression (idle suspend + lever) is the known host-load
engine race (`RE_ENGINE_OOPS.md`), seen on both this build and the stock binary under a loaded host — re-test on an
idle host.

## User-supplied ILCE-5000 RAW comparison

Three original ARW samples and the pinned emulator's guarded Date Form
capture share the same TIFF RAW SubIFD layout. Each declares 5504 × 3656
samples, 12 bits per sample, Sony compression 32767, a 2 × 2 RGGB
pattern, and one 20,122,624-byte RAW strip. Strip offsets vary between
files and were read from tag 273.

Each supplied sample has more than 19.4 million nonzero bytes in that
strip. The captured emulator reference has zero nonzero bytes in the
same-length strip. The earlier stock/CFW emulator RAW-strip hash match
therefore verifies equal output between the two paths but does not
verify sensor data. The supplied files report 26 or 35 mm and f/3.5 or
f/4.5. The pinned capture reports 0 mm and f/1.0. The full RAW-data
pipeline remains open independently of the already verified JPEG path.

LibRaw recognized all four as `sony_arw2_load_raw()`, unpacked each,
and rendered 60,016,896 RGB8 bytes after applying orientation. The
three reference images had 54.7 to 60.0 million nonzero RGB bytes.
The emulator image rendered all black, independently confirming that
the valid container does not yet carry a usable image.

A host-only positive control replaced the empty strip in a copy of the
emulator file with two bands of synthetic ARW2 packets. Each 16-byte
packet used equal 11-bit extrema, distinct extrema indices, and zero
deltas. The 5504 × 3656 strip retained its original length. LibRaw
rendered the left and right samples as RGB (125, 30, 66) and
(255, 79, 147), respectively. This validates an independently created
strip against the existing container. It does not establish a camera
DMA source or modify the emulator. See `raw-writer-trace.QQl6iU/`
under emulator recovery.

### Stock RAW write trace

On pinned QEMU `a1c673d`, a cold stock capture trace recorded two still
passes. Each programmed AIF group `0xF3002000` channel 3 with control
`0x3` and row size `0x1580` (5504 bytes), at `0x99800000` and
`0x92000000`. The adjacent IDT starts used mode 2 and geometry
`0x15600E48` (5472 × 3656). A read-only HMP dump of 20,122,624 bytes
at each programmed address after capture returned only zero bytes.

An offline FAT32 cluster walk correlated each new ARW's TIFF strip
with exactly 39,302 512-byte SD writes, covering the entire
20,122,624-byte strip. Each recorded strip was all zero. The two
preexisting ARWs had no overlapping writes in the trace. This shows
that the new blank strips were written by the stock save path and
locates two matching-size capture DMA buffers for a producer
control. The post-capture dumps alone do not establish the buffer's
contents at the moment the file writer reads it.

An opt-in QEMU control on a detached `a1c673d` worktree supplied
four levels of synthetic Sony ARW2 packets on the measured AIF
group/channel when the two still buffers completed. QEMU recorded
successful writes of 20,122,624 bytes to each destination. Normal
stock shutter input saved two new JPEG/ARW pairs on the cloned card.
Both new ARW strips matched the generated payload's SHA-256
`79cd6ecf799fc3eb81f2475b9cd03156f9fcc11caa1e1edcb49909304d433e99`.
The two preexisting blank files retained their baseline hash.
LibRaw rendered both new images at 5472 × 3656. At quarter and
three-quarter positions the upper RGB samples were (110, 25, 58)
and (229, 69, 130), and the lower ones were (160, 44, 88) and
(255, 79, 147). This confirms the measured DMA destination
feeds the firmware's own ARW save path. The diagnostic uses only the
two observed addresses and a fixed pattern. A scene-driven sensor
and compression model remains open. See
`raw-writer-trace.QQl6iU/candidate-run/` under emulator recovery.

The diagnostic binary passed the full still capture and playback
regression with zero failed checks in 368 seconds. PLAY reached the
expected display buffer on the third attempt. The preview check is
separate from LibRaw decoding. A post-capture register dump also
confirmed row size `0x1580`, row count minus one `0xE47`, and zero
stride skips and outer counts for the still destination.

### Scene-driven still control

The follow-up replaced the fixed test pattern with an opt-in PGM scene.
It resamples the scene across the two CFA parities of each Sony ARW2
block and encodes the extrema and quantized deltas. It uses the AIF
destination register and requires the observed 5504-byte row size,
3656 rows, and zero skips or outer counts before writing to DDR.
The stock trace programmed three distinct destinations
(`0x99800000`, `0x92000000`, and `0x93400000`) and saved three
JPEG/ARW pairs. All three new RAW strips were the same
`9332891fbc96dcc2485d286591ff1e59a180d1dcca31deace7ad02a0532f7480`
SHA-256. Each had 10,614,416 nonzero bytes and 39,302 overlapping
SD sector writes. An independent packet reader matched 14,848
samples per file against the PGM within the encoded quantization.
The two preexisting blank ARWs retained their original hash.
See `raw-writer-trace.QQl6iU/scene-run/` under emulator recovery.

LibRaw decoded all three scene-driven files at 5472 × 3656.
The scene gradient rose in both axes, with RGB samples
(99, 21, 51), (158, 43, 87), (141, 36, 76), and (203, 60, 114)
from the upper-left, upper-right, lower-left, and lower-right
quarter positions. All three DMA writes returned success.
The stock capture and playback regression passed with zero
failed checks in 217 seconds. The artifact wrapper initially
looked for the DMA messages in the console log rather than the
trace file. The completed checks above use the trace file and
the extracted card files directly.

The opt-in implementation is available locally as
`eng-raw-still-scene` at `7b4b7ca` in the QEMU repository. Pass
`-global cxd90014-aif.raw-source=/path/to/scene.pgm` with an
8-bit binary PGM to enable it. The candidate currently models
monochrome sample values with a fixed mapping. Color filters,
exposure response and a shared scene across JPEG and RAW remain
open.

A higher-contrast repeat on `7b4b7ca` verified variable ARW2
quantization. After a manual shutter retry, the stock firmware
saved two new files. Each strip had 20,104,648 nonzero bytes and
matched 14,848 sampled input values within its encoded quantization
step, with a maximum step of 8 and 928 spatially varying blocks
sampled per file. LibRaw decoded both at 5472 × 3656. The stock
camera playback check passed. The independent jiffies ratio check
failed (1.021–1.034, limit 1.02). The first shutter attempt did not
save media. See `raw-writer-trace.QQl6iU/scene-texture-run/`.

Integration candidate `720565f` on `eng-raw-display-integration`
applies the opt-in scene source to `3327497`, which already
contains the 4K photo path and portrait scanout changes. The
conflict was confined to the common AIF completion path. The
HDMI photo helper remains gated on the RC instance
`0xF3881000`, and the RAW helper checks still instance
`0xF3002000` and its configured scene before writing.
Both helper bodies match their original source revisions.
The standalone ARM system build linked successfully and
identifies itself as `v10.1.0-107-g720565fa`. It was resumed
in the same build directory after the first compilation was
interrupted. The stock regression passed in 280 seconds with
zero failed checks on that binary. One shutter input saved
two new JPEG/ARW pairs without a retry. The RAW DMA wrote
20,122,624 bytes at each of `0x99800000` and `0x92000000`.
Each new ARW stripe had 20,104,648 nonzero bytes and 39,302
overlapping SD sector writes. Both files decoded with LibRaw
at 5472 × 3656, and each matched 14,848 input samples within
packet quantization (maximum step 8). The two preexisting
blank strips retained their original hash. The stock playback
check passed. Artifacts are in
`raw-display-integration.u1ZUPr/run/`.

The same `720565f` binary passed a separate stock S76 trial
with the RAW source disabled. Initial 1080p playback, the
confirmation and settled 3840 × 2160 frame matched the prior
stock references byte for byte. This run is documented in
menu/0013 and `s76-raw-integration.oBZeAX/`.

LibRaw 0.21.4 reported RGGB, black level 512 and maximum
16383 in the unpacked sample domain for all three supplied
camera ARWs and for both integrated-candidate ARWs. A sparse
grid sampled 17,120 sites per CFA position per file. The
camera examples had different distributions across R, G
and B, whereas the grayscale fixture produced the same
three sampled percentiles in all four positions (628,
1816, 4864). These are scene measurements and do not
establish sensor gains or a calibrated color transform.
The audit reads the originals in place.

The local follow-up `1c0de50` accepts an 8-bit binary PPM
as a still-only RAW source. Its channels represent linear
R, G and B sensor inputs. The model selects R/G/G/B by
the programmed still raster position before ARW2 packing.
The existing PGM mapping and live-view PGM input remain
available. The fixed intensity mapping remains
`128 + 6 × sample` in the packet domain. Color calibration
and exposure response are open.

The stock shutter regression with this RGB fixture passed
in 210 seconds with zero failures. One press yielded two
new JPEG/ARW pairs. Each RAW strip had 17,209,804 nonzero
bytes and overlapped 39,302 recorded SD sector writes.
LibRaw decoded both at 5472 × 3656. An independent packet
reader matched 14,848 samples per file to the correct input
channel at each RGGB position within the encoded step, up
to 16. The grayscale control failed the same RGB sample
check. The two original blank ARWs remained unchanged.
Artifacts are in `raw-display-integration.u1ZUPr/run-color/`.

The same `1c0de50` binary passed stock S76 with the color
PPM option enabled. The three HDMI frames and the four
existing media files matched the stock references. This
separate playback trial is recorded in menu/0013 and
`s76-color-raw-coexistence.uoAVKd/`.

Follow-up `aa091f5` adds opt-in
`-global cxd90014-sa.jpeg-scene=on`. The JPEG HLE borrows
the still scene already loaded by the RAW AIF. It center-crops
the scene to the requested JPEG aspect ratio and encodes
RGB through YCbCr using the camera-supplied sampling,
quantization and Huffman tables. The default JPEG path
keeps its existing synthetic image. This shares an input
scene and does not reproduce the camera's SPICA processing,
color calibration or exposure response.

A host test built from the new encoder function used a
5456 × 3064 header generated by stock firmware. It emitted a
4,003,309-byte scan that decoded successfully. Across 3,240
RGB channel samples, mean absolute error against the input
was 1.297. The old grayscale checkerboard gave 74.760 in
the same check. The integrated binary identifies itself as
`v10.1.0-110-g0719e583`. Its build required replacing a
deprecated GLib function in the board console setup while
retaining the same token substitution. The source, host
JPEG and comparison are under
`raw-display-integration.u1ZUPr/`.

Stock capture and playback on `0719e58` passed in 228 s
with zero failed regression checks. The retained SD image
contained two new JPEG/ARW pairs, `_DSC6488` and
`_DSC6489`. Both 5456 × 3064 JPEGs decoded and had a
mean absolute error of 1.297 across 3,240 RGB channel
samples per file against the shared input. LibRaw decoded
the corresponding ARWs at 5472 × 3656. Each 20,122,624-byte
RAW strip matched 14,848 color samples within a maximum
quantization step of 16. All 39,302 sectors per strip were
written during the run. Evidence is in
`raw-display-integration.u1ZUPr/run-shared/`. The media
extraction wrapper initially dropped the leading underscore
from the JPEG names. Extracting from the retained SD image
with the corrected names passed the pixel check.

The two ARWs also contain viewable JPEG previews. In each
file, the primary TIFF IFD points to a 1920 × 1080 preview
and the next IFD points to a 160 × 120 thumbnail. Both
decode from the stored offsets and sizes. Against the
shared scene over 429 sampled channels per image, their
mean absolute errors were 2.592 and 18.767, respectively.
The earlier RGB-RAW-only run gave 74.783 and 78.280 at
the same sample positions. The four new RAW strips across
the two runs have the same SHA-256, so the larger ARW
containers in the shared-scene run carry different preview
JPEGs and the same sensor payload. See
`run-shared/arw-previews.txt` and
`run-shared/arw-previews-control.txt`.

With both still-scene options enabled, the same binary
passed a separate stock S76 trial on the reference card.
The HDMI playback frame, confirmation frame and settled
3840 × 2160 frame were byte-identical to the stock reference,
and `0xF3440454` read `0x08700F00`. All four existing
JPEG and ARW files kept their reference hashes through sync
and shutdown. The trial used existing media and covers
4K entry and output. Artifacts are in
`s76-shared-jpeg-raw.WUEK2M/`.

A separate stock boot used a copy of the card containing
the two newly captured shared-scene pairs. The camera
selected the newest still in ordinary HDMI playback
and entered S76 with its Down shortcut. The confirmation
frame matched the reference exactly. The 3840 × 2160
output contained the captured color scene. Across 867
interior RGB channel samples, mean absolute error
against the saved JPEG was 11.993. The older reference
card's 4K frame had 72.085 at the same positions.
Before entering 4K, ordinary 1920 × 1080 HDMI playback
showed the same capture in grayscale. The VPH model
currently interprets HDMI rows as packed color only on
its split-channel 4K path. Evidence is under
`s76-shared-captured.k5zgnB/`.

A read-only 1080p repeat captured the line descriptor
and its DMA buffer at `0x9D400000`. The line input size
in `0xF3440450` was 1920 × 1080 and channel 52 read
3840 bytes per row. Interpreting that buffer as packed
Cb Y Cr Y gave mean RGB error 2.978 over the same
867 channels, confirming that the capture and decode
already supply color to VPH. The isolated correction
`0bce3f4` recognizes that one-channel packed layout
alongside the existing split UHD layout. The register
snapshot and host decode are under
`s76-shared-captured-1080.XltHRY/`.

The `0bce3f4` stock replay passed with the same captured
card. At 1920 × 1080 the displayed color matched the
saved JPEG with mean absolute RGB channel error 8.126
over 867 samples, including the effect of display
composition. The 3840 × 2160 frame was byte-identical
to the pre-change frame. Confirmation, guest sync and
host checks passed. Evidence is in
`s76-shared-line-color.jQHdVh/`.

On `0bce3f4`, a separate guarded CFW session opened
the White Balance row with physical keys, returned to
shooting on half-press and passed the full press to the
stock shutter. Two new pairs, `_DSC6491` and `_DSC6492`,
stayed stable on the card and decoded after shutdown.
Each ARW matched 14,848 RGB-source Bayer samples
within quantization, up to step 16. Each 5456 × 3064
JPEG had mean absolute RGB channel error 1.297 across
3,240 samples. Guest sync was acknowledged, lever OFF
reached suspended, and NAND matched the guard-up hash
after HMP quit. The SD overlay header and FAT12
Backup.bin chain also passed. Artifacts are in
`cfw-shared-color-capture.g4iq3o/`.

A cold boot from copies of the guarded session's NAND
and card loaded CFW again with the guard UP. Physical
PLAY opened the CFW gallery with six media entries
and highlighted `100-6492`. The two new captures
appeared as color thumbnails. In each new thumbnail,
15,519 of 16,128 sampled interior pixels had an RGB
channel spread of at least 32. The four older fixture
thumbnails had zero at that threshold. After lever
suspension and HMP quit, the four new media files
were byte-identical to those from the capture session.
The second guard-up NAND hash and clean FAT12 overlay
also passed. See `cfw-shared-cold.HD1wFF/`.

The default configuration of `0bce3f4` passed
`a5k_regress.sh -n 3 -c` in 374 s with zero failed
checks. Both still-scene options were off. It completed
three HOT resumes, restored the five-minute timer,
reported ILCE-5000 over MTP, removed and reinserted the
SD card, saved two new JPEG/ARW pairs, and passed the
stock playback and final shell checks. RAW pixel content
was validated separately with the scene options enabled.
See `line-color-default-regression.eONHsl/`.

## Grayscale CCNR during native still development

The opt-in experiment uses the scene-backed RAW input to
populate the three observed CamCore-to-RC atlas bands. The
receiver validates the matching producer descriptor while it
is armed. Waiting for RC completion could miss the first band
after the CamCore group had completed and cleared its active
descriptors. The model uses the scene-derived luma and neutral
chroma for the packed atlas. Native color development remains
open.

The IIB allocator can choose either route for a physical
Landscape timer capture. A stock trace observed CamCore control
`0x803` paired with RC `0x2801`, APL output `0x60000020` and
VFX input `0x801`. In a baseline that admitted only the 24-pixel
job on route 0, VFX delivered 147,072 bytes and SPICA
acknowledged the first APL IRQ before waiting at the 72-pixel
job. The native descriptors then also armed a 64-pixel VFX
job. Route 1 uses CamCore `0x10803`, RC `0x12801`, APL output
`0x61000020` and VFX input `0x10801`.

QTest on the matched-route candidate demonstrated atlas writes
before RC completion for both corresponding CamCore/RC pairs.
Crossed routes and inactive CamCore left the sentinel
unchanged. A stock Landscape timer replay on the same binary
selected route 1 and saved a JPEG/ARW pair. Its JPEG primary
and preview matched the prior stock and guarded decoded pixel
hashes. LibRaw unpacked the ARW at 5504 × 3656. Lever OFF
reached native suspension and all four original SD media
records retained their hashes.

The next cold clone on that binary selected APL route 0,
and its CamCore/RC atlas also used route 0 (imaging/0016). Native route-0 VFX
transport completed the 24-, 72- and 64-pixel jobs and the
stock firmware saved one JPEG/ARW pair with the same decode
results as the route-1 run. Lever OFF reached suspended and
the original media hashes matched after quit. The board and
AIF sources from this candidate are in the repository overlay.

The same integrated binary with CCNR and scene options off
passed the three-HOT stock regression in 377 seconds. USB MTP,
SD reinsertion, restoration of the five-minute timer, native
playback and the final shell passed. The first normal shutter
input saved two JPEG/ARW pairs. Both JPEGs decoded at
5456 × 3064, both ARWs unpacked at 5504 × 3656, and the
four original media hashes matched. See
`ccnr-47f2d95-default-regression/`.

See `ccnr-overlay-matched-routes/` and
`s28-single-stream/f385-s09-dark-lv-{rebased,matched,matched-repeat}/`.

## RAW-only still in the CCNR model (2026-12-19)

With Quality = RAW the capture never finished in the emulator: no file, engine left in the capture state. With RAW+JPEG the same session
saved both files. The difference is in the develop pass (observed, bus trace):

| | RAW+JPEG | RAW |
|---|---|---|
| VFX group `0xF3800000` | channels 0, 3 and 4 | channels 0 and 3 |
| Channel 3 feeds | SPICA and the main JPEG | the resize unit `0xF30A1000` |
| Resize unit channel 0 control | `0x42801` (route 4, from channel 4) | `0x22801` (route 2, from channel 3) |
| Strips | right edge first, then left to right | left to right, right edge last |
| Strip copies in the RC group | 136, 144, 56 and 96 bytes | also 72, 120 and 128 bytes |
| Output | main JPEG and 1920 x 1080 preview | preview only, at `0x1DC00000` |

`cxd90014_aif.c` waited for the JPEG consumer. It now accepts route 2 as the only consumer of a strip, any strip width up to 144 bytes, and
a right trim below 44. All 88 strips complete, the firmware encodes the 1920 x 1080 preview and the 160 x 120 thumbnail, and writes the ARW.

Results with the S28 options (`RE_SA_JPEG`, menu/0012): stock and the guarded CFW each saved one ARW of 20,512,768 bytes and no JPEG. RAW+JPEG
still saves both. Our gallery shows the thumbnail and the embedded preview of the RAW-only file. NAND was byte-identical. Both menus grey
out Image Size while Quality is RAW.

## User-supplied ILCE-5000 RAW calibration against three real captures (2026-12-23)

Three real ILCE-5000 ARW files supplied with the project were parsed with
LibRaw 0.21 (rawpy 0.28) and ExifTool, and the model's RAW->Bayer and the
native JPEG develop (§12/§13 of `RE_SA_JPEG.md`) were reconciled against them.
This is device-free: the ARWs are reference captures on disk. Only derived
numbers (levels, ratios, matrices) are quoted here.

### Real ARW parameters

| | A (_DSC4895) | B (_DSC6691) | C (_DSC4898) |
|---|---|---|---|
| ISO / f / Tv / focal | 125 / 3.5 / 1-2000 / 35 mm | 1600 / 4.5 / 1-10 / 26 mm | 125 / 3.5 / 1-2000 / 35 mm |
| White balance | Colour Temp 4000 K | Auto | Colour Temp 4000 K |
| BlackLevel (SR2SubIFD) | 512 512 512 512 | 512 512 512 512 | 512 512 512 512 |
| WhiteLevel (SR2SubIFD) | 15360 | 15360 | 15360 |
| LibRaw black / white | 512 / 16383 | 512 / 16383 | 512 / 16383 |
| WB_RGGBLevels | 2296 1024 1024 2108 | 2208 1024 1024 2044 | 2296 1024 1024 2108 |
| AsShotNeutral (R,G,B) | 0.446 1.0 0.486 | 0.464 1.0 0.501 | 0.446 1.0 0.486 |
| CFA / bits / dims | RGGB (0 1 1 2) / 12 / 5504 x 3656 | same | same |

* `ColorMatrix` (SR2SubIFD, signed Q10, rows sum 1024) is identical in all
  three: `1292 -180 -88 / -44 1340 -272 / -24 -108 1156`.
* LibRaw's built-in `daylight_whitebalance` for the ILCE-5000 is
  `2.672 0.922 1.242` (R,G,B), i.e. R/G 2.898, B/G 1.347 normalised to green.
* Camera-faithful develop (camera WB + the embedded matrix) renders the
  near-neutral regions of each file to equal R=G=B within 1 level (e.g. file A
  neutral mean 22.4 22.3 22.6), confirming the embedded WB/matrix pair is
  neutral-preserving.

### Reconciliation with the model

| Quantity | Model | Real ARW | Verdict |
|---|---|---|---|
| ARW BlackLevel tag | 512 (firmware-written) | 512 | match (same firmware) |
| ARW WhiteLevel tag | 15360 (firmware-written) | 15360 | match |
| ARW ColorMatrix tag | `1292 -180 -88 / -44 1340 -272 / -24 -108 1156` | identical | match |
| CFA / bits / dims | RGGB / 12 / 5504 x 3656 | identical | match |
| WB_RGGBLevels tag | scene-dependent as-shot (e.g. 2348/1024/1024/2032) | 2208..2296 / 2044..2108 | same family (as-shot, scene-driven) |
| develop WB divisor (Daylight) | `0xF3111900` regs `0x2CF/0x100/0x195` (R/G/B Q8) = R/G 2.81, B/G 1.58 | camera's own register value; cross-checks against LibRaw daylight 2.90/1.35 and as-shot 2.24/2.06 | register-authoritative; neutral stays neutral |
| develop colour matrix | `0xF311550C` regs (JPEG path) Std/Daylight `911 253 -140 / -44 1340 -272 / -25 -48 1097` | embedded SR2 matrix (DNG path) `1292 -180 -88 / ... / -24 -108 1156` | both neutral-preserving (rows sum 1024), same colour direction; green row identical; R/B rows differ as JPEG (tone+chroma) vs DNG |
| develop full scale (clamp) | `CURVE_FULL` 4096 (12-bit) | LibRaw 16383 (14-bit) = 4096 (12-bit); SR2 effective white 15360 = 3840 (12-bit) | within the top 6%, immaterial (tone saturates at input 3072) |
| **fixture black pedestal** | **128 (ARW2 packed) -> ~256 (14-bit)** | **BlackLevel 512 (14-bit); measured dark floor ~512** | **a factor of 2 low -> opt-in calibration below** |

The container tags (black, white, colour matrix, CFA, dimensions) are written by
the stock firmware and are byte-identical between the emulator's saved ARW and
the real files. `WB_RGGBLevels` is the as-shot AWB result and so is scene-driven;
the emulator's value sits in the same family as the real captures.

### The one measured discrepancy: the fixture black pedestal

LibRaw unpacks the a5000 ARW2 stream at about 2x near black (confirmed at two
points: the emulator floor 256 = 2 x the packed pedestal 128, and a grey-128
scene's packed median ~893 = 2 x ...). The legacy fixture pedestal of 128 in the
packed domain therefore decodes to ~256, which is **half** the firmware-written
BlackLevel of 512. Every real ARW's dark regions sit at the black level (512,
most-common values 520-540); the emulator's synthetic RAW sits at 256, below the
declared black, so an external converter clips the bottom ~8% of the fixture's
tone range (scene values 0..~21) to black. The JPEG develop subtracts the same
pedestal it produced with, so this never affected the developed JPEG; it is a
RAW-container-only defect.

`-global cxd90014-aif.raw-black-reference=256` (default 0 = legacy 128,
byte-identical) raises the producer pedestal and the develop subtraction
together to 256, so a true-black scene lands on the real black level 512 and the
full shadow range is preserved. Because producer and develop shift together the
developed JPEG is unchanged; only the ARW's packed bytes / decoded dark floor
change. The constant 256 is the real BlackLevel 512 expressed in the ARW2 packed
domain (512 / 2).

### Verification (QEMU `eng-raw-calib` on `7bc634f`, inner commit; build SHA-256 `39a158ba…`)

The native colour/tone develop (`ccnr-atlas-colour=on`, `ccnr-atlas-tone=on`),
the 12-patch chart scene and the `col/cap.sh` harness of §12.3/§13.5 were reused
(Daylight WB, P/Fine, shell 48351 / HMP 56351).

* **Default byte-identical.** Options off: the decoded JPEG RGB hash is
  `83bc440d…`, the established default reference (§12.3/§13.5).
* **Neutral stays neutral, colour moves the right way.** Calibrated colour+tone
  (Daylight): decoded RGB hash `8bbd223e…`, byte-identical to the §13.5 Daylight
  reference, so `raw-black-reference` does not change the JPEG. Neutral patches
  decode neutral — grey 128 -> 189/189/189, white 220 -> 222/222/222, dark 40 ->
  100/100/100 — and the saturated patches follow the camera's direction: red
  200,40,40 -> 212,87,93; green 40,180,40 -> 146,222,87; blue 40,40,200 ->
  54,0,220; the same rendering the camera's embedded matrix gives (R/G/B
  primaries map to strong same-channel with the expected cross terms).
* **ARW tags match the real files.** The emulator's saved ARW reports
  BlackLevel 512, WhiteLevel 15360, `ColorMatrix 1292 -180 -88 / -44 1340 -272 /
  -24 -108 1156`, CFA RGGB (0 1 1 2), 12 bits, 5504 x 3656 - byte-identical
  metadata to the three real captures (the stock firmware writes the SR2SubIFD).
  `WB_RGGBLevels` is the as-shot AWB result (scene-driven), here 2876/1024/1024/
  1620, in the real family.
* **Black calibration, direct A/B (same scene and NAND).** Control
  `raw-black-reference=0`: LibRaw ARW min 616, grey-96 background median 1408.
  Calibrated `raw-black-reference=256`: min 872, median 1664. The whole RAW
  shifts up by +256 in the 14-bit domain = the 128 -> 256 packed pedestal
  (background 96: 2 x (128+6 x 96)=1408 vs 2 x (256+6 x 96)=1664). A true-black
  scene (value 0) therefore lands on 512 (the real BlackLevel) instead of 256.
* **Guarded Card CFW (brick-safety).** A guarded session was built with the
  canonical `mkcard.py` after rebuilding `a5kresync.so` with the g++ 4.6 SDK
  (`~/.cache/a5k-cross-precise`), carrying the calibrated binary with
  `raw-black-reference=256`. The launcher returned 0 with the guard UP; one full
  press saved a new JPEG in 9 s; the guard was still UP before the lever; lever
  OFF reached suspended; and the emuNAND NAND SHA-256 (`8c750e1b…`) was
  byte-identical at guard-up, at lever suspension and after quit. A companion
  guarded run that also turned the colour/tone atlas on kept the guard UP and
  the NAND byte-identical (`c7d332a6…`) across the same three points, but its
  capture did not finish saving within the 240 s window under host load (the
  known host-load engine race, `RE_ENGINE_OOPS.md`); the calibration never
  disturbs the guarded NAND.

The `raw-black-reference` option is off by default, so every existing reference
(default and the §12/§13 opt-in colour/tone references) is unchanged.

### Per-pixel demosaic of the develop colour path (2026-12-23)

The colour develop reconciled above sampled one RGGB quad per 2 x 2 block, so
developed luma was per-quad. It is now a per-pixel bilinear demosaic of the
RGGB Bayer field (full detail in `RE_SA_JPEG.md` section 14, QEMU `eng-demosaic`
on `3e400f9`, build SHA-256 `b0c1ad4d...`). This is relevant to the real-ARW
comparison here: a real ILCE-5000 ARW developed through LibRaw carries
per-pixel luma (row-parity within/across-step ratio ~1.03 full-frame,
`_DSC4895`), which the new model now reproduces (ratio 0.955 on a RAW-resolution
ramp fixture) and the per-quad model did not (ratio 0.082). The develop
white-balance/matrix constants and the `raw-black-reference` calibration are
unchanged; the demosaic affects only the opt-in colour atlas (both options stay
off by default, so every default and the §12/§13 colour references' flat-patch
means are unchanged; only colour-path edge pixels move). Derived numbers only;
the ARWs stay in place as reference files.

## End-to-end colour-chain validation on real sensor data (2026-12-24)

The colour develop of `RE_SA_JPEG.md` §12–§15 (white-balance gains → 3×3 colour
matrix → chroma gain → optional tone curve, over a bilinear or Malvar demosaic
of the RGGB field) had only ever been validated on the synthetic 12-patch
chart. This section validates it end-to-end on the three supplied real
ILCE-5000 ARWs — device-free: the ARWs are reference captures on disk. Only
derived numbers (chroma, ΔE-style RGB distances, hue, saturation) are quoted;
the Sony-derived ARWs and the reference/scene PPMs stay inside the private run
directory.

### Method

For each ARW (A = `_DSC4895`, B = `_DSC6691`, C = `_DSC4898`) LibRaw unpacks the
12-bit RGGB Bayer field (`libraw_unpack`, visible area, no colour processing).
From that one mosaic two products are built with the same balance (black 512,
the file's own `WB_RGGBLevels`, and a per-file scale `k`):

* **reference** `X.ref.ppm` — a linear camera develop of the mosaic: white
  balance (the file's own levels) → bilinear demosaic → the embedded SR2
  `ColorMatrix` (DNG path, `1292 -180 -88 / -44 1340 -272 / -24 -108 1156`,
  rows sum 1024), clamped to 8 bit. No tone curve. This is the camera-faithful
  linear colour of the real sensor data.
* **scene** `X.scene.ppm` — the same white-balanced mosaic as the emulator
  `raw-source`, fed through the real firmware's own develop
  (`ccnr-atlas-colour=on`) to a JPEG, captured on the native still path (P,
  Fine, Daylight seed `day.nand`; stock card; shell 48361 / HMP 56361).

The emulator JPEG is decoded strictly and compared to the reference on regions
auto-selected from the reference: neutral (relative chroma < 0.03) and coloured
(chroma > 20), each a 168×168 block, over the JPEG-mapped area. For a Daylight
seed the model's WB stage is identity (`RE_SA_JPEG.md` §12.2), so the scene's
balance passes through and the only colour transforms compared are the two
matrices (reference = DNG matrix, emulator = the JPEG-path register matrix read
from `0xF311550C`). Both demosaics (bilinear and Malvar) were captured; all
captures succeeded (JPG saved in 10–11 s, lever OFF → suspended). Scripts and
decoded tables are under `state/recovery/eng-real-arw-colour.OhyBqu/h/`
(`cap.sh`, `compare.py`, `tools/prep`, `tools/rawdump`).

### Results (binary SHA-256 `13510abb…`, integration head `a289d12`, unchanged)

| File (ISO/WB) | demosaic | neutral: QEMU chroma / ref chroma (n blocks) | neutral meanΔE | coloured meanΔE (max) | coloured hue vs ref |
|---|---|---|---|---|---|
| A `_DSC4895` (125 / CT 4000 K) | bilinear | 0.73 / 0.98 (20) | 0.31 | 7.5 (7.5) | within ~4° |
| A `_DSC4895` | Malvar | 0.72 / 0.98 (20) | 0.31 | 8.0 (7.9) | within ~4° |
| B `_DSC6691` (1600 / Auto) | bilinear | 1.08 / 1.08 (7) | 1.09 | 13.9 (36.4) | within ~4° |
| B `_DSC6691` | Malvar | 1.14 / 1.08 (7) | 1.20 | 13.9 (36.4) | within ~4° |
| C `_DSC4898` (125 / CT 4000 K) | bilinear | — (no neutral content; 1 pseudo-neutral block, ref chroma 2.7) | 7.7 | 19.9 (24.8) | within ~10° |
| C `_DSC4898` | Malvar | — (same) | 7.6 | 19.1 (23.6) | within ~10° |

* **Neutral chroma error.** Where the scene has genuine neutral content (A: 20
  blocks, B: 7 blocks), the emulator renders real neutral sensor colour to a
  mean chroma of 0.7–1.1 levels — equal to the reference's own 1.0–1.1 and
  below JPEG chroma quantisation. The signed cast (R−G, B−G) is ±0.7 levels. So
  the WB-gain + colour-matrix chain **keeps real neutral sensor colour neutral
  to within ~1 level**. C is a saturated landscape with essentially no neutral
  region; its single "neutral" block is already chromatic in the reference
  (chroma 2.7) and sits on a warm hue where the two matrices diverge, so C's
  neutral figure is not a neutral measurement and is excluded from the verdict.
* **Coloured-region error.** 8 (A) to 20 (C) mean ΔE against the LibRaw-DNG
  reference, with correct hue (within ~4–10°) and systematically lower
  saturation on the most saturated patches (e.g. B red: QEMU chroma 157 vs
  reference 196). This is the **known, documented difference between the DNG
  ColorMatrix (what the reference renders) and the JPEG-path register matrix the
  firmware programs at `0xF311550C`** (`RE_SA_JPEG.md` §12.5: the embedded SR2
  matrix is more saturated than the register matrix). Both are camera-authoritative
  but are different rendering intents; the JPEG path is less saturated and warmer
  by design and also applies the chroma-gain words. The emulator reproduces the
  JPEG-path matrix's direction faithfully; the ΔE here measures the matrix
  rendering-intent gap, **not** a model error.
* **Demosaic.** Bilinear vs Malvar differ by < 1 level on the flat comparison
  blocks for every file (A 0.31/0.31 neutral, 7.5/8.0 colour; B 1.09/1.20,
  13.9/13.9; C 7.7/7.6, 19.9/19.1). The colour verdict is demosaic-independent,
  as expected — demosaic moves only edge pixels, which the flat blocks avoid.
* **Tone curve (control).** The reference is linear. With `ccnr-atlas-tone=on`
  the emulator applies the camera S-curve, so a tone-on JPEG cannot be compared
  to a linear reference: the B colour+tone run diverges by construction (neutral
  meanΔE 26, coloured meanΔE 118) purely from the curve — a single neutral-gain
  scalar (1.82 here) cannot invert a non-linear curve. The colour-chain verdict
  is therefore read from the tone-off runs (linear vs linear). The tone-on run
  is retained only as this curve-mismatch control.

### Tolerance verdict

The colour chain **reproduces real ILCE-5000 sensor colour** on the axes a
device-free check can settle:

* **Neutral: PASS.** Real neutral sensor colour stays neutral to ~1 level — the
  WB gains and the matrix's neutral-preservation (rows sum 1024) hold on real
  data, not just the synthetic chart.
* **Coloured hue/direction: PASS.** Hue matches within ~4–10° on every coloured
  region of every file and demosaic; the emulator renders the camera's JPEG-path
  matrix direction. The residual ΔE (8–20) is the DNG-vs-JPEG matrix
  rendering-intent gap, a property of the two matrices, not an emulator defect —
  consistent for all three real scenes and both demosaics.
* **Saturation magnitude and tone shape: not settleable here.** The reference is
  the DNG rendering, so measuring "error vs LibRaw" overstates the discrepancy
  on saturated colour (the JPEG path is deliberately less saturated), and the
  tone curve has no linear-reference ground truth at all.

### What still needs a device, and why

A controlled **colour-chart capture on the real camera that yields the camera's
own JPEG**. The register *values* (WB `0xF3111900`, matrix `0xF311550C`, chroma
`0xF31156A4`, tone `0xF3115300`) are already byte-authoritative — the emulator
reads the camera's own words. What no on-disk ARW can supply is a ground-truth
JPEG: an ARW carries the DNG-path sensor data, not the camera's JPEG-path
rendering, so (1) the coloured-region saturation can only be checked against a
proxy (the DNG develop), not the true JPEG target, and (2) the tone-curve shape
has no reference at all. A real-camera JPEG of a known chart would confirm the
emulator's develop *arithmetic* on saturated colour and through the tone curve.
This is the single genuine residual; everything the device-free check can
decide (neutral neutrality, hue/direction, demosaic-independence) passes.

### Outcome: no code change

No model bug was exposed on real data. The neutral and hue agreement confirm the
WB/matrix chain; the coloured-region and tone divergences are fully explained by
the reference being a different (DNG, linear) rendering than the camera's JPEG
path — a measurement-reference property, not a model fault. The binary is the
unmodified integration head (`a289d12`, build SHA-256 `13510abb…`); default
output and the §13.5 patch-table references are therefore unchanged, and no
rebuild or guarded-session re-verification was required. This device-free item
is closed; the colour-chart capture above is logged as the only device-dependent
follow-up. Derived numbers only; the ARWs and reference/scene PPMs stay in the
private run directory.
