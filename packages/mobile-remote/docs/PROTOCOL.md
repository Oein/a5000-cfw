# Camera ⇄ Phone Protocol

> **Status: placeholder.** The real CFW protocol has not been designed yet (later). For now this is the minimal spec needed to finish the app without a physical camera. The app talks to the camera only through two boundaries, `CameraClient` (HTTP) and `EventLink` (events), so the replacement scope is small.

## v0 — HTTP (request/response)
Identical to the ILCE Remote API of [sony-remote-reboot](https://github.com/Oein/sony-remote-reboot), port 8080. Definition: `src/lib/camera.ts`.

| Path | Purpose |
|---|---|
| `GET /api/info` | Model, firmware (+ `clock` in v0+) |
| `GET/POST /api/camera` | Read state / change settings (`CameraChanges`) |
| `POST /api/camera/{shutter,focus,focusdrive,zoom,magnify,movie}` | Shooting controls |
| `GET /api/liveview` | MJPEG |
| `GET /api/photos`, `/api/photos/<id>[/small\|preview\|full\|raw]`, `POST /api/photos/delete` | Photos |
| `GET /api/movies`, `/api/movies/<id>/{thumb,file}` | Movies (Range supported) |

**v0+ additions (implemented in the mock only)**
- `GET /api/info` → `clock`: the camera wall clock read as if it were UTC, as epoch ms (same rule as the photo `date`).
- `POST /api/camera` fields: `creativeStyle, saturation, contrast, sharpness, pictureEffect, pictureEffectOption, dro` (recipe). The state gains `look`, `creativeStyleValues`, `pictureEffectValues`.
- `GET /api/photos/<id>` → `gps`: the location the camera recorded in EXIF (for verification).

## v0+ — Event channel (WebSocket)
`ws://<camera>:8080/api/events`, JSON text frames. **The phone connects** (on iOS the phone cannot act as a server in the background). Definition: `src/features/link/protocol.ts`.

### Camera → Phone
| type | Fields | Meaning |
|---|---|---|
| `hello` | `v, model, clock, battery?` | Once right after connecting. The phone measures its clock offset from `clock` |
| `gps.request` | `reqId, shotId?, capturedAt` | After a shot: "where were you at that time?". If there is no answer (link dropped), it stays in the queue and is re-requested with the same `capturedAt` on reconnect |
| `photo.added` | `item: PhotoItem` | New photo (sync trigger) |
| `status` | `battery?, shotsLeft?, mode?` | State change |
| `ping` | `t` | Every 15 s. The phone declares the link dead after 45 s without a frame |

### Phone → Camera
| type | Fields | Meaning |
|---|---|---|
| `hello` | `v, app, background` | Right after connecting |
| `gps.response` | `reqId, source: live\|track\|none, fix: {lat,lon,alt,acc,t}\|null, reason?` | Location answer. The camera records it in EXIF (for `none` it leaves the photo without a location) |
| `phone.state` | `background` | When the phone is in the background, the camera refrains from heavy pushes |
| `pong` | `t` | Reply to ping |

## CFW requirements (must be satisfied when designing the real protocol)
1. **The phone is the client**, the camera is the server (or the camera is the AP), because of phone background constraints.
2. Keep the event channel alive during live view too. On stock firmware, Wi-Fi was measured to drop when entering live view → the CFW must fix or work around this.
3. The `gps.request` queue must persist on the camera side (surviving power cycles) so the phone can answer later. Writing EXIF after the fact is a camera file write, so it is unrelated to the §1 brick risk (it is a file on the SD card), but write failures and card swaps must be handled.
4. Keep event messages small (<1 KB); no live view / large pushes while the phone is in the background.
5. Clock: send the camera wall clock as-is and let the phone correct the offset (the camera has no concept of time zones).
6. Authentication/pairing: undecided (none currently). At minimum a token exchange is needed on first pairing.
7. Keep the recipe format compatible with Recipe Lab YAML/share codes (so recipes can move between phone, camera, and Recipe Lab).
