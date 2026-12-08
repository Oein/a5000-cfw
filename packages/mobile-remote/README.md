# mobile-remote

The smartphone app that pairs with the α5000 CFW (iOS first + Android, Expo/React Native).
The camera communication spec is still undecided → it runs without a real device using a placeholder protocol + a **mock camera**.

- Design: [docs/DESIGN.md](docs/DESIGN.md) — 4 features, background architecture, Live Activity
- Protocol: [docs/PROTOCOL.md](docs/PROTOCOL.md) — v0 HTTP + v0+ events, CFW requirements

## Features
1. **Background GPS response** — after a shot, when the camera asks for the location, the phone answers and the camera writes it to EXIF. Works with the screen off.
2. **Background sync** — reacts only to the camera's `photo.added`, fetching thumbnails/previews/originals little by little. In the library tab, view them together with the camera's photos, and browse even without the camera.
3. **Photo recipes** — import/export Recipe Lab-compatible YAML and share links, edit, and apply to the camera.
4. **Remote control** — live view, shutter/AF/zoom/MF, mode, shutter speed, aperture, ISO, WB, etc. (sony-remote-reboot UI).
- iOS **Live Activity**: connection status, number of location records, battery, and GPS accuracy on the lock screen/Dynamic Island.

## Running
```sh
npm install
npm run samples          # generate mock sample images (macOS, swift)
npm run mock             # mock camera :8080 (HTTP + ws events)
EXPO_PUBLIC_CAMERA_HOST=127.0.0.1 npx expo run:ios   # dev build (Expo Go not possible: native modules)
```
⚠️ Metro started with `CI=1` does not watch files, so edits are not picked up — during development, run `npx expo start` separately.

Simulating a shot on the mock: `curl -XPOST localhost:8080/api/camera/shutter` → if `EXIF ← shot N: lat, lon` appears in the log, the GPS response works. Simulating going out of range: `curl -XPOST 'localhost:8080/mock/offline?seconds=40'`.

Checks: `npm test` (pure logic), `npm run typecheck`, `npx expo lint`.

## Structure
```
src/app/                 screens (expo-router): shooting · library (camera + phone copies combined) · recipes · settings
src/lib/camera.ts        camera HTTP client (protocol v0 boundary)
src/features/link/       event channel (WebSocket, reconnect/watchdog) + protocol types
src/features/session/    background session orchestrator (location mode · GPS response · sync · Live Activity)
src/features/geotag/     location task, track storage, response selection
src/features/sync/       photo sync engine, OS periodic task
src/features/recipes/    recipe model · YAML · share code · camera mapping · storage
modules/a5k-live-activity/  local Expo module (Swift ActivityKit)
targets/live-activity/      widget extension (SwiftUI Live Activity UI, @bacons/apple-targets)
mock/                    mock camera (server.mjs + events.mjs)
tests/                   node --test
```

## Sources / license
- The UI and camera client come from [Oein/sony-remote-reboot](https://github.com/Oein/sony-remote-reboot) `viewer/` (same author).
- The recipe format is an independent implementation following the public spec of [Recipe Lab](https://github.com/voxivoid/recipe-lab-sony-pmca) (GPL-3.0) — its code and recipe tables are not included. Recipe Lab's 77 recipes are embedded in the personal-use build — they are a gitignored file generated at `npm install` (`npm run recipes:bundle`), so they are not in the repo.
