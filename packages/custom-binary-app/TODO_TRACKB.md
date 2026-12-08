# TODO_TRACKB.md — Track B (native) migration work ledger

> Collects only the work that is impossible with Track A (Android app), or that needs a native process / direct engine access, and therefore **must be done in Track B**.
> For background and architecture see CLAUDE.md §2 (Track B) and NOTES.md §8~13. For brick-safety rules see CLAUDE.md §1.

## 1. Image DB recovery — the recovery execution itself is impossible in Track A + progress bar (migrated 2026-11-13)
- **⚠️ The recovery execution itself is impossible in Track A**: the class `com.sony.scalar.sysutil.didep.Media` **does not exist in this a5000 (ILCE-5000) runtime** → calling it throws `NoClassDefFoundError` (confirmed on the real device 2026-11-13). It exists in the OpenMemories stubs only for compilation. So the app cannot call `prepareRecovery/execRecovery`. (The app was changed to show only a "native-only — unsupported" notice.) Stock recovery is performed inside im.elf by `M_BRO_REPAIR` (an MWF command) → to run it, **Track B must find a path that sends the recovery command to im.elf over SDCom/IPC**. (`re/scalar/message_ids.tsv` has no recovery message → additional RE needed.)
- **Progress bar / remaining time (once recovery becomes possible)**: progress / estimated time / remaining time are **exclusive to the inside of the camera engine process (im.elf)**. They are not exposed anywhere — SDCom message IDs, the Android framework, or system properties (exhaustive grep found 0 hits, confirmed by RE). `didep.Media.RecoveryListener` has only 3 stage callbacks (Required→Prepared→Finished), no %.
- **Native sources (locations confirmed by RE)**:
  - Progress: `PARAMID_REPAIR_PROGRESS_RATE` → libObj `M_BRO_REPAIR` model member `m_progressRate` → view `PAS_BarProgress::setProgress(uint)`.
  - Three estimated times: `PARAMID_ESTIMATED_TIME` / `DEL_ESTIMATED_TIME` / `REG_ESTIMATED_TIME` → `m_chkTime/m_delTime/m_regTime` (libObj offsets 0xA4/0xA8/0xAC) → the view formats them as `${v1:02}:${v2:02}:${v3:02}`.
  - Status registers: `SET_STATUS_ID_DB_FOR_BROWSE_CHECKING / REPAIRING / REPAIRED` (status registry inside im.elf).
  - UI references: `viewUnified4.so` `ViewManualRepairForPlay`, Layouts `RECOVERY_CONFIRMATION/EXECUTION/COMPLETE`, `CHECKING_DATABASE`.
  - Evidence: `re/ida/libObj.so.c` 739340–739420/740595–740630, `re/ida/libObj.so.strings.tsv` ~22294–22470, `re/ida/viewUnified4.so.names.tsv` 3853–4829.
- **To do**: in the Track B native process, subscribe to engine events / the status registry, read `m_progressRate` and the estimated times, and render our own progress bar. (Track A was implemented with an endless "Restoring…" overlay as a substitute.)

## 2. Features not exposed by CameraEx — SDCom side channel (partly possible in Track A too, but native confirmation needed)
- Peaking (setting IDs 54/55), zebra (194, live is VDF 0x59000E), AF illuminator (16), Premium Auto (Superior Auto), and other items CameraEx does not open.
- The mapping of setting name ↔ SDCom param ID is unconfirmed (numeric IDs) → must be confirmed by observation, via dumps / Backup.bin diffs before and after toggling the stock menu. Maps: `re/scalar/{message_ids,request_params,camera_params}.tsv`.

## 3. Five key unresolved Track B items (CLAUDE.md §2, NOTES §8~13)
- [ ] Rigel UX_DEBUG_CLIENT window composition (queue 0x014b04b4) — screen output of our UI process.
- [ ] Acquiring preview frames (VDF video plane, live view).
- [ ] Measuring evdev event IDs (/dev/input/event0).
- [ ] ABT reception of all keys (AppInfoReceive→ABT_set_state).
- [ ] WBI cold boot.

## 4. Final goal (only after sufficient verification; the only real brick risk)
- Replace the stock camera app in `/system` + regenerate WBI + boot trimming. **Do not start** until NAND backup, recovery path, in-person presence, and full verification are in place.

## 5. Video playback (confirmed impossible in Track A on 2026-11-13 → mandatory in Track B)
- **Symptom**: playing an MP4 (AVC) in the gallery single view causes a **hard reset** of the device (no remote recovery; a physical reboot is required). All 4 paths reset on the real device:
  1. `android.media.MediaPlayer` (stagefright/OMX) — reset
  2. `com.sony.scalar.media.MediaPlayer` + `setDisplay(holder)` + `setZOrderOnTop(true)` — reset
  3. The above without `setZOrderOnTop` (hole-punch push-buffer) — reset
  4. Also without `setDisplay` (no surface passed; same sequence as Sony's reference `MediaPlayerManager`: reset→setDataSource→prepare→start) — **reset**
- **Cause (confirmed)**: the HW video decoder (VDF plane) is exclusively owned by the im.elf/MprIf engine. The scalar MediaPlayer is routed through `libmediaex.so` IMediaPlayerExService→MprIf, but calling prepare/start **from inside the window of our Android app process** makes the VDF plane collide with Android composition → kernel/engine goes down. The reference app (srctrl) works because it runs in the stock native rendering context. So it is structurally impossible at the Android view layer (unlike photo HW decode, which works with a single OptimizedImage overlay, movies need ownership of the dedicated VDF plane).
- **Track A currently**: guarded by `Gallery.MOVIE_PLAYBACK_ENABLED=false` — pressing OK only shows the message "Movie playback is in preparation" (prevents the reset). Thumbnails (.THM), deletion, and navigation work normally. The scalar playback code (startPlayback) is left as a reference for Track B.
- **Track B to do**: from the native process (Rigel/MprIf), call `MprIf::PlayMovie` (libmpr.so) directly to play onto the VDF plane. This is the same plane-ownership problem as "acquiring preview frames (VDF video plane)" in §3 → tied to solving that.
- **Evidence**: `rootfs_usr/lib/libmpr.so` (MprIf::PlayMovie/ResumePlayMovie/CancelPlayMovie), `firmware/.../lib/libmediaex.so` (IMediaPlayerExService), `/tmp/stubx` `com.sony.scalar.media.MediaPlayer` (javap: setDisplay/setSurface @Deprecated, prepare is synchronous), reference github `up209d/open-memories-app-ai` MediaPlayerManager.
