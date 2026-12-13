# boot2emuNAND: on-camera starter for the card CFW

A small Android app for the Sony a5000 (package `dev.oein.b2e`, label **emuNAND** in
MENU → Application → Application List). It starts the card launcher
`A5K/LAUNCH.SH` (`packages/custom-binary-app/emunand/launcher/`) as root, so the camera,
which always powers on stock, comes up in emuNAND + custom UI without a computer.
Design, measurements and limits: [docs/RE/boot/0023](<../../docs/RE/boot/0023. boot2emunand-launcher-app.md>).

The app does not depend on OpenMemories-Tweak. Its root path is the camera's own
`bootin.elf`: `libb2erootexec.so` posts one OSAL message (queue `0x94020A`, command
`0x940005`) through the camera's `/system/lib/libosal_uipc.so`, and bootin runs the
command line with `system()` as root in the native namespace.

## Use

1. Card with a valid `A5K/` payload in the camera (`mkcard.py` in the emulator; see the
   launcher README for a real card).
2. MENU → Application → Application List → **emuNAND**. The screen shows: card present?,
   payload valid? (required files, sizes, md5 against `MD5SUMS`), root path available?,
   what is running now, and the last launcher result line with its exit code.
3. **Centre** arms the start: the start wrapper runs as root and waits for the app to close.
   The screen says ARMED.
4. **Half-press the shutter.** The camera leaves the app for its shooting screen (the app
   declares only its own keys to the camera, so the shutter stays with the camera); the
   wrapper then runs `LAUNCH.SH` (emuNAND, settings reload, engine resync, custom UI). Do not
   press buttons until the custom UI is up (about 70 s in the emulator); MENU then opens the
   custom menu.
5. The result line goes to `A5K/LAUNCH.LOG` on the card. While the custom UI is up the
   Application List is not reachable (the custom menu replaces the stock one), so the app's
   own status screen is for the next boot, or for a session in which the UI was stopped.

**MENU** closes the app (or cancels an armed start; nothing is started). With no card or an
invalid payload the app offers no start at all and the camera stays stock. Opening it again
while emuNAND is up is harmless: the launcher only re-checks (idempotent). A custom UI
stopped with `/android/a5k/stop` stays stopped until the next power cycle (the launcher
sees it as already injected).

Exit codes shown by the app: 0 up · 1 failed, camera stock · 2 failed after the guard loaded
(NAND protected; power cycle = stock) · 3 custom UI not up · 4 up but the engine not
re-synced (do not change settings in the stock menu this session).

## Build

```sh
./jni/build.sh                      # libb2erootexec.so (NDK r10e, docker a5k-ndk) + libb2estart.so (= jni/b2e_start.sh)
./gradlew :app:assembleRelease      # needs local.properties: sdk.dir=<Android SDK>
# -> app/build/outputs/apk/release/boot2emunand-release-<version>.apk (debug-signed; PMCA accepts it)
```

`minSdk`/`targetSdk` 10 (the camera runs Android 2.3.7). No permissions. The start wrapper
is a shell script packed as `lib/armeabi/libb2estart.so` so that the installer extracts it
to the app's native library directory, where the root command reads it (the 255-byte
command limit of bootin rules out an inline script).

## Install

Over USB with Sony-PMCA-RE (`pmca-console install -f <apk>`; in the emulator through the
virtual cable, `docs/RE/emulator/RE_USB_APP_INSTALL.md`).

## What it changes on the camera

- The install itself: `/data/app/dev.oein.b2e-N.apk`, its dex in `/data/dalvik-cache`, the
  extracted libraries in `/data/lib/dev.oein.b2e/lib`, an entry in
  `/data/system/packages.xml` (internal NAND, like any installed camera app).
- At run time the app writes nothing itself. It reads the card, `/proc` and tmpfs; the
  wrapper writes only tmpfs `/android/a5k/b2e.out` (and `b2e.cancel` on cancel); the
  launcher logs to `A5K/LAUNCH.LOG` on the card. Nothing is written to `/setting` by the
  app. Opening any app from the Application List makes the stock camera/Android write the
  NAND as it always does (measured: the NAND changes between boot and app open, and is
  byte-identical from the app being open to the end of the guarded session).
- It sends two broadcasts to the camera's app manager when it comes to the front: its key
  list (`AppInfoReceive`) and `APO/NORMAL` (auto power-off back to normal; the Application
  List leaves it in `APO/SPECIAL`, which otherwise outlives the app). Both are RAM state.

## Remove

MENU → Application → Application Management (Sony's app manager) → delete **emuNAND**, or
`pmca-console` / `adb uninstall dev.oein.b2e` where available. Removing it deletes the files
listed above; nothing else was installed.
