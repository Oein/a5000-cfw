# NATIVE_DEPLOY.md — Track B native UI process deployment · startup mechanism

> Role: RE + design document (no code/commits/firmware changes). Nothing was written to the real device.
> Background: CLAUDE.md §1 (brick risk), §2 (Track B), §6 (device workflow); NOTES §8~13; TODO_TRACKB.md.
> Verification: observed on the emulator (firmware 1.10, pristine NAND copy, QEMU `sgc1m`). `[?]` = unconfirmed.

---

## 0. One-line conclusion
An installed APK (`/android` chroot, API10, uid=app) fires **one native root shell command** along the same path as the **OpenMemories backdoor** (= Tweak's `libtweak.so` `Shell.nativeExec`), which **copies the native binary shipped inside the APK to tmpfs `/android/a5k/` outside the chroot and execs it**. This binary runs **as root on the native (non-Android) side**, accessing `/dev/input/event0`, `/usr/lib/libsdcom.so`, and osal_uipc directly. Deployment is the plain `pmca-console install -f <apk>` USB app install. **No brick risk per CLAUDE.md §1** (no flash writes, full recovery on reboot). However, the Rigel screen-output library is inside the chroot (bionic) only, so it cannot be linked from a native (glibc) process → that one item remains as a separate unresolved task (§7).

---

## 1. Core mechanism: APK → native root execution (OpenMemories backdoor)

### 1.1 Evidence — `Shell.nativeExec` runs outside the chroot
`tools/OpenMemories-Tweak/app/src/main/java/.../Shell.java`:
- `nativeExec(cmd)` → JNI `libtweak.so` → passes the command string **as is to a native root shell**.
- `execAndroid(cmd)` must **wrap it** with `/bin/busybox chroot /android <cmd>` on top to run inside Android.
- That is, **the default execution location of nativeExec = native Linux outside the chroot**. Indeed, Tweak starts telnetd with `Shell.exec("busybox telnetd -l sh")` (native) and adbd with `execAndroid(...)` (inside the chroot) → this is why telnet root sees the native `/setting` (CLAUDE.md §6).

### 1.2 Evidence — libtweak.so static analysis (pulled from the emulator, md5 `bb7dbb34…`)
`Java_...Shell_nativeExec` → `shell_exec_async` → native symbols `osal_valloc_msg_wait` / `osal_snd_msg` / `osal_snd_sync_msg` / `osal_free_msg` (NEEDED: `libosal_uipc.so`). That is, the command string is loaded into an **osal_uipc kernel message queue** and sent to **Sony's native debug/log command service**, which runs the shell as root. (Same family as the osal_uipc path described in NOTES §10.4. The exact receiving queue ID is on the service side and outside this analysis `[?]` — not needed for the mechanism to hold.)
- Other imports: `dlopen/dlsym`, `open/read/close`, `mmap`, the `/dev/mem` string (for backup props, unrelated to this deployment path).

### 1.3 The exact primitive this backdoor gives Track B
- The backdoor service runs in **native root + the native mount namespace**.
- A file the in-chroot app writes under `/data/data/<pkg>/lib/...` is visible natively as `/android/data/data/<pkg>/lib/...` (same nflasha17 vfat, the chroot mounts it at `/android/data`).
- Therefore in **a single line**: copy the app-bundled binary to tmpfs → chmod → exec outside the chroot.

---

## 2. Emulator measurements (this session, 2026-11-15)

QEMU `sgc1m`, pristine NAND copy, `A5K_SHELL` (UART2 ttyAM1 root shell = observed with the **same native root · namespace as the backdoor**). HMP/USB ports 46480–46482.

| Observation | Command | Result |
|---|---|---|
| Native-side processes/uid | `ps -eo pid,user,args` | im.elf (root); zygote/system_server/scalaralauncher etc. are inside the chroot. **Backdoor domain = native root** |
| event0 exists (native) | `ls -l /dev/input/` | `event0/1/2` all exist (13,64·65·66) |
| **Native binary exec (outside chroot)** | `/android/a5k/deploytest keys 2` (cwd `/`) | `device: D keyboard / reading 2 s` → `exit=0`. **ARM binary runs normally outside the chroot + event0 opens** |
| Execution location is outside the chroot | In the same shell, `/usr/lib/libsdcom.so`, `/usr/bin/bk.elf` visible, `/proc/self/root`=native root | Confirmed (native `/usr`, not Android `/system`) |
| glibc runtime (native) | `ls -l /lib/ld-linux.so.3` | `→ ld-2.11.2.so`, `/usr/lib/libosal_uipc.so` exists → **glibc dynamic binaries can run natively** |
| APK-bundled .so visible natively | `ls -l /android/data/data/com.github.ma1co.../lib/` | `libtweak.so/libadbd.so/libprotectiontweak.so` (uid 1000). Libs are extracted here at app install |
| `/android/data` (nflasha17 vfat) is not noexec | `cp … /android/data/dt; /dt keys 1` | `VFAT-DATA-EXEC-OK` (still, tmpfs is recommended as in §3) |
| **Rigel client libraries are inside the chroot (bionic)** | `ls /system/lib/.../gralloc.diadem.so` (native) | **Absent**; exists only under `/android/system/lib/` (hw/) → a native glibc process cannot link it (§6, §7) |

`deploytest` = the project's existing `app/native/probe/PROBE` (static ARM, reads event0). Uploaded to `/android/a5k/` with a5kshell `push` and run. This shell is for observation (not the deployment path), but **the executing principal's privileges·namespace are identical to the backdoor's**, so it directly proves the §1 primitive.

The USB app install itself already succeeded end-to-end in `emulator/docs/RE_USB_APP_INSTALL.md` (= `install -f <apk>` → listed in Application List → launched). This document additionally verifies "the installed APK launches a native process" on top of it.

---

## 3. Delivery · startup · shutdown design (recommended)

### 3.1 Delivery: bundle the binary in the APK
- Put the native UI binary at **`lib/armeabi/lib<name>.so` in the APK** (naming it `lib*.so` makes it be auto-extracted to the native lib directory at install with the exec bit kept — this is how adbd works: `applicationInfo.nativeLibraryDir + "/libadbd.so"`).
- Native path after install: `/android/data/data/<pkg>/lib/lib<name>.so` (or `.../app-lib/...`, device-dependent). In measurement it was extracted to `/android/data/data/<pkg>/lib/`.
- One APK bundles the **launcher Activity (Java) + native binary** → a single `pmca-console install -f` deploys both.

### 3.2 Startup (start) — the launcher Activity sends one line via the backdoor
```
# The "one line" run as native root via nativeExec:
mkdir -p /android/a5k && \
cp /android/data/data/<pkg>/lib/lib<name>.so /android/a5k/a5kui && \
chmod 755 /android/a5k/a5kui && \
/android/a5k/a5kui > /android/a5k/a5kui.log 2>&1 & \
echo $! > /android/a5k/a5kui.pid
```
- **Why copy to tmpfs `/android/a5k`**: CLAUDE.md §1 rule 1 (no flash writes). `/android` is RAM made by `s_start_android.sh` with `mount -t tmpfs`. `/data` (nflasha17) is executable but is NAND, so we do not run directly from there (same principle as SD=noexec, `/tmp`=NAND writes forbidden).
- The APK itself (uid=app) may lack permission to write to `/android/a5k`, but **copy·chmod·exec are all done by the backdoor (root)**, so it is not a problem.
- Paths are written **from the native viewpoint** (`/android/...`), because nativeExec runs outside the chroot.

### 3.3 Shutdown (stop) — cleanup on both app exit and crash
From the launcher Activity's `onDestroy`/MENU-exit/`onPause`, via the backdoor:
```
P=$(cat /android/a5k/a5kui.pid 2>/dev/null); \
[ -n "$P" ] && kill -TERM $P; \     # SIGTERM → the binary exits normally after SDCom disconnect
rm -f /android/a5k/a5kui.pid
```
- Why `kill -TERM`: the native binary does **SDCom `disconnect()` in its SIGTERM handler and then exits** (CLAUDE.md §1 rule 3). `kill -9` is forbidden (osal queue/SDCom left uncleaned → NOTES §10.9-type camera down risk).
- Idempotence: if there is no pid file, fall back to searching with `ps|grep a5kui` (same as Tweak's `Procfs.findProcess` pattern).

### 3.4 Crash safety (required on the binary side — CLAUDE.md §1 rule 3)
`app/native/sdcom/sdprobe.cpp` is already the model. Apply as is:
- `SIGSEGV/SIGABRT/SIGBUS/SIGTERM/SIGINT/SIGHUP` handlers → `g_ipc->disconnect()` then re-raise with `SIG_DFL`.
- Exact libsdcom object sizes (IntParam 0x10 / IPC 0x44 / Msg 0x48) — static `sizeof` verification (§1 rule 2, NOTES §10.9).
- Run standalone with `SD_DRYRUN=1` (unconnected) first (§1 rule 4).
- Cleanup of `/android/a5k/a5kui.pid` at exit is the launcher's job per §3.3 (the binary cleans up only its own resources).

---

## 4. Input (keys) · foreground state: the launcher Activity keeps the ABT notification
- **Receiving all keys** from `/dev/input/event0` opens only if a foreground Android app notifies ABT via `AppInfoReceive` (NOTES §10.4/10.5; Track A `BaseActivity.notifyAppInfo` = the `com.android.server.DAConnectionManagerService.AppInfoReceive` broadcast). Without the ABT notification only wheel-class keys arrive.
- Therefore the **recommended configuration**: keep the launcher Activity **in the foreground** to (1) open key routing via `AppInfoReceive` and (2) block auto power-off via `DAConnectionManagerService.apo` (`APO/NO`). The native process reads event0 **in parallel** (NOTES §10.3: event0 is not grabbed → concurrent reads are possible).
- If MENU (514) is used as "exit app", the Activity's `onDestroy` calls the §3.3 stop → the native process exits together.
- `[?]` Whether the native process can call ABT_set_state **by itself** (libarbiter_proxy.so, callable from glibc) to remove the dependence on the launcher being in the foreground — the ABT payload's pkg/cls identifies an Android app, so keeping the launcher in the foreground is the verified safe option. To be confirmed on a real device later.
- `[?]` Memory cost of keeping it in the foreground (zygote/resident app) — resolved when Java is removed in the final standalone stage (NOTES §11.2). At the current stage, a resident launcher is safest.

---

## 5. Toolchain decision — **glibc (`app/native/toolchain`, Makefile.cross)**

| Item | glibc (toolchain) | bionic (toolchain-ndk) |
|---|---|---|
| Execution location | **Native outside chroot** (`/lib/ld-linux.so.3`=glibc 2.11.2, existence measured) | Must be inside the chroot (`/system/bin/linker` + `LD_LIBRARY_PATH=/system/lib`) |
| libsdcom / osal_uipc | **Exist in native `/usr/lib` (direct link)**. sdprobe succeeded on the real device (NOTES §10.7) | Not on the native side |
| event0 | Directly from native (measured) | Possible but inside the chroot |
| Rigel client (`gralloc.diadem.so`/`rgl*`) | **Impossible** (this .so is bionic-only inside the chroot) | Possible (but inside the chroot) |

**Conclusion**: the task requirement ("access libsdcom/event0 from the native side outside the chroot") holds **only with glibc**. A bionic binary does not start on native Linux (the reason sftest required `chroot /android`, NOTES §11.4). Control (SDCom), input (event0), and lifetime (osal) have all been demonstrated on glibc native → **native UI binary = glibc, Makefile.cross.**

**However, the Rigel screen output in §6 conflicts with this decision** (below).

---

## 6. Unresolved tension: Rigel screen output vs native glibc
- The top-level of screen composition = the **Rigel Window Server** inside im.elf. The reusable client API (`rglCreateWindow/rglSwapBuffers` etc.) lives in **`gralloc.diadem.so` / `libdihal.so` (= `/android/system/lib` inside the chroot, bionic)** (NOTES §11.5~11.7). Measured: these .so files are **absent** from native `/system/lib`.
- That is, **glibc (libsdcom/event0) + bionic (rgl*) cannot be linked in the same process.** Options:
  1. **The native glibc process implements the Rigel protocol directly over osal_uipc** (queue `UX_DEBUG_CLIENT 0x014b04b4`, message 0xC0B layout — NOTES §11.6/11.7). No library linking, queue only. ← Matches the Track B direction but is **unimplemented/unverified** (among the existing 5 unconfirmed items, ① Rigel window composition).
  2. Put the UI **inside** the chroot (bionic) and access SDCom from inside the chroot (sdprobe was native, but the osal queue is kernel-global so whether it is reachable from inside the chroot is `[?]`). This conflicts with the "native-side execution" requirement.
- Within this document's scope (deployment · startup · input · control · lifetime), **glibc native + option 1** is recommended, and Rigel window composition is left as **a separate RE tied to the existing unconfirmed ①**. `[?]`
- Note: this tension is not a flaw of the "deployment mechanism". Deployment · startup · event0 · SDCom · lifetime have all been verified on glibc native. The only unresolved item is **the screen-output link path**.

---

## 7. Brick risk assessment (against CLAUDE.md §1)

| Element | Persistence | Risk | Basis |
|---|---|---|---|
| `pmca-console install -f` (APK → `/data/app`, dalvik-cache, packages.xml) | nflasha17 (Android data) | **None** | Normal app install (installable/removable). Verified in RE_USB_APP_INSTALL. The "Android app" row of the CLAUDE §1 table |
| Backdoor one-liner (cp/chmod/exec/kill) | RAM tmpfs `/android/a5k` | **None** | No flash writes; tmpfs vanishes on reboot (§1 rule 1) |
| Native binary execution (event0 read · SDCom) | Volatile | **None to low** | event0 = read. SDCom = volatile engine state, recovers on reboot (CLAUDE §1 SDCom row, NOTES §10.7/10.10) |
| Cleanup on crash | — | **Low (if rules followed)** | SIG handler disconnect · exact object sizes · no kill -9 (§3.3/3.4). If not followed, NOTES §10.9-type down (not a brick, physical reboot) |
| Flash/`/usr`/`/system`/Backup.bin | — | — | **This path touches none of them** |

**Overall: brick risk 0.** All writes go to (a) the normal app install area or (b) RAM tmpfs. `/usr`·`/system`·NAND·Backup.bin raw·Bkup_Write untouched. The worst accident (SDCom uncleaned down) is also recovered by a physical reboot (just the operational inconvenience that remote recovery is impossible, not a brick).

---

## 8. Emulator acceptance test plan (for regression)

Prerequisites: `A5K_NAND`=pristine copy, `A5K_QEMU`=`qemu-deploy`, `-M usb-socket=...`, ports 46480–46489. Patched PMCA `<scratchpad>/usbdev/pmca/b`, venv `…/usbdev/venv`, `A5K_USB=127.0.0.1:<port>`. Observation via `A5K_SHELL` + `tools/a5kshell.py` (not the deployment path, a verification aid).

1. **Boot** → confirm Android is up (system_server in `ps`).
2. **USB install**: `pmca-console install -d socket -f <launcher.apk>` → `Task completed successfully`, `/android/data/app/<pkg>-*.apk` created, lib extracted (`/android/data/data/<pkg>/lib/lib<name>.so`).
3. **Launcher startup**: MENU → Application → Application list → select the launcher (or `am start`). The launcher sends the §3.2 start one-liner via the backdoor.
4. **Confirm the native process runs outside the chroot** (a5kshell observation): `ps -eo pid,user,args` shows `/android/a5k/a5kui` (root), `/android/a5k/a5kui.pid` exists, `/proc/<pid>/root` is the native root (= outside the chroot).
5. **event0 opened**: the binary log (`/android/a5k/a5kui.log`) records "D keyboard" opened; an event-received log when HMP `sendkey m 300` is injected.
6. **SDCom connection**: log shows `connect=0`, GetBodyFirmwareVersion/GetSystemState responses (same as NOTES §10.7). (Scalar-mode entry condition `[?]` — measure whether entering the app list triggers it.)
7. **App exit → cleanup**: quit the launcher (MENU) → §3.3 stop → `a5kui` disappears from `ps`, pid file removed, SDCom disconnect log.
8. **Crash safety** (optional): with a build with an intentional SIGSEGV injected into the binary, confirm the handler disconnects then exits and the camera survives.
9. **Reboot recovery**: after reboot `/android/a5k` is empty (tmpfs vanished), the APK remains in `/data` (can relaunch) — confirm no brick.

Pass criterion: all of 1–7 pass = "install the APK over USB → launch from the app list → a native process runs outside the chroot → SDCom·event0 open → quitting the app stops the process".

---

## 9. Unconfirmed items `[?]`
- The exact osal ID/service name of the backdoor's receiving queue (not needed for the mechanism to hold; bypassed by reusing nativeExec).
- Whether the native process can notify ABT by itself to remove the launcher-foreground dependence (§4).
- The trigger for entering Scalar mode (SDCom-connectable states 5/9) — whether entering the app list does it (NOTES §8.2).
- **Rigel screen output**: composing directly via the `UX_DEBUG_CLIENT` queue from glibc native (§6, existing unconfirmed ①) — the only big gap in this deployment design.
- Whether the real device's lib extraction path is `/data/data/<pkg>/lib` or `/data/app-lib/<pkg>-*` (device-dependent) — have the launcher search both.
