# The capture sequencer and its trigger (av-cam, fw 1.10)

Scope: **what starts a still capture** in the av-cam engine, decoded statically so the emulator can drive one
**deterministically** instead of relying on the non-deterministic lever-off (see `imaging/0011` §6.1 and
`RE_CAPTURE_COMPLETION` §0 for the downstream develop/OPD path this unblocks). Addresses are av-cam.bin VAs
(load 0x43541000, Thumb); decompiled in `avcam_proj_D` (scratch `avcam_captrig.txt`, `avcam_capkick.txt`,
`avcam_capcallers.txt`). `[?]` = not proven.

---

## 0. Summary

| Question | Answer |
|---|---|
| What object drives capture | A small **section handle** `h`. `FUN_43a59c60(h) = *h` = the big av-cam context `ctx` (the one carrying `+0x1c0`/`+0x1c8`/`+0x4a00`/`+0x4964`/`+0x5341`). `*(u32*)(h+0x1c)` = **CapSeqID** (`FUN_43a6cb2c` get, `FUN_43a6cb36` set). `*(u8*)(h+0x23)` = **phase** (`FUN_43a6eafc`). |
| How a capture advances | **Two-level state machine.** `CapSeqID` indexes the **17-entry Stage fn-ptr table `0x43ec1f68`** (`FUN_437c7038(id) = table[id]`, `id < 0x11`) → a **stage handler** (e.g. `FUN_43a8a30a`, `FUN_43a89e64`). `phase` is a `switch` **inside** that handler selecting the sub-step. Sections **self-chain**: a handler's sub-step returns the next phase and, when the handler itself changes, **sends an async message** (`FUN_437c7674 → FUN_438948b4`) to the stage task; same-handler steps commit inline (`FUN_437c74d0`, which bumps `CapSeqID` via `FUN_437c736c` and, at section **4**, finalises with `FUN_43a6cbe6`). |
| Where EnterCap actually fires | In `FUN_43a8a30a` **phase == 0** (the `case 0: break;` falls through to the block at `0x437d0c2a..`). There: EnterCap `FUN_436f94a0()` is called **iff `FUN_436f9494() == 0`** (`0x437d0ca2 cbnz` not taken). `FUN_436f9494` returns a global flag byte `*(DAT_436f949c+6)`; EnterCap sets a companion flag `*(DAT_436f94c4+..)=1`. |
| CORRECTION to `imaging/0011` §6.1 | The prior reading "**EnterCap fires iff `ctx+0x4a00 != 0`**" was a **misread**. `ctx+0x4a00` gates only a **spin-wait** (`if (ctx+0x4a00!=0) while (FUN_436faef4(0x1b)) sleep(100ms)`) that runs *before* EnterCap; the sibling `if (ctx+0x4a00 != 7)` later guards the post-capture RAW setup. EnterCap's own gate is **phase==0 ∧ `FUN_436f9494()==0`**. The §6.1 observation that the `0x437d0c72` block "is never reached in live view" is consistent: **the capture stage task is never dispatched with phase 0 during monitoring** — i.e. no capture job exists until a command creates one. |
| The real trigger | **A command/message that creates the capture job and enqueues its first stage.** The engine does not poll for "should I capture"; monitoring simply runs no capture stage. Lever-off and shutter both resolve to such a command (lever-off via the AVIO/SDCom path, `imaging/0011` §6.1). Reproducing capture = **reproduce that command**, not poke `phase`/`ctx+0x4a00`. The command is identified at the SDCom layer — **`TakePicture 0x1008`** (flow `AutoFocus 0x1006 → TakePicture 0x1008 → StopTakePicture 0x1027`, `sdcom/0002`/`0003`); the emulator's deterministic trigger is to inject `0x1008` rather than rely on lever-off (§3.1). |

---

## 1. The two-level state machine

### 1.1 Handle and context
```
h              : section handle (the stage task's work item)
*h             = ctx           (big av-cam context, FUN_43a59c60)
*(u32*)(h+0x1c)= CapSeqID      (section id; get FUN_43a6cb2c, set FUN_43a6cb36)
*(u8 *)(h+0x23)= phase         (sub-state; get FUN_43a6eafc)
```
`FUN_437c7038(id)` returns `table[id]` from the **17-entry table `0x43ec1f68`** (slot ptr `0x43ee1ac8`;
entry[4] descriptor `0x43dc1630` = section 4 = **CapInit1st**). The table is read indirectly
(`FUN_437c7038`), so the stage handlers (`FUN_43a8a30a`, `FUN_43a89e64`, …) have **no direct xref** — they are
invoked only through it.

### 1.2 Section advance (`FUN_437c7674`, `FUN_437c74d0`)
`FUN_437c7674(h, retry)`:
* `cur = table[CapSeqID]`; bump to next (`FUN_43a6cb30`); `nxt = table[nextSeqID]`.
* if `cur != nxt` (the stage **handler** changes): build a message (`FUN_437c3590` + `FUN_43a6ccc2`) and
  **`FUN_438948b4`** it to the stage task → the next stage runs asynchronously; return its result.
* else (same handler): `FUN_437c74d0(h)` inline, return 1.

`FUN_437c74d0(h)` = section-commit: `FUN_437c736c` writes the new `CapSeqID`, `FUN_43a6c240`/`FUN_43a6cb24`
update the handle, re-reads `table[]`; if the section just committed is **`CapSeqID == 4`** it calls
`FUN_43a6cbe6` (CapInit1st finalise) — the log-confirmed "section 4 = CapInit1st" hinge.

### 1.3 Two stage handlers seen
* **`FUN_43a8a30a`** — `switch(phase)`: `case 2` = AE/metering prep, `case 3` = AF, `case 4` = **CapInit1st**
  (`FUN_437c7674`, returns 2/3), `case 0` = **the EnterCap block** (§2). Returns the next phase (0/1/2/3/5).
* **`FUN_43a89e64`** — `switch(phase)`: a parallel drive sequence (`case 1`/`case 8` call the capture entry
  `FUN_437ccfe8`; `case 4` is the per-frame capture drive writing `ctx+0x51d8/0x51e0/0x51e4`, burst counters).
  `FUN_43a6ffd2` sets `CapSeqID = 0x10` and `ctx+0x4e5d = 1` (a terminal/abort section) `[?]`.

So **CapSeqID picks the handler, phase picks the sub-step**; a capture is a walk CapSeqID 0→…→4→… with phase
cycling inside each.

### 1.4 Handle/record creation (mid-pipeline, not the trigger)
* **`FUN_437e36fc(parent_h, rec)`** = handle **clone**: allocates a new handle (`FUN_43a72bb0`) and copies the
  parent handle's fields `+0x04..+0x3c` (including CapSeqID `+0x1c`→`[7]`, phase `+0x23`, `+0x20`→`[8]`); on
  failure logs "…" and `FUN_43893f98(3,0,2,0xb4)`. Used to spawn per-frame child captures (burst).
