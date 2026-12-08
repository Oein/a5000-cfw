# a5000 UI (camera-ui)

Custom camera UI app. **Goal: "replace" the stock camera app** (for now it is a prototype for checking the UI on real hardware).
Forked from the new-ilce-5000 (ILCE Remote) camera app as the base — the camera plumbing (CameraEx, ScalarInput, framework-res icons, live view) reuses the proven code; only the UI/controls follow our own design.

## Changes vs. the base
- Removed the phone-viewer web bundle (not needed for an on-camera UI). ApiServer serves only `/api` and `/api/debug`.
- appId `dev.oein.a5kui`, label "a5000 UI" (can be installed alongside ILCE Remote).
- Controls: UP = shutter ↔ aperture, RIGHT = cycles ISO ↔ exposure (DOWN = quick menu is planned).

## Build
```
cd camera-ui
./gradlew :app:assembleDebug     # app/build/outputs/apk/debug/a5k-ui-debug-a5k-0.1.apk
```
Requires: JDK, Android SDK (sdk.dir in local.properties), Gradle 8.11 (wrapper). No web/node needed.

## Install (camera must be online)
- **USB (recommended, no WiFi needed)**: connect the camera USB as MTP → `sudo tools/pmca-console install -f <apk>`
- **WiFi+adb**: enable adb with OpenMemories Tweak → `adb connect <ip>:5555 && adb install -r <apk>`
- After installing, launch it directly on the camera (Menu > Application > a5000 UI). The stock launcher blocks shell `am start`.

## Roadmap
1. (Current) Check the UI on real hardware — shooting OSD, mode/drive pickers, controls.
2. Quick menu (WB, focus area, focus; auto-closes after 5s), α7-style menu redesign.
3. Premium auto (native path for virtualModeDial).
4. **Replacement switch-over**: identify the stock camera app → replace /system → regenerate WBI + boot trimming (speed ≥ stock).
