# Track B runtime interfaces — emulator dynamic verification (Rigel window · input/ABT · SDCom · preview)

> Written 2026-11-15, RE only (no code commits · firmware modification · real-device contact). Everything was observed in the **emulator** (`emulator/`, QEMU `sony-a5000`,
> stock firmware 1.10 unmodified, user NAND clone). Treated as "emulator-confirmed" until re-confirmed on a real device.
> Background: CLAUDE.md §2/§5, `re/NOTES.md` §8·§10.3–10.8·§11.5–11.7, `re/static/trackb_re_plan.md` (consolidated static RE),
> `app/docs/NATIVE_DEPLOY.md`, `app/docs/NATIVE_PORT_PLAN.md`.
> Notation: **[V]** = behavior observed on the emulator, **[S]** = static (decompile/disassembly) evidence, **[?]** = unconfirmed.
> IDA addresses are per `re/ida/*.c` (libObj.so load base 0); runtime = libObj base from `/proc/147/maps` + address.

---

## 0. At-a-glance summary

| # | Question | Conclusion |
|---|---|---|
| 1 | Can a native process show a Rigel window | **Yes [V]**. Run the bionic binary as root inside `busybox chroot /android` → dlopen `gralloc.diadem.so`/`libdihal.so` → `ws_hal_alloc`×2 → `registerBuffers` → `rglCreateWindow("UX_DEBUG_CLIENT",640,480,0,0,2)` → `rglShowWindow` → **z-order 0 (topmost) via `rglSetWindowParam`** → `rglSwapBuffers`. A rectangle+text was shown on the panel (§1.6 screen dump). Two required conditions: **(a) the `0x100` (HW_TEXTURE) bit in the buffer usage**, **(b) the Rigel main surface attached = the camera is in "Scalar (app) mode"**. In Diadem (stock shooting) mode the compositor does not run at all. |
| 2 | Input | event0 EV_KEY measurements [V]: Diadem mode = **0 events**, app mode (launcher in foreground, APP_INFO present) = wheel · trash · zoom · S1 · **MENU 514** received. **Trash can = 595** confirmed. ABT messages can be sent directly via glibc `libosal_uipc` [V]. The native APP_INFO's standalone effect is not isolated [?]. |
| 3 | Why SDCom worked only while ILCE Remote was running | ScalarDaemon permits connections only **after D2A (state 5)** [V]: Diadem `connect=-5`, after entering App List `connect=0`. **If a native process sends `ABT cmd=2 (SET_A)` to the arbiter directly, SDCom opens even without an Android app [V]** (but the stock state machine gets out of step — see the §3.3 warning). |
| 4 | Preview | Live view = VPH **YUV layer (AIF ch51)**, below OSD (ch53) [V]. SDCom `OpenCamera 0x1000` (no params) → `CameraStartPreview 0x1004` result code 0 [V], `GetVideoLayout 0x0604` = (0,0,640,480) [V]. Pixels do not come to the client (hardware plane). |

**Corrections (vs. existing documents)**
- `trackb_re_plan.md` §1 "Z-order: tail append → our window is on top" is **wrong**. The compositing loop `sub_67A7BC` draws the list in **tail→head** order (`sub_66FF7C`=list+4=tail, `sub_66FC7C`=node+4=prev) → **the window added later is at the very bottom**. To raise it, call `rglSetWindowParam` with `RglWindowParam+16` (order)=0 [V].
- `NATIVE_DEPLOY.md` §6 "Rigel libraries are bionic-only so a native process cannot" → **solved with a root bionic process (chroot /android) [V]**. The glibc side can be split off as a helper for SDCom/event0/osal (both can be run via the root backdoor).
- "Does the Rigel client need `WindowClientWrapper::Connect` (0x014b0455) first?" → **Not needed [V]** (rhello does not call it).

---

## 1. Rigel UX_DEBUG_CLIENT window (screen output)