* **`FUN_438513ec`** (a section handler) spawns a **record child** with **CapSeqID = 9**: `ctx =
  FUN_43a59c60(h)`, `FUN_43a59f86(ctx,0x122)`, `rec = FUN_437597e8(stk, ctx)` (per-shot record allocator —
  this `rec` is the `0x9caafe00` object of §1's oops), sets `rec+0x624 = 1`, `rec+0x4a27 = 1`, then
  `child = FUN_437e36fc(h, rec)`, `FUN_43a6cb36(child, 9)`, `FUN_437c7754(child, 1)`. So **CapSeqID 9 = the
  record/develop section** (parallel to `FUN_43a89e64` case 2, which also sets CapSeqID 9).
* These are **downstream of the trigger** — they run once a capture job already exists. The record allocator
  `FUN_437597e8` and its callers are the bridge toward the command; see §3.

---

## 2. The EnterCap block (`FUN_43a8a30a`, phase 0)

Reached only when the stage task runs this handle with `phase == 0`:
```
ctx = *h;  FUN_43a59f86(ctx, 0);  FUN_43a5ab18(stk);  FUN_43893f98(4,0,0,0);
if (FUN_43a59f38(ctx) == 1) { ... release ctx+0x60c job ...; return 0; }   // AE-locked branch
ctx+0x5360 = FUN_437569b8();
if (ctx+0x4a00 != 0)                                   // *** spin-wait only ***
    while (FUN_436faef4(0x1b)) { sleep(100ms); log; }  // wait resource 0x1B free
iVar3 = FUN_436f95e4();  FUN_436f957c();
if (FUN_436f9494() == 0)   FUN_436f94a0();              // *** EnterCap ***  (0x437d0ca4)
FUN_437d4768(ctx);
if (ctx+0x1c0 == 0 || ctx+0x1c8 == 0x17) { ... FUN_4376f770(); ... phase=1 (437d0cee) }
else { ... phase = 0/1/2 ... }
FUN_43a70e24(h, phase);
if (ctx+0x4a00 != 7) {   // *** sibling guard: post-capture RAW setup ***
    FUN_43756dec(ctx, stk); ...; FUN_43a46b4c(...); copies 5 bytes into *(local+0x23..0x27) ...
}
```
* **EnterCap gate** = `phase==0` **and** `FUN_436f9494()==0`. The gate flag is a **software one-shot byte**,
  not a hardware register: `FUN_436f94a0` (EnterCap) sets the byte at **`0x43E5B9C7`** (= PIC `0x76bb1d +
  0x436f94aa`) to 1, and `FUN_436f9494` reads a byte at the **same ~`0x43E5B9xx` object + 6** (PIC, exact
  reader address not re-formed by the decompiler). So EnterCap is a strict guarded one-shot: it fires once,
  sets the flag, and will not re-fire until the flag is reset (capture completion / mode change). Both also
  test `*(status+0xa7)` (the capture-status object, sign bit / `0x40`). **Consequence for the emulator:** the
  gate is *firmware* state, so capture cannot be triggered by satisfying a hardware model — it is **not a HW
  gap**; the trigger must come from the command that drives this state machine (§3).
* `ctx+0x4a00`: **not** the EnterCap gate. `!=0` → spin-wait for resource 0x1B (`FUN_436faef4(0x1b)`:
  queries service `0xd00c` for resource `0x1b` busy). `!=7` → run the post-capture RAW/metadata setup.
* `ctx+0x1c0` (1st/retry), `ctx+0x1c8` (shoot-mode; `0x17`, `3`, `0x1c`, `9` special-cased) steer which phase
  is returned next — these match the gates `imaging/0011` §6.1 found on the big ctx.

---

## 3. What is still open (the trigger source)

The sequencer above is **downstream of the decision to capture**. Nothing here polls an input; the stage task
simply has no phase-0 capture handle to run until **something enqueues one**. The open question is therefore
**one level up**: which command (message ID + sender task) creates the capture handle and sends the first
stage message on a shutter press / lever-off. Candidates to chase next `[?]`:
* the **AVIO/SDCom command dispatch** that the power-lever and shutter resolve to (`imaging/0011` §6.1: "power
  lever OFF arrives as an AVIO/SDCom command");
* the senders of the first `FUN_438948b4` stage message with a capture `CapSeqID` — i.e. callers above
  `FUN_437ccfe8`/`FUN_437c77e0` that run on the shutter/lever event.

Once that command is identified, the emulator can **inject it** (a5kshell/SDCom message, or an `a5ktrace`
`wblock`/`ctxpoke` that posts the stage message) to make capture **deterministic**, which in turn lets the
develop pipeline (and the capture-develop DCV/NR `CalcParam`, `imaging/0011` §6.1) be observed on demand
instead of once per several runs.

**Dead ends already ruled out (2026-12-09), so the next session need not repeat them:**
* **`FUN_437ccfe8` is not the trigger** — it has ~170 callers, the whole `0x43a86xxx–0x43a8bxxx` family of
  tiny generated per-section handlers; it is the **common tail** ("advance to the next section") of every
  stage, not a top-level entry. Likewise `FUN_437c77e0` (section send) and `FUN_43a89e64` (drive handler) are
  reached only indirectly through the Stage table, so they have **no direct caller** to climb.
* **Log-string backtrace does not reach the sequencer** — the capture sequencer logs through the PIC scheme
  (`FUN_43894848(litpool+off, …)`, 0 materialised string xrefs), so a defined-string search for
  `EnterCap`/`CapReq`/`CapSeq`/`Release`/`S2` returns only **media-codec RTTI strings** (`McAvcDec*`,
  `McAvcEnc*`), never the capture path.
* **Conclusion:** the trigger is genuinely **outside this sequencer**, in the task that receives the capture
  **command/message** and posts the first `FUN_438948b4` stage message. Reach it from the **input side**: the
  shutter/lever event → SDCom/AVIO command dispatch (a cross-boundary path, `im.elf`/SDCom ↔ av-cam), then the
  av-cam command handler that creates the stage handle. That handler, not the sequencer, is the next target.
* **Precise next anchor:** climb from **`FUN_437597e8`** (the per-shot record allocator, `rec = 0x9caafe00`)
  — its non-sequencer caller is the command handler that decides to capture — and/or locate the **AVIO
  command-ID → handler table** (distinct from the 17-entry Stage table `0x43ec1f68`) that the shutter/lever
  SDCom command indexes. Injecting that command (or forcing its handler) is the deterministic trigger.

### 3.1 The trigger command is known at the SDCom layer — `TakePicture 0x1008`

The command that starts a still capture is already catalogued in the **SDCom** RE (`sdcom/0002` message
catalog, `sdcom/0003` §5, observed on a real device): the app-level shooting flow is
**`AutoFocus 0x1006` → `TakePicture 0x1008` → `StopTakePicture 0x1027`** (CameraEx group `0x100B~0x103E`),
with the lower-level **CameraSequence** group `0x0120~0x012A` (`CamseqSetRawCapture`, `StoreImage`,
`SetReleaseLock`, `StartPreview 0x124`, …) underneath. So the sequencer decoded above is **downstream of
SDCom `0x1008`**: `im.elf` CommandProcessorCamera receives `0x1008`, calls the engine capture API, which
creates the stage handle and posts its first stage message into exactly the `CapSeqID×phase` machine of §1.

**Deterministic trigger for the emulator (preferred over lever-off):** inject **`TakePicture 0x1008`** over
the SDCom control channel (the emulator's control path, CLAUDE.md §4) instead of relying on the
non-deterministic lever-off. The prior shutter attempts (`imaging/0011` §6.1) failed on preconditions
(`lens=ekit` absent, no SD, "Release w/o Lens" default), not on the command — so with lens + SD + release
enabled, `0x1008` is the clean path to a repeatable capture, which unblocks observing the capture-develop
DCV/NR `CalcParam` on demand. The only remaining static gap is the `im.elf`/engine glue from the `0x1008`
handler to the first `FUN_438948b4` stage message (a cross-boundary step); the **command itself is
identified**, so the sequencer side of this document is complete.

### 3.2 Live re-verification (emulator, 2026-12-09) — the sequencer is present and idle, waiting for the command
`a5ktrace fn=` probes on the sequencer entry points during a full `lens=ekit` live-view boot (same working
recipe as `imaging/0011` §3.2: `-d plugin -D`, pre-loaded probe file) measured, after the engine was
confirmed live (the SHD sanity probe `0x4387c298` fired 5×):

| probe | PC | hits in live view |
|---|---|---|
| `EnterCap` `FUN_436f94a0` | `0x436f94a0` | **0** |
| stage dispatch `FUN_437c7038` | `0x437c7038` | **0** |
| stage handler case-0 `FUN_43a8a30a` | `0x43a8a30a` | **0** |
| `GetCapSeqID` `FUN_43a6cb2c` | `0x43a6cb2c` | 1 (init-time query) |

So in live view the **capture state machine never advances** — `EnterCap`, the stage-table dispatch and the
stage handlers are all silent; only a single init-time `GetCapSeqID`. This **runtime-confirms §0/§3**: capture
is not spontaneous and not a HW gap — the machinery is built and parked, waiting for the external command to
post the first stage message. It also pins a **live anchor**: `GetCapSeqID` returned handle `r0 = 0x43dd3414`
(so `CapSeqID = *(u32*)0x43dd3430`), usable by a future `ctxpoke`/`wblock` experiment that pokes `CapSeqID`
and posts the stage message directly, as an alternative to full SDCom `0x1008` injection. **Re-check verdict:
"capture cannot be driven" is confirmed still-open, but narrowed to a single missing input (the trigger
command / an equivalent state poke), with the sequencer proven intact and idle at runtime — not a model gap.**

### 3.3 Static glue-hunt re-checked and bounded (2026-12-09)
Re-tested whether the first-stage post can be reached statically on the av-cam side. It cannot, and the reason
is now pinned: the section-chain poster `FUN_437c7674` has only two callers — a stage handler and
**`FUN_437ccfe8`**, which is the **generic "advance to next section" tail** called by ~166 sites, essentially
every generated stage handler (`0x43a8xxxx`). Its body is just `get-ctx → FUN_437c7674(h,0) → on-fail log
CapSeqID`; it is not a capture entry. So the **first** stage message (idle → first capture stage) is not
posted from within this cluster — it is posted by the **command-receive / OSAL task** when it first sets
`CapSeqID` (`FUN_43a6cb36`) and posts, which is exactly the im.elf↔av-cam boundary a manual Thumb trace across
OSAL queues "cannot practically reach" (`RE_CAPTURE_COMPLETION` §…). **Verdict:** more static digging on the
av-cam side is a dead-end by construction; the practical trigger is the **runtime poke** — set `CapSeqID`
at the live handle (`*(u32*)0x43dd3430`, §3.2) with an `a5ktrace ctxpoke`/`wblock` and let the idle sequencer
pick up the first capture stage, or inject SDCom `0x1008` upstream. The static side of this question is now
closed with that conclusion.

**Second static dead-end confirmed — the Stage table is `.bss` (runtime-populated).** The 17-entry Stage
table `0x43ec1f68` does **not** hold bare handler pointers; each slot points at a **stage descriptor** in the
`0x43dc1xxx`/`0x43dc4xxx` region (so `CapSeqID → descriptor → handler`, correcting the earlier "table of
fn-ptrs" shorthand). In the ROM image **every one of those descriptors reads all-zero** — they live in `.bss`
and are **filled in at engine init at runtime**. So the id→EnterCap-handler mapping, and the capture-start
`CapSeqID` value, **cannot be read statically at all**; they must be dumped from the live VM (`0x43ec1f68`
and the descriptors it points to, once booted). This makes the whole trigger question **inherently a runtime
task**: both static routes — the OSAL command boundary and now the `.bss` stage table — dead-end by
construction. The concrete runtime recipe: boot → read `0x43ec1f68[0..0x10]` and each descriptor's handler
word → find the id whose handler is `FUN_43a8a30a` (EnterCap) → `ctxpoke` `CapSeqID (*(u32*)0x43dd3430)` to
that id (or the id that precedes it so the pump advances into it) and watch the §3.2 probes fire.

**Correction / refinement:** the `.bss` conclusion above was too strong. The table slots `0x43ec1f68[id]`
*are* statically populated with descriptor pointers (id 1–3 → `0x43dc4b88`, id 4 → `0x43dc1630`,
id 0xa → `0x43dc1bdc`, id 0x10 → `0x43dc1600`, …); only the descriptor *bodies* are `.bss`. The descriptor
initialiser is **`FUN_437c78d4`** (static ROM code, found by write-xref to the slots): it walks all ~17
descriptors and binds each with the **same two common setup routines** `FUN_437c71b8(desc, a, b)` +
`FUN_439399d4(desc, u4, u3)` (where `a`,`b` come from `FUN_43a6cce6`/`FUN_43a6cd32`, set once) — i.e. it does
**not** store a per-id handler literal. So the per-stage handler (e.g. `FUN_43a8a30a` EnterCap) is reached
through the **descriptor + phase state machine**, not a flat `id → handler` slot. Net: the `id → EnterCap`
mapping is recoverable, but needs either (i) decoding the descriptor state machine (`FUN_437c71b8`/
`FUN_439399d4` + the phase switch) one more layer, or (ii) a quick **runtime** read of the live descriptors +
a `CapSeqID` sweep. Both are bounded; neither is a wall. This is the precise open edge of the trigger work.

### 3.4 Live descriptor/dispatch structure mapped (2026-12-09) — deeper than a flat table
Pursued the runtime route with a new `a5ktrace` option **`rdvaddr=ADDR:LEN`** (dump a fixed VA on each fn-probe
hit, read in the executing-CPU context so av-cam VAs translate; `tools/a5ktrace.c`). Probing the live SHD
function and dumping the descriptor region `0x43dc4af8` showed the dispatch is a **layered C++ state machine**,
not a flat `id → handler`:
* Each stage **descriptor** is a uniform 0x30-byte C++-style object: `+0 = shared vtable 0x43e8c068`,
  self-referential queue links at `+4/+0x14` (prev/next), aux pointers `0x43dc1720` and `0x43dc1c0c`, a
  trailing `1`. The whole `0x43dc4xxx` group is **identical** — the descriptors carry no per-stage handler in
  their body.
* The shared **vtable `0x43e8c068`** (static `.rodata`) is a grouped method table — blocks of
  `{fn, fn, 0, sub-table 0x43ec74xx}`, with `0x439398d5` as the default/no-op method, and members in the
  `0x437c…/0x43a6c…/0x43a71…/0x437d…/0x437e…` sequencer-helper families. The generated stage handlers
  (`0x43a8xxxx`, incl. EnterCap `0x43a8a30a`) are **not** direct entries here — they are reached through one
  more indirection (the `0x43ec74xx` sub-tables / the phase switch inside a dispatched method).
So the chain is `CapSeqID → descriptor → vtable 0x43e8c068 → method group → (sub-table/phase) → stage handler`.
**Status:** architecture + live structure mapped and a reusable read tool built, but the exact `id → EnterCap`
value is a deeper multi-layer decode than one pass; the two closes remain (decode the `0x43e8c068`/`0x43ec74xx`
method dispatch to the `0x43a8xxxx` handlers, **or** a runtime `CapSeqID` sweep 1..0x10 with the §3.2 EnterCap
probe armed — bounded, with crash/restart risk, emulator-safe). The `rdvaddr` tool makes the runtime close
cheap now.

### 3.5 Shutter-input path ruled out definitively (2026-12-09) — trigger is SDCom-only
A clean boot with the **full probe set pre-loaded before boot** (so probes attach during boot translation,
avoiding the §3.2 reload-timing caveat) settled whether the shutter GPIO can drive capture now that the prior
precondition gaps (lens, SD) are filled. Procedure: boot `lens=ekit` + SD, confirm the engine is live
(**`SHD CalcRateBase 0x4387c298` fired 8×** — engine streaming, probes attached), then drive the shutter via
HMP `sendkey` with **sustained holds**: `s 1500` (S1 half), `shift-s 3000` and `s-spc 3000` (S2 full, 3 s hold
— the "momentary tap" limitation of the 2026-12-08 attempt removed).

| probe | PC | hits |
|---|---|---|
| `SHD CalcRateBase` (engine-live sanity) | `0x4387c298` | **8** |
| `GetCapSeqID` | `0x43a6cb2c` | 1 (init query) |
| dev driver `FUN_437be460` | `0x437be460` | **0** |
| `EnterCap` `FUN_436f94a0` | `0x436f94a0` | **0** |
| DCV `FUN_43827924` / NR `FUN_4383a060` / AE `FUN_437791f4` / stage-handler `FUN_43a8a30a` | — | **0** |

**Verdict:** with the engine proven live and sustained S2 applied, the shutter input drives **nothing** in the
capture/develop machine — `EnterCap`, the develop driver and every `CalcParam` core stay silent. This
**definitively rules out the input/shutter path** as an emulator capture trigger: the GPIO shutter event is
not translated into the capture command in this build (the input→SDCom→engine glue is the break, not any
precondition fixable from the input side). Combined with §3.1/§3.2, the capture trigger is now proven to be
**strictly the SDCom `TakePicture 0x1008` command** — reachable only by injecting that command at the
`im.elf` CommandProcessorCamera layer (the userland side), not from av-cam or the input layer. That injection
(and the `0x1008`→engine-capture-API glue) is the single remaining item for #5; no further input-level
experiment is worth running.

### 3.6 The SDCom trigger is reachable in-emulator via route-b .so injection (2026-12-09)
Key enabler confirmed from the emulator boot architecture (`packages/emulator/README.md`): the QEMU machine
boots the **full stock stack** — `init → rootfs → 33 kernel modules → Android → LIRO starts av-cam.bin →
**im.elf** creates the input devices and GLES`. So **`im.elf` runs inside the emulator**, and the Track-B
route-(b) tooling (`a5kinject` ptrace loader + an in-process `.so`) can issue engine commands from inside it —
exactly the layer where `TakePicture 0x1008` originates. This upgrades #5 from "needs the untouched userland
side" to **"viable in-emulator path identified"**:
* **Mechanism** (from `tools/grpcmd_so.c`): a resident worker in `im.elf` calls
  `viewManagerIf::requestModelExecute("model/CAMERA", cmd, ParamList{pid=val})` (libObj `0x3948E0`) — the same
  enqueue path the mode dial uses (`model_set1(0x10, 0x12A, enum)`, `RE_MODE_DIAL`). A **capture payload** would
  call the analogous capture command instead of `0x10`, driving the engine's capture API → the `CapSeqID×phase`
  machine of §1. Injection is RAM-only / reboot-recoverable = brick-safe.
* **Remaining static gap** (the one §3.1 named): the exact **`model/CAMERA` command (or CameraEx `sendCommand`)
  for `TakePicture`** — i.e. what `im.elf` CommandProcessorCamera issues to the engine for `0x1008`. Finding it
  in the `im.elf`/libObj decompile is the next increment; once known, a `grpcmd`-style `.so` triggers a
  repeatable capture and unblocks the live DCV/NR/AE/WB `CalcParam` verification (the §6 "develop pass" —
  one capture live-verifies all four recovered cores at once).

So #5's path is now fully concrete end-to-end: **in-emulator `im.elf` → `requestModelExecute` capture cmd →
engine capture API → stage machine**; only the capture command id (an `im.elf` decompile) and the payload build
remain, no model/HW gap.

### 3.7 The capture-trigger recipe is fully recovered — SDCom send API pinned (2026-12-09)
The `im.elf`/library decompiles close the "last static gap" (the `0x1008`→engine glue): the capture command is
not a literal buried in a handler — it is **sent as a runtime argument** through the generic SDCom send path.
From `libsdcom.so` + `libcameraseq.so` (the `nflasha15/16` decompiles) the exact API is:
* **`scalar::CameraSeqUtil::sendSDComMsg(ScalarDaemonMsg::MESSAGE_ID id, Vector<SDComMsgParam*> params, int* result, …)`**
  — `libcameraseq.so @0xcef4` (overloads `@0xd4d0`, `@0xd6a8`); this is the clean high-level send, used e.g. as
  `sendSDComMsg(…, 323, …)` in the lib. `id = 0x1008` = `CameraTakePicture` (`scalar/message_ids.tsv`, 4104).
* lower level: construct **`SDComMsg(unsigned int cmd, unsigned char, unsigned int)`** and call
  **`SDComIPC::send(SDComMsg*)`** (`libsdcom.so @0xbf5c`, plt `@0xacfc`) or **`SDComIPC::sendSync(SDComMsg*,
  SDComMsg**, int)`** (`@0xcc64`). `SDComIPC::SDComIPC(SDComIPCListener*, uint)` / `SDComIPC::init()` build the
  channel; `CommandProcessorCamera` owns the camera-side `SDComIPC` instance that normally carries `0x1008`.

**So the full trigger recipe is known:** from a route-b `.so` in `im.elf`, locate the camera `SDComIPC`
instance (or the `CameraSeqUtil`), build the `0x1008` message (empty/default `SDComMsgParam` vector) and call
`sendSDComMsg(0x1008, …)` / `SDComIPC::send(SDComMsg(0x1008,…))`. That posts `TakePicture` into the engine
exactly as the real shutter would, creating the capture job and the first stage message → the §1
`CapSeqID×phase` machine → the §6 develop pass. **`#5`'s static side is therefore CLOSED** — the command, the
API, the addresses and the layering are all recovered. The one remaining piece is **execution**: build the
payload (find the live `SDComIPC` instance pointer + assemble the param vector), inject via `a5kinject`, and
confirm with the `FUN_437be460`/`EnterCap`/DCV/NR/AE probes (§3.5 harness) — a scoped Track-B engineering task,
no RE wall left. Once it fires, **one capture live-verifies DCV + NR + AE + WB `CalcParam` at once** (§6, §8, §9).

---

### 3.8 Execution attempt — route-b pipeline works; architecture boundary corrects §3.6/§3.7 (2026-12-09)
Built and injected a capture payload (`tools/cap_so.c` → `cap.so`, a5k-cross) to drive the §3.7 recipe, and
**the whole Track-B capture-payload pipeline is validated end-to-end**, but it surfaced an architecture fact
that corrects the §3.6/§3.7 assumption:
* **Pipeline works:** full-stack boot (engine live, `SHD 20×`), `im.elf pid=145`, `a5kshell` push of
  `cap.so`+`a5kinject`, `a5kinject 145 /android/a5k/cap.so c37cc` → `dlopen handle=0x1886a0` (loaded), the
  self-gated worker thread ran inside `im.elf`, read `/proc/self/maps`, polled the control file and logged.
  So the **build→inject→resident-worker→command-file mechanism is proven** in the emulator.
* **Boundary found (the correction):** the clean sender `scalar::CameraSeqUtil` (libcameraseq.so) is **not
  mapped in `im.elf`** — `im.elf` maps `libObj.so` (`0x05a18000`, `requestModelExecute`) and `libsdcom.so`
  (`0x08dc3000`) only. `libcameraseq`/`CameraSeqUtil` lives in the **scalar daemon / camera service** side
  (a bionic process). And **`a5kinject` can only inject glibc processes** (it calls glibc
  `__libc_dlopen_mode`); the Android/bionic processes (`mediaserver` 173, `system_server`, etc.) are **not**
  injectable with it. So §3.7's "call `CameraSeqUtil::getInstance()` from an `im.elf` payload" is **not
  reachable** — that API is in a process the tool can't enter.
* **`libsdcom` has no singleton** (`SDComIPC` is created per-owner via `SDComIPC(listener,…)` + `connect`), and
  `libObj::requestModelExecute` uses the appFw/`EventManager` channel (not `SDComIPC`), so neither gives a
  ready capture-send from `im.elf`.

**Corrected remaining options for #5** (all emulator-safe, no RE wall, but more than a one-liner):
1. **Instantiate an `SDComIPC` inside `im.elf`** from the payload — `SDComIPC(listener,…)` + `connect(channel,…)`
   (`libsdcom @0xd03c`) + `send(SDComMsg(0x1008,…))` (`@0xbf5c`). Needs the engine SDCom **channel id** for
   `connect` (and a minimal listener vtable) — a bounded extra decode of `SDComIPC::connect` callers.
2. **Find an injectable (glibc) process that already owns a connected camera `SDComIPC`** and inject there
   instead of `im.elf` (which process sends `0x1008` natively — check its binary is glibc not bionic).
3. **Drive capture through the appFw path** `libObj::requestModelExecute` from `im.elf` **if** a capture/release
   `model/CAMERA` command exists (the mode dial proves this channel reaches the engine; capture-cmd TBD).

So the execution is **not yet complete** — the recipe named in §3.7 targets an API that is not in the
injectable process. The pipeline is proven; the precise remaining work is the `SDComIPC::connect` channel
(option 1) or the owning-process / appFw-command question (options 2/3). `cap_so.c` is kept as the working
payload skeleton (control-file-driven SDCom sender) for whichever option resolves the instance.

### 3.9 Capture-trigger option landscape — fully characterised; each option is a focused project (2026-12-09)
Inspecting the live process/library layout settled *why* the trigger is hard and what every real option costs:
* **The capture SDCom senders are all bionic.** The processes that map `libsdcom.so` and would issue
  `TakePicture 0x1008` — `scalaralauncher` (469), `HeapWorker` (485), `mediaserver` (173), `system_server`
  (418) — all link **`/android/system/lib/libc.so` (bionic)**, not glibc `libc-2.11`. `im.elf` (145) is the
  **only glibc (injectable) process**, and it holds `libObj`+`libsdcom` but no connected camera `SDComIPC`
  and not `libcameraseq`/`CameraSeqUtil`. **`a5kinject` is glibc-only** (`__libc_dlopen_mode`), and **no bionic
  injector exists in the tree**. So the clean SDCom sender cannot be reached by the current tooling, and the
  GPIO-shutter chain that would reach it natively is non-functional in the emulator (§3.5).

So triggering a real capture (hence the live DCV/NR/AE/WB develop pass) needs **one of four engineering
projects**, each emulator-safe but none a one-liner — this is the honest shape of the remaining #5 work:

| # | option | what it needs | risk/cost |
|---|---|---|---|
| B | **bionic injector** (new tool: `a5k-ndk` build + android ptrace `dlopen`) → inject the app/service and call `actTakePicture` / `CameraSeqUtil::sendSDComMsg(0x1008)` — the §3.7 recipe runs unchanged once in a process that has `libcameraseq` | write+debug a bionic ptrace loader (resolve the bionic linker's `dlopen`, different from glibc `__libc_dlopen_mode`) | new tool, moderate; **recipe already known** |
| C | **im.elf self-`SDComIPC`** → `SDComIPC(listener,…)`+`connect(channel,…)`+`send(SDComMsg(0x1008))` from a glibc payload (im.elf's `libsdcom @0x08dc3000`) | **EMPIRICALLY BLOCKED at the daemon handshake (§3.10)** — the client builds and sends the connect request fine, but `ScalarDaemon` never replies (`rc=-5` = `ETIMEDOUT`), for both connect flags; the second-client is not acknowledged | **tried & ruled out** |
| A | **QEMU-core "call-on-hit" trampoline** → redirect PC into the capture-job creator / post the stage message in av-cam CPU context | **not doable from the TCG plugin** (verified: `a5ktrace` can `qemu_plugin_read_register` + `qemu_plugin_write_memory_vaddr`, but the plugin API offers **no register/PC write**; and a bare memory write can't wake the stage task, which blocks on an OSAL semaphore, not a polled flag) → needs a **`qemu-overlay` core modification** | high (core mod + control-flow injection) |
| D | **QEMU input-model fix** so the GPIO shutter actually reaches the app→service→SDCom chain | deep `hw/arm/sony_a5000.c` input-path work | deep, uncertain |

**Recommendation (corrected): option B** (the bionic injector). The plugin route (A) was initially assumed
cheapest, but the TCG plugin API cannot write registers or redirect PC (only memory), so A would require a
QEMU-core change — the opposite of cheap. B is the most tractable because the **send recipe is already fully
known** (§3.7: `CameraSeqUtil::sendSDComMsg(0x1008)` / `SDComIPC::send`) and would run unchanged inside any
process that maps `libcameraseq`/the camera `SDComIPC` — the only missing piece is a bionic `dlopen` loader
(the glibc `a5kinject` doesn't work on bionic). C is a viable fallback (glibc-only, but needs the SDCom
`connect` channel + carries second-client risk). The `cap.so`/`cap_so.c` payload (§3.8) is directly reusable
under B. **This is a correction of the earlier draft of this section, which wrongly recommended a
plugin-based option A before the plugin's register/PC-write limitation was verified.**

### 3.10 Option C executed in-emulator → BLOCKED at the ScalarDaemon handshake (2026-12-09)
Option C was built (`tools/cap2_so.c` → `cap2.so`) and run live, and it settles the second-client question
empirically rather than by guess. The payload self-gates to `im.elf`, resolves `libsdcom.so`'s base from
`/proc/self/maps`, fabricates a minimal `SDComIPCListener` (an object whose vptr points at the real
`SDComIPCListener` vtable, `libsdcom +0x1a260 +8`), then replays the engine's own client sequence against
`im.elf`'s `libsdcom`:

```
listener = { vptr = base + 0x1a260 + 8 }
ipc = malloc(0x44);  SDComIPC::SDComIPC(ipc, &listener)   // +0xc6ea
SDComIPC::connect(ipc, 0x1540432, 3)                      // +0xd03c  (camera channel)
```

Result (injected into `im.elf` pid 148 with `a5kinject 148 … c37cc`, clean `handle=… detached`):

```
cap2 up: libsdcom.so base=0x9bfd000
connect(ch=0x1540432,3) rc=-5 ipc=0x2a9500
```

Reading `SDComIPC::connect` (`libsdcom @0xd03c`) pins exactly what `rc=-5` means, and it is **not** an early
reject:
* the ctor initialised the object correctly — `connect` passes its `status != -1` guard (else it would have
  returned `-11`), so the **fabricated listener + object layout are accepted**;
* `connect` allocates its RX msgq (`osal_dynamic_id`), starts its receive thread, builds a type-1 connect
  message with an int param, and **`SDComIPC::send` returns 0 — the handshake is physically sent to the
  daemon** (a send failure would log `send: ret=` and return `-1`, which did not happen);
* it then `pthread_cond_timedwait`s `time()+5` for the daemon's reply; the wait returns **110 (`ETIMEDOUT`)**,
  which the code maps to **`started = -5`**.

So `rc=-5` = **the ScalarDaemon received a well-formed connect request from a second client on the camera
channel `0x1540432` and did not answer within 5 s**. Re-running with connect flag `0x10` (the value
`MemMapConfig` uses) instead of `3` gave the **same `-5`** — the flag is not the cause. **Conclusion: the
daemon only services its single registered camera client; a second, unregistered `SDComIPC` is silently
ignored, so option C cannot drive capture.** This confirms the §3.9 "second-client" risk was real and closes
option C. Two facts from this run are reusable: `a5kinject <pid> cap2.so c37cc` injects `im.elf` cleanly
(`libc_base`/`dlopen`/`handle` all resolve), and a glibc payload *can* construct and operate a real
`SDComIPC` inside `im.elf` — the wall is purely the daemon's client admission, which lives in the (bionic)
daemon, pointing back at **option B** (inject the already-registered client) as the only remaining SDCom route.

**Working emulator launch recipe (confirmed this session).** Boot the full stack from a *single
`run_in_background` task that also does the inject within its own lifetime* — do **not** `setsid`/`nohup`/`&`
+`disown` the QEMU out of the task (the harness tears such a detached child down; symptoms were instant task
exit 1/144 with QEMU gone) and do **not** `exec 2>>file` inside it (redirecting the task's own stderr makes the
harness consider the task dead). The shape that worked: `env A5K_… ./run.sh -plugin …liba5ktrace.so,fn=<probes>
-d plugin -D <log> -monitor tcp:127.0.0.1:6700,server,nowait -display none </dev/null >qemucap.log 2>&1 &` then
`QPID=$!` and a `sleep`-based poll loop (`sleep` **works** in a background task; it is only blocked in a
foreground Bash call) that waits for `a5kshell … 'echo RDY'`, nudges live view via HMP `sendkey`, waits for the
`SHD_sanity` probe, then injects — all before the task returns. Guest shell came up ~4 s, engine-live
(SHD=20) right after.

### 3.11 Option B mechanism, fully mapped (2026-12-09)
With C closed, B (inject the already-registered **bionic** camera client and call `CameraSeqUtil::
sendSDComMsg(0x1008)` / the stub-free `cap_so.c` design) is the remaining SDCom route. Its pieces are now
pinned, and `a5kinject`'s ptrace core (attach → hijack a thread → call a 2-arg function `(r0=path,r1=flags)` →
catch the return) is **reusable** — only the target function address and the payload ABI change:
* **This is a hybrid glibc/bionic system.** `im.elf` is glibc (`libc-2.11`, `__libc_dlopen_mode @c37cc`, which
  is what `a5kinject … c37cc` uses); the camera services (`scalaralauncher` 469, `mediaserver` 173,
  `HeapWorker` 485, `system_server` 418) are **bionic** (`/android/system/lib/libc.so` at `0x22e00000`,
  `libdl.so` at `0x23000000`).
* **Bionic `libdl.so::dlopen` is a `return 0;` placeholder** (`+0x1a0c`) — bionic wires the real implementation
  (`do_dlopen` in `/android/system/bin/linker`) into the GOT at load time. So a bionic injection must call the
  **linker's `do_dlopen`**, not the libdl stub. The `linker` binary is **stripped** (only the `dlopen` rodata
  string is named), so its `do_dlopen` offset has to be recovered by analysis (xref the `"dlopen"` string, or
  follow the GOT slot bionic patches into `libdl.so`).
* **The linker's `do_dlopen` is recovered and the caller-soinfo caveat is GONE.** It is `sub_3F058E4`
  (`linker.c`), body = `lock(&g_dl_mutex, flags); s = find_library(name) [sub_3F04948]; if(s) s->refcount++;
  else set_dlerror(1); unlock(); return s;`. It takes **only `(name, flags)`** and **never reads the caller's
  return address / soinfo** — so the injected-caller worry does not apply to this build at all; a 2-arg ptrace
  call is clean. `find_library` even special-cases `libdl.so` and otherwise loads by name or path.
* **`do_dlopen` is at a fixed absolute address.** The `linker` is **`ET_EXEC`, image base `0x3f000000`, no
  ASLR** (entry `0x3f01000`; LOADs at `0x3f00000`/`0x3f01000`/`0x3f09000`). So `sub_3F058E4` sits at the
  constant VA **`0x3f058e4` in every bionic process** (linker offset `0x58e4`). An injector need not even
  resolve a base from `/proc/pid/maps` — it can call `0x3f058e4` directly with `r0=path, r1=flags`. (`a5kinject`
  can be pointed at it either way: offset `0x58e4` against the `linker` mapping, or the absolute VA.)
* **Payload must be bionic-built** (`build.sh a5000-ndk` / `a5k-ndk` docker), not the glibc `a5k-cross` used
  for `cap2.so`, because it loads into a bionic process and links bionic `libc`. The logic is `cap_so.c`'s
  original `CameraSeqUtil::getInstance()` + `sendSDComMsg(0x1008)` — correct for a process that *does* map
  `libcameraseq`.

So option B = {✓ linker `do_dlopen` recovered: `0x3f058e4`, `(name,flags)`, no caller check} + {bionic payload
built from `cap_so.c` via `a5k-ndk`} + {`a5kinject <camera-service-pid> payload.so 58e4 linker` (or the
absolute VA)} + {the payload finds the process's **already-connected** camera `SDComIPC` and `send`s on it — or
uses `CameraSeqUtil` if that process maps `libcameraseq`}. No new injector tool, and the caller-soinfo caveat
is now closed. **The two remaining open items are both empirical, needing the VM:** (1) identify which bionic
process (among the `libsdcom`-mapping `scalaralauncher`/`mediaserver`/`HeapWorker`/`system_server`) actually
owns the live, daemon-accepted camera `SDComIPC` on channel `0x1540432` (none mapped `libcameraseq` at idle, so
the payload likely must reuse that process's existing connected `SDComIPC` rather than build a new one — which
also neatly avoids the §3.10 second-client rejection); and (2) build + inject the bionic payload and fire
`0x1008`. That is the concrete, de-risked plan for the capture live-trigger.

**Reconnaissance (2026-12-09): `libcameraseq` is loaded by no process at idle.** A full-process maps scan
(VM up, engine live) shows **`libcameraseq` mapped nowhere**, and `libsdcom` mapped by `im.elf` (146, glibc),
`zygote` (172), `mediaserver` (173), `system_server` (421), `scalaralauncher` (473), `arasoftkeyboard` (480)
and `avindex.process` (489). The `libscalar*` family (42 objects) is mapped by the scalar-stack processes
(`zygote`/`system_server`/`scalaralauncher`/`avindex`), not by `im.elf` or `mediaserver`. **So the camera
`TakePicture` client does not use `CameraSeqUtil`/`libcameraseq` at all — it drives `SDComIPC` (from `libsdcom`,
likely wrapped by a `libscalar*` object) directly, inside one of those bionic scalar processes.** This refines
option B's payload: it must **locate and reuse that process's already-connected camera `SDComIPC`** (status
connected, channel `0x1540432`) and call `SDComIPC::send`/`sendSync` on it — not instantiate `CameraSeqUtil`.
Reusing the live connection is also what dodges the §3.10 second-client rejection. The remaining empirical work
is therefore: pin which scalar process owns the connected channel-`0x1540432` `SDComIPC` and how to reach that
instance (a `libscalar*` global/singleton, or a heap scan for the `SDComIPC` layout), then build the bionic
payload around it and inject via the `0x3f058e4` `do_dlopen`.

### 3.12 Option B — capture trigger analytically SOLVED (owner + one-call trigger found, 2026-12-09)
Tracing the `0x1540432` users settles it. That channel is the **general ScalarDaemon command channel** (shared
by `libcamera`, `libscalar_indicator`, `libscalar_sysstatus`, `libscalar_caution`, `libscalar_displaymanager`,
`libscalar_settings`, `libScalarDaemon`, …), which is exactly why the daemon demultiplexes by **registered
client identity** and ignored `cap2.so`'s unregistered second client (§3.10). The camera capture command is
owned by **`libcamera.so`, class `android::CameraHardwareDiadem`** (the camera HAL — it also exports
`HAL_openCameraHardware`/`HAL_getNumberOfCameras`), and the trigger is a **single method**:

```
android::CameraHardwareDiadem::takePicture()          // libcamera.so +0x16f4c
  -> CameraHardwareDiadem::SDComMsg_Basic(this, 0x1008, 0)
       ipc = *(SDComIPC**)(this + 12)                 // the ALREADY-CONNECTED camera ipc
       createNewTransactionId(ipc); msg = createNewMessage(0x1540432, 5, tid)
       setMessageId(msg, 0x1008); SDComIPC::sendSync(ipc, msg, &reply, 0)
```

This is the *same* sequence `cap2.so` replayed (§3.10) — the only difference is it uses the HAL's own connected
`ipc`, so the daemon accepts it. `CameraHardwareDiadem` is a `SDComIPCListener` (`*(obj+4) = &vtable
SDComIPCListener + 8`) with its `SDComIPC*` at **`obj+12`**. So the full capture live-trigger reduces to:

1. **Inject** the camera-service process (the one mapping `libcamera.so`; the Android CameraService, i.e.
   `mediaserver` 173, which maps `libsdcom` and the camera HAL) via the recovered bionic `do_dlopen`
   (`0x3f058e4`, `(name,flags)`, no caller check — §3.11) with a **bionic-built** payload.
2. **Locate the `CameraHardwareDiadem` instance** in that process. It is created by
   `HAL_openCameraHardware`/`createInstance` and held by the CameraService (no global singleton in the HAL), so
   the payload **heap-scans for its signature**: an object whose `+4` equals `&SDComIPCListener_vtable+8` and
   whose `+12` is a pointer into the (connected) `SDComIPC` heap — unambiguous.
3. **Call** `takePicture()` (`libcamera_base + 0x16f4c`, Thumb) on that instance — one call — while the av-cam
   develop probes (`FUN_437be460`/`EnterCap`/`DCV`/`NR`/`AE`/`WB`) are armed, which then live-verifies all four
   recovered `CalcParam` formulas at once.

**Status: the capture trigger is analytically complete** — owner, exact entry (`libcamera +0x16f4c`), object
layout (`ipc@+12`, listener-vtable signature), injection primitive (`do_dlopen 0x3f058e4`) and the reason it
beats §3.10 (reuses the registered connection) are all pinned. The only remaining work is **execution**: build
the bionic payload (`a5k-ndk`: heap-scan + `takePicture` call) and run the inject+trigger+observe pass. No RE
wall, no tooling gap in the RE sense — one focused payload build.

**Execution-tooling status (2026-12-09).** The payload must load into a **bionic** process, so it needs a
bionic build. `custom-binary-app/build.sh a5000-ndk` expects an `a5k-ndk` docker image (Android
`arm-linux-androideabi` toolchain), which is **not currently built on this machine** (only `a5k-cross`, the
glibc `arm-linux-gnueabi`, is present). Two ways to clear this, both pure engineering (no RE left): (a) build
the `a5k-ndk` image and compile the payload normally; or (b) build a **freestanding, no-libc** `.so` with the
existing `a5k-cross` gcc (`-nostdlib -ffreestanding`, `/proc/self/maps` + memory read + the one absolute
`takePicture` call done via raw `svc` syscalls and a bare `.init_array` constructor) — a glibc-linked `.so`
will not load under the bionic linker, but a payload that imports **no** libc symbols has nothing for the
linker to mismatch. Either produces the injectable artifact; then the §3.12 inject+trigger+observe pass
live-verifies DCV/NR/AE/WB.

**Executed go/no-go (2026-12-09) — injection primitive PROVEN, freestanding-glibc path RULED OUT.**
A minimal freestanding no-libc `.so` (`tools/bmark_so.c`: a `.init_array` constructor that writes a marker file
via raw ARM syscalls, no libc imports, sysv hash, no `DT_NEEDED`) was built with `a5k-cross` and injected into
two bionic processes via the recovered `do_dlopen`:
* **The injection primitive works perfectly.** `a5kinject 173 bmark.so 48e4 linker` resolves
  `libc_base=0x3f01000 dlopen=0x3f058e4` (exactly `do_dlopen`), the call returns cleanly (the designed
  `lr=0 → SIGSEGV` after return), and the target (`mediaserver`, and separately `zygote`) stays alive. `do_dlopen`
  **is Thumb** (verified from the linker bytes `10 b5 04 46 0c 48 …` = `push {r4,lr}` etc.), so `a5kinject`'s
  forced-Thumb call is correct. The bionic ptrace-inject route is thus fully validated.
* **But `do_dlopen` returns `0` (NULL) — the bionic linker refuses the glibc-toolchain `.so`.** Same NULL in
  `mediaserver` (uid media) and in **`zygote` (root)**, with `/android/a5k` world-rx and the file world-r — so
  it is **not** a permission problem; it is the `.so` format. Rebuilding cleaner (`-fno-*-unwind-tables`,
  `-soname`, `-z norelro`, stripped → only `LOAD`×2 + `DYNAMIC` + `GNU_STACK`) still returned NULL. **A glibc
  `arm-linux-gnueabi` shared object is simply not loadable by this bionic linker** (the expected
  bionic/glibc ABI incompatibility).

**Net:** option B's *injection* half is empirically complete (the `0x3f058e4` primitive is proven); its
*payload* half **requires the bionic NDK toolchain** (`a5k-ndk`, `arm-linux-androideabi`), which is **not
installed on this machine** (only `a5k-cross` is). So the one thing now standing between the recovered
DCV/NR/AE/WB formulas and their simultaneous live verification is acquiring/building that NDK toolchain and
compiling `cap_so.c`'s heap-scan+`takePicture` payload with it — a toolchain-setup task, no RE content left.

**Resolved the toolchain + discovered a cleaner path (2026-12-09).** The `a5k-ndk` image (NDK r10e, 1.1 GB)
was built and `cap_b.so` compiled as a proper bionic `.so` (`NEEDED libc.so`, sysv hash). It *still* returned
`NULL` from `do_dlopen` in `mediaserver`. A controlled diagnostic then pinned the real limit of
inject-via-`do_dlopen`:
* `do_dlopen("/android/system/lib/libc.so")` and `…/libcutils.so` into `zygote` **return non-NULL** handles
  (`0x3f09bfc`, `0x3f09f44`) — these are **already-loaded**, so `find_library` returns the cached `soinfo`.
  **This definitively confirms the primitive**: the `0x3f058e4` address, the Thumb call and `a5kinject`'s
  convention are all correct.
* But do_dlopen of any **fresh** library — the *system* `libcamera.so` (not yet loaded in `zygote`) **and**
  `cap_b.so` alike — returns `NULL`. So the inject context can *resolve already-loaded* libraries but **cannot
  link a newly-loaded one** (the failure is in the linker's link/relocate stage for a fresh load, not in the
  `.so` format or the toolchain — a valid system `.so` fails identically). `/android/system/lib` is read-only,
  so staging the payload beside the system libs is not an option either.

**Pivot (cleaner, no `.so` load):** because `libcamera.so` is *already loaded* in the camera service, the
payload `.so` is unnecessary. The injector itself (a guest ARM process that `ptrace`s the target) can instead:
(1) read `/proc/<cam_pid>/maps` for `libcamera`'s base and the writable/heap regions; (2) scan those via
`/proc/<cam_pid>/mem` for the word `libcamera_base + 0x2a4d8 + 8` (the `CameraHardwareDiadem` vptr) to locate
the live instance; (3) `ptrace`-call `takePicture` at `libcamera_base + 0x16f4c` with `r0 = instance` — exactly
`a5kinject`'s existing attach→set-regs→CONT→catch-return scaffold, but calling `takePicture` instead of
`dlopen` and with no library to load. This sidesteps the fresh-load link failure entirely and still reuses the
registered connection (so the daemon accepts it, unlike §3.10). Tool to build: `camshoot.c` (glibc `a5k-cross`
is fine — it is a standalone guest ARM executable, not injected into bionic). **That is the corrected,
fresh-load-free execution plan.**

### 3.13 Executed `camshoot` → the real wall: the Android HAL instance does not exist at idle (2026-12-09)
`camshoot.c` (a standalone guest-ARM `ptrace` tool, built glibc `a5k-cross`) was run against `mediaserver`
(pid 173, which maps `libcamera.so` at `0x17700000`). It attaches, reads `/proc/173/mem`, and scans the
writable regions for the `android::CameraHardwareDiadem` vtable pointer, then `ptrace`-calls `takePicture`.
Findings:
* **The vtable math is confirmed.** Reading `cam+0x2a4d8` gave `94 00000000 00000000 1771c4f0…`: a 3-word
  header then the first method pointer `0x1771c4f0` (inside libcamera's text) — so an object's vptr is
  `cam+0x2a4d8+12 = 0x1772a4e4` (not `+8`), and the scan was widened to the vtable method window.
* **No live instance exists.** The *only* word matching the vtable window sat at `0x1772a5e8` — **inside
  libcamera's own `rw-p` data segment** (`0x1772a000–0x1772d000`), i.e. a construction-vtable / internal
  self-reference, **not a heap object** (its `+12` `0x1772a770` is also in that data page, not a heap `SDComIPC`).
  Calling `takePicture` on it `SIGILL`'d (wrong object) and produced **zero** develop-probe hits. There is **no
  `CameraHardwareDiadem` instance on the heap at all**.
* **Why:** the stock **Sony native UI (`im.elf`) live view does not go through the Android camera HAL**. At
  idle, no Android app has called `Camera.open()`, so the `CameraHardwareDiadem`/`CameraService` capture client
  is **never instantiated** — the engine runs live view autonomously (SHD fires) over a different path. This is
  the root reason every trigger attempt has stalled: **at idle the still-capture client/pipeline is not armed**,
  so there is no registered capture `SDComIPC` to drive and no HAL object to call.

**Reframed conclusion.** Triggering the develop pass (DCV/NR/AE/WB `CalcParam`) is not a matter of finding the
right function — the still-capture pipeline must first be **armed**, which the idle Sony-UI live view does not
do. Two honest ways forward, both larger than a single call: (a) **drive the Sony UI's own capture sequence**
(the `im.elf` S2 → engine path — `im.elf` is glibc, directly injectable, but §3.10 showed its *own* fresh
`SDComIPC` is daemon-rejected, so this needs im.elf's *existing* engine channel, still to be traced to a
callable); or (b) **open the camera through the Android `CameraService`** first (instantiating
`CameraHardwareDiadem`, after which `camshoot`'s `takePicture` would find a real instance and fire). The
engine-side develop machinery, and the trigger recipe for each path, are fully recovered; what is missing is
getting the system into the *camera-open* state the formulas' live verification requires. The injection
primitives (`a5kinject` do_dlopen for bionic, `camshoot` ptrace-call) are proven and reusable for either path.

## Appendix — key functions

| VA | role |
|---|---|
| `0x43a59c60` | `*h` → big ctx |
| `0x43a6cb2c` / `0x43a6cb36` | CapSeqID get / set (`h+0x1c`) |
| `0x43a6eafc` | phase get (`h+0x23`) |
| `0x437c7038` | `table[id]` from 17-entry Stage table `0x43ec1f68` |
| `0x43a8a30a` | stage handler (phase switch; phase 0 = EnterCap block) |
| `0x43a89e64` | stage handler (parallel drive sequence) |
| `0x437c7674` / `0x437c74d0` | section advance (async send) / section commit |
| `0x437ccfe8` | capture entry (`FUN_437c7674(h,0)`) |
| `0x436f94a0` / `0x436f9494` | EnterCap / its gate flag `*(DAT_436f949c+6)` |
| `0x436faef4` | resource-0x1B busy query (service `0xd00c`) |

### 3.14 No Android camera stack — it is all Sony-native "stella"; CameraHardwareDiadem is unused here (2026-12-09)
Probing the Android side to try option (b) (open the camera via `CameraService` so the HAL instantiates)
settled the architecture: `service list`, `pm list packages` and `ls /system/bin` all return **nothing**
camera-related. There is **no standard Android camera app, no `CameraService`, no `am`/`pm`/`service` path** on
this device. The camera UI is entirely **Sony-native "stella"** (the `UX_WINDOW_SYSTEM` / UIPC `MsgQue`
framework inside `im.elf`, pid ~147, a 640×480 window server).

This corrects the target of §3.12–§3.13: `android::CameraHardwareDiadem` (in `libcamera.so`) is the
**Android-API HAL**, which **this device's native flow never uses** — which is exactly why no instance is ever
created (§3.13) and why `takePicture` has nothing to act on. It was a fully-analysed but **unused** path.

**So the capture trigger is a Sony-native-UI action**: `stella`/`im.elf`'s S2 (full-press) handler drives the
still capture through `im.elf` → engine, over `requestModelExecute`/appFw or a UIPC `MsgQue` — **not** SDCom
from a fresh client (daemon-rejected, §3.10) and **not** the Android HAL. `im.elf` is glibc and directly
injectable (`a5kinject … c37cc`), so the remaining, well-scoped RE thread is to trace `stella`'s S2→capture
sequence to a callable entry point inside `im.elf`/`libObj` and invoke it (the `requestModelExecute("model/
CAMERA", …)` mechanism of `grpcmd_so.c`, §3.6, is the leading candidate). The engine-side develop machinery
(DCV/NR/AE/WB) and all injection primitives are proven; the open item is this one native-path trace.

### 3.15 Engine-side capture pipeline mapped — the develop pass is a DSP→sequencer callback, started upstream (2026-12-09)
Tracing `libcameraseq.so` (`scalar::CameraSequenceDiadem`, the capture **sequencer**; `GetCapSeqID` lives here)
settled how the develop pass is actually reached:
* `CameraSequenceDiadem::onEventReceived @0x9014` dispatches only **299** (`handlePreviewSANotifyEvent`) and
  **300** (`handlePreviewErrorEvent`) — both **preview** events. So the raw-capture develop is **not** reachable
  by sending the sequencer an external SDCom message.
* `CameraSequenceDiadem::delegateEvent @0x716c` logs `"CAMERASEQ_EVENT_RAW_CAPTURE received.(ticket=0x%x)"`:
  it wraps the captured-frame ticket in a `DeviceMemoryDiadem(ticket,3)` and fans it out to the registered
  listener `*(this+12)` via `vtable+12` — i.e. this is the **DSP→sequencer callback** fired *after* the DSP has
  captured a raw frame. `handleRawCaptureEvent @0x6694` is the corresponding internal step. Neither is an entry
  point; both are driven by the DSP notifying completion.
* The sequencer talks **down** to the DSP/av-cam via `scalar::CameraSeqUtil::sendSDComMsg(ch, msgid, …)` with
  msgids **290** (`storeImage`), **295** (getPreviewSequenceFrames), **296/297/298** (preview seq control).

**So the capture chain is:** upstream *capture-start* → sequencer issues the raw-capture command to the DSP →
DSP captures → DSP fires `CAMERASEQ_EVENT_RAW_CAPTURE` back → `delegateEvent`/`handleRawCaptureEvent` → the
listener **develops** the frame (DCV/NR/AE/WB `CalcParam` in av-cam). The develop pass cannot be poked directly;
it only runs as the tail of a real capture that something *started*. That "something" is the upstream trigger —
the Sony-native `requestModelExecute("model/CAMERA", <cap-cmd>, …)` path (§3.14), whose exact capture command
number is the one remaining unknown (the `MODE` cmd `0x10`/pid `0x12A` is pinned by `grpcmd_so.c`; the capture
cmd is not yet). `im.elf` injection of that call is already proven, so pinning the capture `cmd` (from the
`libObj` appFw `model/CAMERA` dispatch table) is the single next step that would light up the whole chain.

### 3.16 Native trigger `model/STILL_REC` 7/8 fired live — dispatches, but no develop; blocker not separable with current tooling (2026-12-09)
Acting on the subagent finding (§agent report), the native still-capture trigger was pinned and **fired live**:
* **`requestModelExecute("model/STILL_REC", 7, {0x265=0, 0x109=0})` = capture START** (S2 press, key-type
  `0`=hardware button), **cmd `8` = STOP**. Static evidence is strong and triangulated: literal call site
  `viewUnified4.so.c:69249` (`"model/STILL_REC", 7u`), the `@M00F` alias cluster `viewUnified2.so.c` (`sub_189B28`
  cmd 7 button / `sub_189B8C` cmd 7 touch + `0x288` coord / `sub_189C5C` cmd 8), and the engine-side CapStart
  handler `libObj.so.c sub_5A33C0` reading `0x265` ("Skip Capture Start" if invalid). `model/CAMERA` carries
  **no** capture cmd (only config: `0x10`=mode-set, `0xf`=mode-get, etc.).
* A `CAP [ms]` command was added to `grpcmd_so.c` (`model_cap`, reusing the proven `PLC`/`PLADD`/`IP_CTOR`/`REQ`
  primitives) and injected into `im.elf` with `a5kinject … c37cc`. `grpcmd` came up `ready`
  (`libObj=0x59b7000 vu=0x142ff000 guard=0x1`), and `CAP 500`/`CAP 800` returned **`start(7)=0 stop(8)=0`**.
* `grpcmd`'s core is confirmed live: `R 20` returned a valid group value (`v=53`) via the direct object-vtable
  path, so `ret=0` is the success convention and the worker is healthy.

**Live result: no capture.** Over the whole run: `SHD_sanity` fired 20× (live-view SA is fully emulated and
running), `GetCapSeqID` 1×, but **`EnterCap`=0, `DevDriver`=0, `DCV`=0, `NR`=0, `AE_ProgLine`=0, `WB_gain`=0**,
and **no new JPEG** on storage. The av-cam capture entry is never reached — the develop pass does not run.

**The blocker cannot be fully separated with current tooling, and three explanations remain open:**
1. **Emulator DSP gap (leading).** Per §3.15 the develop pass is the tail of a DSP→sequencer
   `CAMERASEQ_EVENT_RAW_CAPTURE` callback. Live-view SA (`SHD`) is emulated, but the still-capture sensor/DSP
   completion may not be — the same **tier-D SPICA/DSP opacity** surfacing as a runtime wall. A correctly
   started capture would then stall before `EnterCap`.
2. **Event dropped / not routed.** `viewManagerIf::requestModelExecute` (`libObj@0x3948e0`) *posts* an async
   event to the global `AbstractUtilityManager`; it returns `0` once posted, regardless of whether the active
   view later handles it. In the same session `grpcmd`'s `getModelInfo` (`read_mode`, `viewManagerIf@0x3948…`)
   returned `-1` (`modeD=-1`) — i.e. the `viewManagerIf` model-IF calls may **not route to the active view from
   the injected worker thread's context**, which would make the `CAP` null result a `grpcmd`-context artifact,
   not proof the capture is unemulated.
3. **Idle view state.** The event may need the shooting view in a capturable sub-state the idle emulator view
   is not in.

**Why it can't be pinned right now:** the only in-flight instrument, the `a5ktrace` TCG plugin, **instruments
only av-cam-range VAs** (`0x43xxxxxx`). A reboot that added two userland `libObj` CapStart probes
(`0x5f57c80`, `0x5f5a3c0`) loaded **9 of 11** — the plugin silently rejected the userland VAs — so there is no
way to observe whether `libObj`'s model handler processed cmd 7. Separating #1–#3 needs either a guest-side
userland probe (a `grpcmd`-resident hook on `sub_5A0C80`/`sub_5A33C0`, reading the engine `ObjMsg 0x3100/0x750A`
issue) or a fix to make `viewManagerIf::requestModelExecute` route from the injected context.

**Honest status.** The native capture **trigger is identified** (`model/STILL_REC` 7/8) and **demonstrably
dispatches**; what is *not* shown is that it reaches the av-cam engine in the emulator. The DCV/NR/AE/WB develop
formulas therefore remain **statically recovered, not live-verified** — blocked most likely by the emulator's
incomplete still-capture/DSP modeling (the tier-D wall), with a `grpcmd`-routing artifact not yet excluded.
This is the current frontier; the trigger itself is no longer the unknown.

**Corroboration for the DSP-gap explanation (#1).** A follow-up run screendumped the idle live-view twice, 14 s
apart, via HMP `screendump`: the two 640×480 frames were **byte-for-byte identical** (diff 0 of 921,615). The
emulator renders a **frozen / synthetic live-view frame** — the live-view SA (`SHD`) code executes, but it is
not fed a changing sensor image. If even live-view is a static synthetic frame, the still-capture path (sensor
raw-capture → DSP develop → `EnterCap`/DCV/NR) is almost certainly **not modeled** either, which is exactly why
a correctly-dispatched `model/STILL_REC` 7 produces no develop. This strengthens #1 (emulator still-capture/DSP
not modeled) as the leading cause. Note the routing check (#2b) itself was left *unconfirmed* here: the attempt
to re-verify `MODE` via screendump was defeated by `a5kshell` serial-console flakiness (`a5kinject` push did not
finish; the shell stopped answering on port 6701), not by a negative result — so #2b is neither confirmed nor
excluded. The pixel-static live-view is the strongest single piece of evidence gathered, and it points to the
tier-D DSP wall rather than a trigger error.

### 3.17 Decisive: the emulator's SA engine IS driven (null-output stub), correcting §3.16's "dormant" implication (2026-12-09)
Booting with `-d plugin,unimp` (so the `cxd90014_sa` device's `qemu_log_mask(LOG_UNIMP,…)` is not
suppressed) and observing **plain live view — no injection** settled §3.16's open question using the
emulator's *own* logging, not the a5ktrace plugin:
* **The SA hardware block is actively driven in live view: 49 `cxd90014-sa` events**, including repeated
  `start #1, #2, …` with real engine mailbox buffers — `cha_mbx0` @PA `0x091cb0000`, `cha_mbx1` @PA
  `0x090a1b000`, and decoded request param-blocks `{ flag=0x1 rsv=0x0 size=0x8dd7f ptr=0x11cb0000 }`.
  So the engine→SA mailbox path **works in the emulator**; the SA block is not dormant.
* **But the model is a "null SA":** each start logs `(null SA: completes with factor A 0x01, no data)` —
  it accepts and acknowledges the request and advances the handshake, but **produces no output data**.
  The per-pixel DSP compute is stubbed (exactly the tier-D opaque ZIMA microcode, imaging/0008 N).
* **The compute model runs on live request data:** the device's init `[procmodel-selftest]` **PASSES**
  (`lensshd_gain=128 … minifloat=512 … PASS`), and each live request logs a `[procmodel]` line
  (`cal0=0x11cb0100 -> lensshd_gain=0 minifloat=60162048 (field map provisional)`). So `sa_procmodel`
  (now 11 recovered formulas) is wired into the live SA path — the arithmetic executes on real engine
  data; only the **field→input mapping is provisional** (which cal word feeds which formula input — the
  M5 device-capture task).

**This corrects §3.16.** The earlier "the emulator renders a frozen/synthetic live-view frame" is right
about the *output* (no pixels) but its implication that the imaging engine is *dormant* is wrong: the SA
engine is driven every live-view cycle (49 starts); the frozen frame is because the SA model **returns no
data (null stub)**, i.e. the DSP compute is unimplemented — not because nothing runs. So the earlier CAP
result (`EnterCap=0`) means the still-capture *trigger* did not reach the av-cam capture entry (routing/
state, §3.16 #2/#3), **separately** from the DSP-compute stub; the live-view SA path itself is alive.

**Concrete path this opens (M5).** A non-frozen emulator does not need the ZIMA microcode: it needs the
`cxd90014_sa` null stub replaced by a compute step that runs the recovered `sa_procmodel` formulas with a
*confirmed* field→input mapping, writing results back into the `cha_mbx`/output buffers. The mapping is
the one remaining unknown (the `[procmodel] field map provisional`), pinnable by a single device param
capture (M5). The engine plumbing, the mailbox decode, and 11 of the develop formulas are already in place.
