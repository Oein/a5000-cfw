# Rung-② replacement — implementation spec (buildable plan from the completed RE)

> Turns the D3 RE (all CFW-relevant subsystems, `docs/RE/subsystems/0006`) into a concrete
> build plan for the `im.elf`-free replacement. Each step is classed by **how it is callable**:
> **[EXPORT]** = a dlsym-able exported symbol (write the call now); **[INTERNAL]** = an
> un-exported libObj/MWF function → must be reached via the *faithful* EventManager path, not
> called directly; **[TRACE]** = an input the decompile does **not** recover → needs one
> emulator OSAL trace of stock `im.elf` startup before it can be reproduced.
>
> Brick-0 (CLAUDE.md §1/§4): everything here is emulator-only until the replacement-transition
> gate (NAND backup + recovery + in-person). No guessed engine-init call is shipped; `[TRACE]`
> items are resolved by observation first.

## 0. Architecture recap (why this shape)
- `im.elf` = a table-driven launcher; the engine stack (`arbiter.so`, `libScalarDaemon.so`,
  `libObj.so`, `libMWF.so`, `libOnDemandLoader.so`) is loaded by it and **must be co-located in
  one process** — resource callbacks are in-process fn-ptrs from the ABT_WORKER thread
  (`docs/RE/subsystems/0007`). So rung ② = "be `im.elf` minus the stock UI, plus our UI":
  reproduce the init order, run the OSAL loop, swap the first view for `uicore`.
- The whole control plane converges on one bridge: `issueEvent → s_postEventFunc → SystemModel`,
  and `s_postEventFunc` is registered by libObj's **ScalarBase ctor** — so a rung-② host obtains
  it for free by loading libObj and bringing up a view (`shooting/0003`, `movie/0003`, `menu/0008`).

## 1. OSAL / API signatures recovered (write these now) — [EXPORT]
From the decompile corpus (callers in `arbiter.so.c`, `accel.ko.c`, `im.elf.c`):
| symbol | signature (recovered) | source |
|---|---|---|
| `osal_reg_sync_msg_queue_cb` | `(uint queue, void *msgbuf, cb, void *cookie)`; cb `(int result)` | accel.ko.c:692/704/768 |
| `osal_rcv_msg_tmo` | `(uint queue, void *msgbuf, int tmo)` — tmo −1 block / 0 poll / ms | arbiter.so.c, many |
| `osal_snd_msg` | `(uint queue, <msg>)` | many |
| `osal_create_waitable_thread` | `(threadfn, void *handle)` | arbiter.so.c (`&g_abt`) |
| `ABT_set_state` | `(cmd,cat,func,param,env,blob40,tag)` — **bionic libarbiter_proxy.so only** | sdcom/0007 §5/§7 (abtd2a verified) |
| engine init syms | `odl_init / MWF_Init / ABT_init / infra_*_init / ScalarDaemon_Init` (void) | subsystems/0007 |

## 2. Bring-up sequence (engine_host.c extends this)
| # | step | class | note |
|---|---|---|---|
| 1 | dlopen osal_uipc/utm/ulogio + backup (RTLD_GLOBAL) | [EXPORT] | done in `engine_host.c` |
| 2 | **register the launcher sync-msg-queue cb** (`osal_reg_sync_msg_queue_cb`) | **[TRACE]** | im.elf.c:1350 — IDA did **not** recover its args/queue-id (import stub). Need the queue id + buffer the stock launcher uses. **← the one blocking unknown.** |
| 3 | dlopen libOnDemandLoader → `odl_init` | [EXPORT] | |
| 4 | dlopen libMWF → `MWF_Init` | [EXPORT] | |
| 5 | dlopen arbiter.so → `ABT_init` | [EXPORT] | starts ABT_WORKER (prio 329, queue 0x1490211) |
| 6 | dlopen libObj → `infra_input_init`, indicator/tp/hotshoe/dial, `input_servant_init`, uxengine/grm/DDS/udate | [EXPORT] | bodies all in libObj; ScalarBase ctor registers `s_postEventFunc` here |
| 7 | dlopen libScalarDaemon → `ScalarDaemon_Init` | [EXPORT] | `ABT_reg_resource(0x1540432)`; requires ABT up (step 5) |
| 8 | OSAL message-dispatch loop (`osal_rcv_msg_tmo(launcher_q, &buf, -1)` + handler) | [EXPORT]+[TRACE] | loop is writable now; the queue id is the step-2 [TRACE] value |
| 9 | open our first view (replaces stock top view) | [INTERNAL] | see §3 |

## 3. UI drive — the view, not the "3 primitives"
`menu/0008` gives a bypass triplet (SET_A · `IssueCommandAsync(ObjCamera,0x3100/0x7500)` EE_START ·
YC1Pin/OSDPin→0x59000E). **But EE_START (`sub_5A1D38`), the ObjCamera ObjIf accessor (`sub_31EA74`)
and `EventManager::push` are [INTERNAL]** (not exported) — so the robust rung-② path is the
**faithful** one: push **one** view-activate `Event` for an engine (non-Diadem) view onto libObj's
stack; `sub_70BF90` then fires SET_A and, after the `dword_F13D84` gate, replays the activation so
ObjStillRec's own init issues EE_START and the VDF pin graph comes up — the entire `menu/0008`
cascade runs inside libObj. Our job is only: (a) construct+push that one activation event via libObj's
view/EventManager API, and (b) register our `uicore` draw/input against the active view.
- **[TRACE] / [INTERNAL]**: the exact exported entry to push a view-activate (if any) vs. whether we
  must call an exported `viewManagerIf::openView`. `openView` @0x394a1c is a named method — confirm
  it is exported (dlsym) or reached via an exported façade; if exported, step 9 = one `openView` call.

## 4. The one experiment that unblocks the code — emulator OSAL trace
Steps 2/8 (and confirming step 9's entry) need the stock launcher's real OSAL setup, which the
decompile does not recover. **Experiment (emulator, brick-0):** boot stock firmware and trace
`im.elf`'s startup OSAL calls (a5ktrace / the emulator's OSAL message log) to capture: the
launcher sync-msg-queue id + buffer, the init message order, and the first `openView`/view-activate
call. Then steps 2/8/9 become [EXPORT]. This is the next concrete action; it is observation-only.

## 5. Status of the pieces (this session)
- `src/abtd2a.c` — Phase-A SET_A trigger. **Built (bionic) + emulator-verified** (rc=0). [EXPORT] proven.
- `src/engine_host.c` — steps 1,3-7 dry-run scaffold. **Built (glibc).** Steps 2/8/9 pending the §4 trace.
- `platform/a5000` `a5kui` (in custom-binary-app) — rung-① standalone UI client. **Built.** Bring-up pending.
- Remaining to a working rung ②: the §4 trace → wire steps 2/8/9 → emulator `--go` bring-up with
  `uicore` as the first view → (only then, gated) device.