### 1.1 Build/execution environment (for reproduction)
- Buildable on macOS without docker (scratch `re-rigel/src/`):
  - **bionic (Android 2.3)**: `arm-none-eabi-gcc -march=armv7-a -mthumb -mfloat-abi=softfp -mfpu=vfpv3-d16 -fno-short-enums -ffreestanding -fno-pic -c` + a custom `crt` (`_start: mov r0,sp; mov r1,#0; ldr r2,=main; adr r3,structors; b __libc_init`, structors 4 entries = `{-1,0}`) + `arm-none-eabi-ld --dynamic-linker=/system/bin/linker --hash-style=sysv` + `app/native/sysroot-android/lib/{libc,libdl}.so`. Declarations written directly instead of headers (bionic `signal`=`bsd_signal`, `RTLD_NOW`=0).
  - **glibc (camera /usr/lib)**: `zig cc|c++ -target arm-linux-gnueabi.2.17 -mcpu=cortex_a5` (use `gettimeofday` instead of `clock_gettime` so only the GLIBC_2.4 symbol version is generated), for C++ `-nostdlib++ -fno-exceptions -fno-rtti -fno-sized-deallocation` + sysroot `libstdc++.so.6`/`libgcc_s.so.1`, `-Wl,--allow-shlib-undefined`. **libsdcom has no libosal_uipc in NEEDED → `-Wl,--no-as-needed -losal_uipc` is mandatory** (otherwise `undefined symbol: osal_dynamic_id`).
- Execution: from the native root shell, `busybox chroot /android /system/bin/sh -c "LD_LIBRARY_PATH=/system/lib /a5k/rhello ..."` (binary in tmpfs `/android/a5k/`).

### 1.2 Minimal working sequence (rhello, [V])
```c
typedef struct { int w, h, fmt, rsv, slot; } WSImageBuffer;      // 20 B, slot = BufferManager slot (0..31)
hd = dlopen("/system/lib/libdihal.so", RTLD_NOW);                 // bionic dlsym searches only the handle's library →
hg = dlopen("/system/lib/hw/gralloc.diadem.so", RTLD_NOW);        //   dlopen the two libs separately
WSImageBuffer b[2]; int stride;
for i: ws_hal_alloc(640, 480, /*fmt*/1 /*RGBA8888*/, /*usage*/0x133, &b[i], &stride);   // → slot 6,7, stride 640(px)
for i: ws_hal_lock(&b[i], 0x133, 0,0,640,480, &va); draw; ws_hal_unlock(&b[i]);
_Z15registerBuffersP13WSImageBuffer(b);                            // global dword_F530 ← CreateNativeWindow copies it to msg+0x68
win = rglCreateWindow(NULL, "UX_DEBUG_CLIENT", 640, 480, 0, 0, 2); // type 0 (create) synchronous send
rglShowWindow(win, 1);                                              // type 1, status=1
rglGetWindowParam(win, p); p[16] = 0; rglSetWindowParam(win, p);    // order=0 → list head = topmost
loop { lock back buffer / draw / unlock; rglSwapBuffers(win, front, 0,0,640,480); }   // type 6 (post)
rglDestroyWindow(win); ws_hal_free(&b[1]); ws_hal_free(&b[0]);     // must be done on exit/signal
```
- Observed return values: alloc/free 0, create = pointer, show/set/swap = 1, getParam bytes `01000000 0000 0000 8002 e001 8002 e001 01.. 0000803f 0000803f` (status, x,y, w,h, sw,sh, order, scale 1.0f×2).
- `rglDI_flushVDF` (type 8) is not needed (no effect on Rigel output, server-side `dmpNativeSendWedgeCommands`). `rglWaitUpdate` (type 33) waits for a reply after rendering — it need not be used.

### 1.3 Required conditions (confirmed by tracing failure causes)
1. **usage bit `0x100` (GRALLOC_USAGE_HW_TEXTURE)** [V][S]. When the server registers a window buffer as a texture (`sub_6789E8`) it calls `ws_hal_lock(buf, 0x100, …)`, and libdihal `ws_hal_lock` succeeds only if `(slot.usage & 0x1F00)!=0 || (lock_usage & 0x1F00)==0`. Allocating with usage 0x33 makes the server lock fail → texture id 0 → **the window is in the list but nothing is drawn** (observed `tex=0,0` via pmem). Changing to 0x133 registered `tex=4,5` etc. and displayed.
2. **Rigel main surface attached = app (Scalar) mode** [V]. The render function `sub_67A7BC` skips entirely when `ctx(=WS+88)+8` (EGL surface) is 0 (`sub_679A24`). Observations:
   - Stock shooting screen (Diadem): `ctx+8 = 0`, panel OSD = stock GRM buffer (via PPF `0x8F758000/0x8F7EE000`, RGBA4444). A client window never becomes visible even if it enters the list (responses normal).
   - After MENU → Application → Application list: `ctx+8 = 0x00057c10` → compositing runs, our window is shown.
   - Main-surface attach/detach (type 64/65, `sub_67A324/67A2C8`) checks `getpid()==msg+0` (= the server itself) → **an external client cannot attach it directly** [S].
