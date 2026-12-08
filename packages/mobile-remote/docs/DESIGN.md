# mobile-remote design

A smartphone app that pairs with the camera (α5000) during the CFW stage. **iOS first, Android at the same time** (Expo/React Native, one codebase). The camera communication spec is still undecided → for now the whole app is implemented and verified without a physical camera, using a placeholder protocol (v0/v0+, [PROTOCOL.md](PROTOCOL.md)) and a **mock camera** (`mock/`).

UI base: take and extend [sony-remote-reboot/viewer](https://github.com/Oein/sony-remote-reboot) (an Expo app by the same author).

---

## Four features

| # | Feature | Location | Status |
|---|---|---|---|
| 1 | Background GPS response (the camera records it in EXIF) | `src/features/geotag/`, `src/features/session/` | Implemented, mock E2E verified |
| 2 | Background photo/video sync + offline library | `src/features/sync/`, `src/app/(tabs)/gallery/` (library), `src/features/library/merge.ts` | Implemented |
| 3 | Photo recipes (Recipe Lab compatible) | `src/features/recipes/`, `src/app/(tabs)/recipes.tsx` | Implemented, share-code vectors verified |
| 4 | Remote control (mode/shutter/aperture/ISO/WB/focus/zoom/recording) | `src/app/(tabs)/index.tsx` (viewer as-is) | viewer functionality kept |

### 1. GPS — the phone only "answers"
- **The camera writes the EXIF.** The phone never touches the photo file.
- Flow: the camera shoots → `gps.request {reqId, shotId, capturedAt}` → the phone sends `gps.response {reqId, source, fix}` → the camera records it in that photo's EXIF.
- Answer selection (`geotag/answer.ts`, pure function, tested):
  1. **Position at the capture time from the location track** (±5 min interpolation; none if more than 10 min away) — preferred over the latest fix, because if the phone moved right after the shot, the latest fix is already somewhere else. Marked `live` for a photo just taken, `track` for an older photo asked about after reconnecting.
  2. If there is no track (foreground-only mode, etc.), the **latest fix** when it is within ±60 s of the shot and accuracy ≤200 m.
  3. **none**. Only for a photo just taken (within 2 min), ask the OS for a new fix (up to 8 s) and retry. The reason goes in `reason` (including track read failures).
- **Photos taken while the link was down**: the camera queues the request and asks again with the original `capturedAt` on reconnect → the phone answers from the track. That is why the phone keeps recording location at low power even when the camera is out of range.
- **Clock**: the camera has no time zone (epoch ms of the wall clock read as UTC). From `hello.clock` the phone measures `offset = cameraClock − phoneUtc`, correcting time zone and drift in one step (`trackMath.ts`).
- The location track exists only on the phone (`Documents/track/YYYY-MM-DD.jsonl`, retention configurable, default 14 days). Only the location of a single photo goes to the camera.

### 2. Sync — event-driven, no polling
- The phone fetches a photo only when the camera sends `photo.added` (even during live view the camera load is one thumbnail GET of a few KB).
- Levels: off / thumbnail (default) / preview / original (+ auto-save to the Photos app).
- Budget per pass: foreground 40 photos / 60 s, background 8 photos / 20 s. Leftovers continue little by little.
- For camera apps without an event channel (the old ILCE Remote), a 15 s foreground polling fallback. The OS periodic task (`expo-background-task`, ≥15 min, best-effort) is for catching up.
- Library tab = the former gallery + library merged: the camera list and phone copies go into one grid via `mergeLibrary` (key = id + capture time; if the list is still paging, older phone copies wait). A badge at the top-left of each photo shows where it lives (green phone = on the phone, dark camera = camera only). If the camera is off, only phone copies are shown. Select/save/delete apply only to camera photos (phone-only ones are dimmed in select mode). A one-line sync status at the top; pull to refresh the list + fetch now. Pinch works like the Photos app: the grid grows/shrinks in real time under the fingers, and on release settles to the nearest column count (keeping the photo under the fingers in place, then a spring to 1x at that size). The phone-copy viewer also supports pinch zoom.
- **Live view (MJPEG) is received only while the shooting tab is on screen and the app is in the foreground** (it is the heaviest operation on the camera). Switching tabs or backgrounding cuts it immediately.
- ⚠️ Real-device fact: stock firmware drops Wi-Fi on entering live view (root memory `device-liveview-wifi-drop`). A precondition the CFW side must solve — see PROTOCOL.md "CFW requirements".

### 3. Recipes
- Model/ranges follow the public file/link spec of [Recipe Lab](https://github.com/voxivoid/recipe-lab-sony-pmca) (format 1·2, family `sony-creative-style`) for **mutual compatibility**: `.YML` import/export, `recipelab.io/r#<code>` share-link encode/decode (verified against that repo's public test vectors).
- **Independent implementation**: Recipe Lab is GPL-3.0 → we include neither its code nor its table of 76 recipes. The default recipes are our own 10 (stock styles + a few looks). Large libraries come via "import".
- **Built-in film looks (personal-use build)**: the app embeds Recipe Lab's 77 recipes. Since the repo is public, the table itself is not committed; `npm install` (postinstall) / `npm run recipes:bundle` downloads the GitHub original, parses it with `recipeLab.ts`, and produces `src/features/recipes/bundled/recipelab.json` (gitignored). When offline the existing file is kept; if none exists, the list is empty. Read-only (edit = copy), ids are title-based (favorites survive table updates), names are cleaned to fit the 24-character camera name rule, and the list shows the original title.
- **Managing many recipes**: groups (recently used · favorites · my recipes · defaults · by brand) collapse/expand (remembered; brands start collapsed on first run; collapsed groups show color previews), group chips to view just one group, multi-word search everywhere (name, brand, style, effect, including Korean labels), group ⋯ menu (view only this group · hide from quick switch · favorite all), selection mode (bulk favorite / link share / delete). The shooting-screen quick-switch sheet: search + recents and favorites first, groups start collapsed, hidden groups excluded, long-press to favorite.
- **Mock camera preview**: the mock live view is a fixed picture so the look is not visible → only when `info.appVersion === 'mock'`, the app paints an approximate CSS (`lookCss`: saturation/contrast/brightness/mono/sepia filters + a WB-color soft-light overlay) over the live view (editor = the recipe being edited, shooting = the applied recipe). A real camera outputs already-processed video, so nothing is painted over it.
- **Gesture protection while editing**: while dragging the WB pad or sliders, scrolling and swipe-back are blocked (responder retained); with unsaved changes, swipe-back is disabled (the back button asks save/discard).
- Apply: recipe → `CameraChanges` (v0+: creativeStyle/saturation/contrast/sharpness/pictureEffect/option/dro + WB/color temperature/AB/GM + EV). Mind the sign conversion: in the file, amber and green are +, whereas in the camera link AB = amber (−)…blue (+) and GM = green (−)…magenta (+) → both are flipped. For B&W posterization, the file's `posterization-bw` ↔ runtime `posterization-mono`.
- Value validation is "reject with a reason, do not fix" (same as the Recipe Lab rule). A warning that picture effects only work in JPEG.
- A feature to be put into the CFW itself later — using the same YAML/share-code format lets recipes move between phone and camera as-is.

### Recipe UX
- **Build while watching**: live view at the top of the editor; changing a value applies it to the camera right away with a 350 ms debounce (real-time preview, toggleable). On entering the editor the camera's original look is snapshotted → leaving without "Apply to camera" restores it (`useLivePreview`).
- Controls: saturation/contrast/sharpness/EV = step-snapping sliders (haptics, filled from 0, tapping the value resets to 0; EV has a tick per stop), style/effect = swatch tiles, WB fine-tuning = the same 2D pad as the camera (B↔A, M↔G) — the background is the actual color-shift gradient and the knob takes the color at that point; color temperature = gradient slider (based on the cast that appears in the photo: low K blue → high K amber, with the knob in that color; the pad center is the same color — the two are linked via the single `wbCastColor`) + one row of icon presets (incandescent/fluorescent/daylight/cloudy/shade), DRO = segmented control. Chips are not laid out horizontally.
- Fixed bottom bar: [Save] [Apply to camera]. Default recipes are editable too — saving creates a copy ("Save as my recipe"). With unsaved changes, leaving asks save/discard/continue (`usePreventRemove`).
- **Create from the camera's current settings**: turn the look set in the camera menu directly into a recipe (`recipeFromCamera`, apply→inverse round-trip tested). WB presets that cannot be named (shade, etc.) become `keep`, and values that could not be read are reported.
- List: look swatch (approximation of color temperature, tint, saturation, contrast, mono), tags, filters (all/favorites/my recipes/defaults), a "Recipe applied to camera" card at the top, apply button / applied indicator, long-press menu (apply · edit · duplicate · share · favorite · delete). Favorites work on default recipes too.
- Share: QR (readable by the Recipe Lab camera app's Read Recipe QR Code) + link + YAML. Import: clipboard / files (multiple) / paste (multiple links in the text), per-item exclusion, new name previewed on name conflicts, deep link `a5kremote://recipe/import?code=<code>`.
- Shooting screen: a **recipe pill** over the live view → switch directly from a favorites-first sheet. A **location pill** (±m, number of shots sent, remaining sync) → settings.

### Common UX
- **iOS 26 look (Liquid Glass)**: the tab bar is `NativeTabs` (UITabBarController — Liquid Glass, minimizes on scroll, SF Symbols). Tabs other than shooting each have their own Stack + large title (collapses on scroll — the list must be the first view of the screen, so a Fragment instead of a wrapper View), the header is an opaque bar in the same black as the background (a transparent bar overlapped the title/search field with the content because the list inset did not take effect), the recipe tab has a native search bar. Header buttons are `unstable_header{Left,Right}Items` native items (iOS 26 wraps custom views in a pale capsule). A dark navigation theme (`ThemeProvider`) at the root is mandatory — without it the header is drawn with the light default and the search field text comes out black. Settings card separators appear only between rows (none below the last row). Colors use the iOS system dark palette (systemGrouped background · secondaryLabel · separator · systemOrange/Green/Red), rounded corners are continuous (squircle). The pills/buttons over the live view and the recipe quick-switch sheet use `expo-glass-effect` GlassView (translucent fallback below iOS 26).
- The quick-switch sheet is a Glass half sheet (Modal), not a native formSheet: a formSheet steals tab focus and the live view stops. Dragging the top downward closes it, and leaving the shooting tab closes it automatically.
- Selection mode (library · recipes) hides the tab bar with `useHideTabBar` and shows its own toolbar. The native tab bar floats over the content, so the shooting screen leaves empty space below equal to its height (`TAB_BAR_H`).
- Results feedback (apply/save/failure) via toast + haptics. Inline messages removed.
- Settings: connection card (status · address · AP/mock quick select) → integration · location → sync → location track → storage. Long explanations fold behind "Details", and destructive actions are rows inside a card + confirmation.
- Library: location badge, sync status line, pull to refresh, empty-state guidance (by connection status).

### 4. Remote control
The viewer's shooting screen as-is: live view, shutter / half-press / AF, zoom, MF · magnify, movie, setting chips (drag to change directly / tap for a wheel picker). Only the protocol needs to be replaced.

---

## Background architecture (key)

```
 camera ──ws events──▶ EventLink ──▶ session ──▶ gps.response (camera records EXIF)
                                        │  ├──▶ photo sync (photo.added → thumbnail)
 CoreLocation ──task──▶ track + latest ─┘  └──▶ Live Activity (lock screen / Dynamic Island)
```

### Why it is built this way (starting from iOS constraints)
- iOS suspends a background app within seconds. **The legitimate way to keep running = the location background mode** (`UIBackgroundModes: location` + "Always" permission + standard location updates). This app's feature #1 is exactly a location service, so it is legitimate under the policy.
- While location updates are alive, the JS runtime stays alive → **WebSocket, GPS responses, sync, and Live Activity updates** run in the same window. Other background APIs (BGTask, etc.) have no guarantee of when they run → used only for catching up.
- **The phone connects to the camera** (WebSocket client). A structure where the phone is the server is impossible in the iOS background.
- Android: an expo-location foreground service (with notification) plays the same role.

### Session state machine (`src/features/session/session.ts`)
| State | Condition | Location mode | Live Activity |
|---|---|---|---|
| off | App in background & background integration off | Off | Ended |
| connecting | Socket connecting / waiting for hello | Keep previous mode | – |
| linked | hello received | **linked**: High, 5 m, 5 s | Start (when in foreground) / update |
| lost | Link dropped | Stay linked for 3 min → **standby**: Balanced, 50 m, 60 s, deferred 5 min | "Reconnecting" |
| (standby 4h) | Still not found | standby | Ended (lingering display) |

- Reconnect: 1·2·5·10·20·30 s backoff (max 30 s). If no frame at all (including ping) arrives for 45 s, the socket is considered dead even if it looks open (detects Wi-Fi drops). Retries immediately on return to foreground.
- The phone sends `phone.state {background}` so the camera does not send heavy things (live view, etc.) to a backgrounded phone.
- `initSession()` on bundle load (imported by the root layout) → even if iOS relaunches the app in the background, it behaves the same without any screen mounting.
- Foreground-only mode (background integration off): no continuous location updates; when a request arrives, a single fix is taken then.

### Live Activity (ActivityKit)
- Lock screen / banner + Dynamic Island (compact: camera icon + location-recorded shot count; expanded: connection state · battery · GPS accuracy · remaining sync · time since last shot).
- Structure: `modules/a5k-live-activity/` (local Expo module, Swift: start/update/end) + `targets/live-activity/` (widget extension; `@bacons/apple-targets` generates the Xcode target at prebuild). `A5kSessionAttributes` has the same definition in both places (ActivityKit matches by type name + Codable) — **they must be kept in sync**.
- Constraints handled: ① Starting is possible **only in the foreground** → if connected in the background, mark it `needs-foreground` and start at the next app entry. ② Updates are local (no push), coalesced to 3 s, with important changes (shot, connection change) immediate. ③ staleDate (connected 3 min / standby 15 min) lets the system dim it when the app has died. ④ If it ends due to the 8-hour system limit, it is detected and restarted in the next foreground.
- Not applicable to Android (the foreground service notification takes its place).

### Battery / resource principles
- Precise location only while the camera is connected. After a drop, low power after 3 minutes.
- The socket carries only small JSON. Ping 15 s.
- Sync is event-driven + budgeted. No bulk original downloads in the background (even at the original level, 8 photos per pass).
- Live view only while visible.

---

## Testing / verification

### Simulator measurements (iPhone 18 Pro, 2026-11-21)
| Scenario | Result |
|---|---|
| Foreground shot | `EXIF ← shot 13: 37.566500, 126.978000 ±5m (live)` |
| Shot after backgrounding the app (home) | `shot 14: 37.570000, 126.982000 (live)` — event received and answered in the background |
| Camera restart → background app reconnects automatically | `phone hello background=true` |
| Background + out of range (`/mock/offline`), shoot at location A → move to B → reconnect | `shot 13: 37.591867, 127.001867 (track)` — the queued re-request was answered with the **capture-time** location (A→B interpolation), not the post-move location |
| Live Activity | Lock screen shows camera · connection · battery · location-recorded count · accuracy · last photo |

- `npm test`: 33 pure-logic tests — GPS answer selection, track interpolation, clock offset, event parsing, backoff, recipe YAML · share code (Recipe Lab public vectors) · camera mapping.
- `npm run mock`: mock camera. HTTP v0 + v0+ events (shot → `photo.added` + `gps.request`; with no phone, queued → re-requested on reconnect; `EXIF ←` log). Check "the location the camera recorded" via `gps` of `GET /api/photos/<id>`.
- iOS simulator: set the location with `xcrun simctl location booted set <lat>,<lon>`, background the app, then shoot with `curl -XPOST localhost:8080/api/camera/shutter` → if `EXIF ←` appears in the mock log, the background GPS response works. For going out of range use `curl -XPOST 'localhost:8080/mock/offline?seconds=40'`.

## Remaining / open questions
- The real CFW protocol (PROTOCOL.md "CFW requirements").
- The camera Wi-Fi connection method (AP vs Station) and iOS automatic reconnection (NEHotspotConfiguration) — for now the user connects Wi-Fi manually.
- Live Activity push updates (when the app is completely dead) — deferred because they need a server.
- Video (MP4) sync: currently photos only. Because of size, considering receiving only thumbnails for video.
