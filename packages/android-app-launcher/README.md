# boot2emuNAND: on-camera starter for the card CFW

A small Android app for the Sony a5000 (package `dev.oein.b2e`, label **emuNAND** in
MENU → Application → Application List). It starts the card launcher
`A5K/LAUNCH.SH` (`packages/custom-binary-app/emunand/launcher/`) as root, so the camera,
which always powers on stock, comes up in emuNAND + custom UI without a computer.
Design, measurements and limits: [docs/RE/boot/0023](<../../docs/RE/boot/0023. boot2emunand-launcher-app.md>),
session contract and USB safety: [docs/RE/boot/0027](<../../docs/RE/boot/0027. launcher-app-with-session-end-and-usb-safety.md>),
exit 5, card state and the Mass Storage defence: [docs/RE/boot/0028](<../../docs/RE/boot/0028. card-cfw-integration-and-acceptance-2.md>).

## The session contract

- **Switching the camera off ends the session.** The power lever and the auto power-off both
  end it (docs/RE/boot/0025): the camera saves its settings to the card, and the next power-on is
  a plain stock camera with nothing of ours loaded.
- **After switching on, open the app again** and start again. The card keeps the settings and
  files of the earlier sessions; the new session continues from them.
- **USB in MTP or PC Remote mode.** Use either mode under MENU > Setup > USB
  Connection to start and keep a protected session. The CFW management
  channel uses MTP.
- **One-time USB storage export.** On the verified Card CFW QEMU path,
  connect and disconnect USB in MTP first. If the camera returns to
  playback, half-press the shutter to return to shooting. Select Auto
  or Mass Storage and confirm ending the card session with the cable
  disconnected. Connect USB after the prompt. The camera restores
  the previous safe USB mode after unplug. Switch off and relaunch
  emuNAND to start a new protected session.
- **Format or unexpected export.** Format requires ending the card session
  before the native Format confirmation. If the card is handed to a
  computer outside the guarded export flow, the guard stops card writes
  as soon as it detects the export. A detected loss of ownership ends
  the session (shown as "CARD DETACHED"). Subsequent setting changes
  are held for that boot.

The app does not depend on OpenMemories-Tweak. Its root path is the camera's own
`bootin.elf`: `libb2erootexec.so` posts one OSAL message (queue `0x94020A`, command
`0x940005`) through the camera's `/system/lib/libosal_uipc.so`, and bootin runs the
command line with `system()` as root in the native namespace.

## Use

1. Card with a valid `A5K/` payload in the camera (`mkcard.py` in the emulator; see the
   launcher README for a real card).
2. MENU → Application → Application List → **emuNAND**. The screen is in Korean (`StatusView.java`):
   a headline with the state now, one line with the next step, four rows with a coloured mark (card
   and payload, USB Connection, emuNAND guard, custom UI loaded or not), the last launcher result
   and the keys. The card files are checked for presence, size and md5 against `MD5SUMS`; the USB
   setting is read with the stock `bk.elf` (read-only). After a failure the launcher's own reason
   line is shown as well.
3. **Centre** arms the start: the start wrapper runs as root and waits for the app to close.
   The headline changes to 시작 준비 완료 (armed).
4. **Half-press the shutter.** The camera leaves the app for its shooting screen (the app
   declares only its own keys to the camera, so the shutter stays with the camera); the
   wrapper then runs `LAUNCH.SH` (emuNAND, settings reload, engine resync, custom UI). Do not
   press buttons until the custom UI is up (about 15 s on the camera, 70 s in the emulator); MENU then opens the
   custom menu.
5. The custom shooting screen briefly shows a ready notice, and the result goes to
   `A5K/LAUNCH.LOG` on the card. On the verified Card CFW QEMU build, use
   **Applications → Application List → emuNAND** from the custom menu to see whether the
   guard and custom UI are loaded and view the result for this boot. MENU returns to the
   custom menu. After stopping the custom UI, open emuNAND through the stock menu.
   The app shows that the UI has stopped and prompts for a power cycle. On the next stock
   boot, the app labels the card log result as a previous run.
   [Launcher progress verification](<../../docs/RE/boot/0035. launcher-stage-and-ready-notice.md>)