3. Queue/channel: client Communicator = its own receive "`UX_DEBUG_CLIENT_0`" (prefix → 0x014b04b4) + server "`UX_WINDOW_SYSTEM`" (0x014b04b3). There was no other occupant at runtime [V] (only the SF window `DI_ANDROID_APP` in the list).

### 1.4 Server-side facts (pmem measurement + decompile)
- WindowServer global = `dword_EF5A34` (IDA) → runtime `libObj base+0xEF5A34`. Fields: `+38/+40` 640×480, `+36` double-buffer toggle, `+68/+72` window list head/tail, `+76` reorder flag, `+78` render request flag, `+88` render ctx (vtbl `0xE5C450`, `+8` surface).
- List node (0x24 B): `+0 next, +4 prev, +12 → server-side window state (WindowMessage 192 B copy), +16/+20 texture id (buffer 0/1), +24 front selection`.
- Message dispatcher `sub_67B8FC`: type 0 add (`sub_67B0F8`, tail append, order=count−1), 1 show/param (`sub_67B33C`: on `+88` reorder, reinsert at the order position via `sub_67B2E6` → `sub_67B3E4` renumbers 0,1,2… from head), 2 getParam, 3 resize, 4/5 Show/HideScreen, 6 post (dirty rect + front idx), 32 destroy, 33 waitUpdate, 64/65 attach/detach (server pid only), 128/130 ignored, 133/134 server callbacks, otherwise → vtbl+48 (`sub_67A0DC`: 7 setId, 8 flushVDF, 135 OSD gain).
- **Render trigger** (`+78`): type 1 (status≠0), type 4/5, type 0/3/6 with that window's status≠0 (`sub_67B8B4`), type 33. That is, **a single post (type 6) is itself a render request** — no separate flush needed.
- Render `sub_67A7BC`: iterates tail→head; for each window with `status(+8)!=0` it registers the buffer texture (first time only), color = `(f28·f32, f28·f32, f28·f32, f28)` (f28 = `msg+28` opacity, f32 = `msg+32` brightness, default 1.0), `u16 msg+36` = blend-mode argument (`sub_6793D6`) [?], destination rect = window (x,y,sw,sh).
- WindowMessage (192 B) supplement: `+0` (server-only pid), `+4 type`, `+8 status`, `+12/14 x,y`, `+16/18 w,h`, `+20/22 scaled w,h`, `+24 order(u8)`, `+28 f32 opacity`, `+32 f32 brightness`, `+36 u16 blend`, `+44 name[32]`, `+80..86 dirty`, `+88 reorder(u8, server-computed)`, `+89 front`, `+92/+96 a5/a6`, `+100 nbuf`, `+104 WSImageBuffer×2`, `+144 client type(0=full copy,1=type/status only)`, `+148`, `+164 response result(0=OK)`.
- **RglWindowParam (0x50 B) = WindowMessage+8..+0x58**: `+0 status, +4 x,y, +8 w,h, +12 sw,sh, +16 order, +20 opacity f32, +24 brightness f32, +28 blend u16, …`. `rglSetWindowParam` does not overwrite status (keeps the current value) → sends type 1.

### 1.5 Pixel format / alpha [V]
- Memory byte order **R,G,B,A** (GL_RGBA/UNSIGNED_BYTE; server `glTexImage2D(…,0x1908,0x1401)`). As a u32 LE literal, `0xAABBGGRR`. stride = 640 px.
- alpha 0 pixels → the window below shows through (per-pixel blending works). An alpha 0x80 red (`0x800000FF`) appears as solid red on a black background → **premultiplied (ONE, 1−SRC_ALPHA) blend presumed [?]** → for translucency it is safest to premultiply RGB as well when writing.
- Content updates on every post were confirmed (FRAME counter increments) [V] → the server binds the texture directly to the buffer (not a one-time copy).

### 1.6 hello Rigel evidence
- `app/docs/img/trackb_hello_rigel.png` — native window composited topmost over App List (Android launcher) (the launcher shows through the transparent region).
- `app/docs/img/trackb_hello_rigel_scalar_noapp.png` — only the native window shown in Scalar mode without an Android app (§3.3 state).
- Original screen dumps: scratch `re-rigel/r3/top1.png`, `re-rigel/r3/blackmode.png`. Server state dump example (pmem):
```
list head=000c71f8 tail=0002a948
[0] tex=6,7  status=1 order=0 name='UX_DEBUG_CLIENT' buf0={640,480,1,0,6} buf1={640,480,1,0,7}
[1] tex=2,3  status=1 order=1 name='DI_ANDROID_APP'  buf0={640,480,1,…,0} buf1={…,1}
```

### 1.7 Remaining [?]
- Effect per value of blend mode `+36`/opacity `+28`, whether premultiplied (can be settled with one test pattern).
- Slot reuse: the server keeps a per-slot vaddr cache (`sub_6D26D0`) → if a client frees and then reallocates the same slot at a different physical address, there is a stale-mapping risk [?]. Recommend holding 2 buffers fixed for the process lifetime.
- Other sizes/positions (partial windows, 853×480 logical-resolution squeeze) are untested.
- The panel EVF/HDMI output path (line OSD ch54) is unconfirmed.

---

## 2. Input: `/dev/input/event0` + ABT

### 2.1 Measurements (keyprobe `cap`, HMP `sendkey <k> 300`) [V]
| State | Received |
|---|---|
| Diadem (stock shooting screen) | **No keys at all** (wheel/OK/trash/MENU/playback/zoom/S1 all handled by the stock UI) |
| App List (Android launcher in foreground, the launcher notified AppInfoReceive) | ←105 →106 ↑103 ↓108, **trash 595**, zoom 611/610 (repeated press+release, stop 645), S1 = 516+517 simultaneously, on release 516/517 released + `530 value=0` |
| §3.3 state (Scalar mode entered by external SET_A, no Android app) | 0 events (still 0 even after sending ABT cmd 3) |
- Trash key = **595 (0x253)** confirmed (corrects NOTES' "530 presumed"; 530 value 0 is a tail event accompanying S1 release).
- On the emulator `t` (tele) → 611, `w` (wide) → 610. Opposite of NOTES §10.5 (T=610/W=611) → whether this is an emulator key-mapping issue or a real-device recording issue [?].
- S1 (half-press) in app mode **triggers app exit (A2D)** — pressing `s` in the launcher gave `arbiter cmd=4 → setState 5 → diadem` (logcat). If the app does not own the keys, the engine returns to Diadem on S1/playback/MOVIE.

### 2.2 arbiter protocol (logcat `DAConnectionManagerService-JNI` + static) [V][S]
- Message: queue `0x01490411`, 436 B, header word (msg−4)=a7, layout as in `trackb_re_plan.md` §4 (re-confirmed: libarbiter_proxy `ABT_set_state` @0xb74 disassembly). **Directly sendable** with glibc `libosal_uipc`'s `osal_valloc_msg_wait(0x01490411,&m,0x1B4,1)` + `osal_snd_msg` [V] (keyprobe `abt`, `snd=0`).
- Normal lifecycle (observed): at boot Android `setState(6 BOOT_CMP)` → on App List entry **im.elf sends cmd 2 (SET_A)** (`SensorArbiterObserver: update state --> android`) → launcher onResume `AppInfoReceive` → JNI `ABT_set_state(3,…)` (`resume:pkg:cls:`) → the arbiter re-delivers cmd 3 to observers (`arbiter callback: cmd=3 / receive appinfo, do nothing`) → on exit im.elf cmd 4 (EXIT) → after Android activity cleanup `setState(5 EXIT_CMP)` → `update state --> diadem`.
- Stock sender a7: im.elf/libObj uses `0x0088044D` (`sub_38D42C`/`sub_7098E0` literals), viewUnified8 `sub_13560` uses cmd 6, Android uses `0x98`. libObj `ScalarView` (`sub_38D934` @0x38db5a, `ScalarView::EventHandler` @0x38e1cc) **resends the saved 436 B ABT record (including pkg/cls/key/keyinfo) as is** (SCALARBASE "ABT_CMD_SET_A", "skip ABT_CMD_SET_A" if `byte_EEDB84` is 0).

### 2.3 ABT cmd 3 (APP_INFO) and all keys [V partial]
- In normal app mode (App List, with the launcher having already sent its own AppInfo, r6), additionally sending `cmd=3, flag=0, keyinfo={~0×4,0x7FFFDFFF}, a7=0x98` from keyprobe → the arbiter re-delivered it to observers (`arbiter callback: cmd=3`) → the **MENU pressed next arrived on event0 as `514` 1/0 (+530 0)** [V]. The same key was also delivered to Android as `scancode=514 keyCode=82` and the launcher exited itself (`setState 4→5`, back to diadem) — this is the launcher app's behavior, not the engine's. Playback/MOVIE are unconfirmed as they came after the launcher exited.
- Since both the launcher's own AppInfo and our AppInfo existed, "whether **native ABT alone** opens all keys" is not isolated [?]. What is certain: in app mode + (someone's) APP_INFO state, even MENU arrives on event0. In the Diadem state or an out-of-step state (§3.3), sending cmd 3 yields 0 events.
- In the Diadem and §3.3 states, cmd 3 → event0 0 events, the stock UI keeps handling keys [V].
- Practical conclusion: all-keys path = **app-mode entry + APP_INFO**. The NATIVE_DEPLOY §4 configuration — the launcher APK keeps the foreground as a transparent Activity (swallowing keys and not exiting) while the native UI reads event0 — remains valid. The native sending cmd 3 directly is additionally harmless (no side effects observed).