**MENU** closes the app. While ARMED, **any key that reaches the app** cancels (nothing is
started): MENU, centre, the wheel, and also **PLAY** and **MOVIE**, which the app declares to the
camera for that reason (without that, PLAY or MOVIE would make the camera leave the app for
playback / recording with the start armed). The shutter stays with the camera; its key events can
also reach the app while the camera leaves it (measured), so the app ignores them (scans 516, 517,
518) in every state. The power lever and the other camera keys stay with the camera. With no card, an invalid payload (required file missing, a file listed in `MD5SUMS` missing,
wrong size, md5 mismatch) or USB
Connection set to Auto or Mass Storage, the app offers no start and the camera stays stock. Opening it again
while emuNAND is up is harmless: the launcher only re-checks (idempotent).

**[down]** (wheel down) loads only the USB command channel (`A5K/A5KUSBX.SO`, launcher part
`usbx`) on the stock camera, with the same ARMED / shutter sequence. A computer with the card's key
can then read the status and logs and start the CFW (`a5k_usbx.py launch`; the start runs after the
cable is unplugged and the camera is back on its shooting screen: after USB the camera shows
playback, so half-press the shutter). Offered only when `A5KUSBX.SO` is on the card and no session
is up.

A custom UI stopped with `/android/a5k/stop` cannot be loaded again in the same boot: the
library stays mapped (glibc runs a library's constructor once per soname, docs/RE/display/0005),
and the memory it holds is not given back (boot/0023 F5), so a second copy would leave too
little. Switch off, switch on, open the app and start again.

Exit codes shown by the app: 0 up · 1 failed, camera stock (the reason line says why, e.g. USB
Connection set to Auto or Mass Storage) · 2 failed after the guard loaded (NAND protected; switching off ends the
session) · 3 custom UI not up · 4 up but the engine not re-synced (do not change settings in the
stock menu this session) · 5 up, the engine re-sync is **pending** (not a failure: it runs by
itself once the shooting screen is in front; a menu or playback was open).

The headline also shows a pending engine re-sync, and a card that was taken out or lost, from
`/proc/a5k_emunand`.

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

Host tests (plain Java, no device):
```sh
J=app/src/main/java/dev/oein/b2e; javac -encoding UTF-8 -d /tmp/b2e-test -cp $ANDROID_SDK/platforms/android-35/android.jar \
  $J/{CamState,GuardStatus,StatusView,RootExec}.java app/src/test/java/dev/oein/b2e/*.java
java -cp /tmp/b2e-test dev.oein.b2e.StatusViewTest && java -cp /tmp/b2e-test dev.oein.b2e.GuardStatusTest
```

## Install

Over USB with Sony-PMCA-RE (`pmca-console install -f <apk>`; in the emulator through the
virtual cable, `docs/RE/emulator/RE_USB_APP_INSTALL.md`).

## What it changes on the camera

- The install itself: `/data/app/dev.oein.b2e-N.apk`, its dex in `/data/dalvik-cache`, the
  extracted libraries in `/data/lib/dev.oein.b2e/lib`, an entry in
  `/data/system/packages.xml` (internal NAND, like any installed camera app).
- At run time the app writes nothing itself. It reads the card, `/proc` and tmpfs; the
  wrapper writes only tmpfs `/android/a5k/b2e.out` (and `b2e.cancel` on cancel), a read-only
  root command writes the USB Connection value to tmpfs `/android/a5k/b2e.usb`; the
  launcher logs to `A5K/LAUNCH.LOG` on the card. Nothing is written to `/setting` by the
  app. Opening any app from the Application List makes the stock camera/Android write the
  NAND as it always does (measured: the NAND changes between boot and app open, and is
  byte-identical from the app being open to the end of the guarded session).
- It sends two broadcasts to the camera's app manager when it comes to the front: its key
  list (`AppInfoReceive`: LANC, EVF, MENU, AFMF, FN, SK1, SK2, PLAY, MOVREC) and `APO/NORMAL`
  (auto power-off back to normal; the Application List leaves it in `APO/SPECIAL`, which
  otherwise outlives the app). Both are RAM state.

## Remove

MENU → Application → Application Management (Sony's app manager) → delete **emuNAND**, or
`pmca-console` / `adb uninstall dev.oein.b2e` where available. Removing it deletes the files
listed above; nothing else was installed.