---

## 3. SDCom connection conditions

### 3.1 Observations [V]
| State | `sdprobe 2 0x000d 0x0009` |
|---|---|
| Diadem shooting screen | `connect = -5` |
| After App List entry (launcher) | `connect = 0`, `0x000d` → id97 = `0x1000a` (1.10), `0x0009` → id69 = 2 |
| After external SET_A (§3.3) | `connect = 0`, id69 = 3 |
- That is, on the real device "it worked only while ILCE Remote was running" = **because D2A (ScalarDaemon state 5) occurs only on app-mode entry**. Component ID 2 is used as is; parallel connections are OK even if the app holds its own connection (consistent with `trackb_re_plan` §8).

### 3.2 D2A trigger
- Stock: im.elf sends cmd 2 (SET_A) to the arbiter on App List entry → ScalarDaemonIf::onD2ARequested (observer) → SDCom open.
- **Native direct [V]**: keyprobe sent `ABT cmd=2, flag=0, a7=0x98` and 5 s later `connect=0`. Android reacted to cmd 2 with `setState 4 → 5` immediately (no app to run → exit) — yet ScalarDaemon stayed open, and the stock UI (Diadem screen · menu) kept working.

### 3.3 ⚠️ Side effects of an external SET_A (forbidden on a real device)
- After an external SET_A, re-entering App List from the menu makes im.elf hand over to ScalarBase and attach the main surface, but it **does not send cmd 2 again** (it already considers the state android) and the Android launcher does not appear → **black screen, 0 keys, no way back to stock** (emulator). In this state the native Rigel window displayed normally on its own (the second figure in §1.6) — that is, "Scalar mode without Android" really exists, but currently it is **obtained by breaking the state machine**.
- Using this path on a real device may leave no recovery other than a power restart → **forbidden under CLAUDE.md §1 (reboot recovery works but remote recovery is impossible)**. The official path is normal App-mode entry via the launcher APK.
- The correct standalone entry (the message that makes im.elf attach ScalarBase + surface without Android) is [?] — clues: libObj `ScalarView`/`SCALARBASE` (`sub_38D934`, `byte_EEDB84`, `dword_EEDB7C=2`), viewUnified8 `sub_1358A` (cmd 6/BOOT), arbiter.so `ABT_S` state enum.

### 3.4 Client recipe (unchanged, re-confirmed by measurement)
`SDComIPC(listener)` → `connect(0x1540432, 2)` → `createNewTransactionId` → `createNewMessage(0x1540432, 5, tx)` → `setMessageId` → (`addParam`) → `sendSync(msg,&rep,5)` → response param id1 = result code. The object-size constraints · signal-disconnect rules (NOTES §10.9) are retained.

---

## 4. Preview / live view

### 4.1 Observations [V]
- Panel = two VPH layers: `0xF3440144 = 0x01000233` (bit0 YUV on, bit1 OSD on). YUV = AIF ch51 `0xF3441220` base `0x8CE00000`, line 0x400, 8-bit luma (+C) — contains the emulator `lv-source=bars` bar luma (`0xbf…`). OSD = ch53 `0x8F758000` (16bpp), alpha-composited on top.
- SDCom in Scalar mode (§3.3): `OpenCamera 0x1000` (**no parameters**, same as the Android HAL `SDComMsg_Basic(a1,4096,0)`) → 0, `CameraStartPreview 0x1004` → 0 (before OpenCamera, result 2 = camera not open), `CameraGetParameters 0x1002` when not open → 2. `GetVideoLayout 0x0604` → id1542=0, 1543=480, 1544=0, 1545=640 (looks like y,h,x,w order [?]).
- Conclusion: live-view pixels do not come to the client but go directly to the YUV hardware plane. Our UI is structured to show it through the **transparent (alpha 0) region of the Rigel window**.

### 4.2 Remaining [?]
- A screen-dump proof that the YUV actually shows through beneath the Rigel composite is incomplete: in app mode the SF window (`DI_ANDROID_APP`, the launcher screen = opaque) lies beneath our window and hides the YUV. The experiment (setting the SF window status=0 in server memory) was interrupted by an engine oops. In the real launcher-APK approach, the **launcher Activity must use a transparent theme** (same structure as ILCE Remote showing the live view).
- `CamseqGetPreviewFrame 0x0127`/`StartYUVAreaGet 0x0603` are untested.

---

## 5. Experiment environment notes / reproduction tools
- Scratch `/private/tmp/claude-501/…/scratchpad/re-rigel/`: `src/rhello.c` (Rigel), `src/keyprobe.c` (event0 capture + ABT send), `src/pmem.c` (dumps WindowServer/window list via `/proc/147/mem`), `src/sdprobe.cpp` (copy of the app/native original, only the headers changed to C headers), `src/mkb.sh` (bionic), `src/mkg.sh` (glibc), `bcrt.S`, `font57.h`.
- Emulator run: `A5K_SHELL=46491 … ./run.sh -display none -monitor tcp:127.0.0.1:46490,server,nowait -global cxd90014-aif.lv-source=bars -trace dmp_smaph_job`. Whether compositing happened can be counted via `-trace dmp_smaph_job`'s `p3d-draw <target>` (OSD target `0x8d7b0500`, SF GL target `0x8d858080`).
- Cautions: (1) If a line with an unterminated quote is left in the UART shell, every subsequent a5kshell call gives "no shell" — recover by sending `\x04\x03\n` to the socket. (2) Under host load (load ~40), App List entry/key mashing caused the engine oops `PC 0x4394aa4c, liro-kliro_113` (= `emulator/docs/RE_ENGINE_OOPS.md`, emulator vCPU starvation issue, unrelated to firmware/our code) 3 times → dropped to the Sony Exception monitor prompt. (3) The menu tile screen discards keys while loading → wait 6–8 seconds before operating.

## 6. Next steps (priority)
1. Isolation experiment on whether playback 207/MOVIE 515/zoom directions arrive on event0 without the launcher's AppInfo (native cmd 3 only, instead of a transparent launcher) (§2.3).
2. Transparent-Activity launcher + rhello → screen dump of OSD compositing over the live view (§4.2).
3. Settle the blend/opacity fields (§1.7).
4. RE of the standalone Scalar-entry message (§3.3 clues) — if successful, the Android launcher becomes unnecessary.
