# CLAUDE.md — a5000-cfw (Sony a5000 custom UI / firmware project)

> This file = **what the project is + structure + global rules**. Each package has its own `CLAUDE.md`/`README.md`, and RE detail lives in `docs/RE/`. **Chat replies to the user: Korean. Repository documents: English (see §3).**

---

## 0. One-line definition
A project to **replace the Sony a5000 (ILCE-5000)'s complex stock camera UI (6 tabs / 20 pages / 106 items) with a simpler custom UI**. Not a side app — it changes the **core camera experience itself**. **100% of the stock functions and options are preserved** (simplification is about "how you access/operate", never removing features). Sony's imaging/engine SW processing is left intact. Experiments happen in the emulator.

---

## 1. ⭐ Top constraint — zero brick risk
Whatever you do, **if there is any chance of bricking the device, do not do it.** This is the highest-priority criterion.

| Path | Persistence | Brick risk | Policy |
|---|---|---|---|
| Android app (CameraEx/Params) · SDCom runtime messages · RAM tmpfs execution | RAM/`/setting` | none–low (reboot recovers) | Free to use / the right path |
| `/setting/Backup.bin` menu-writable propId (subsystem 0x107, 173 of them) | persistent flash | low (equivalent to menu operation) | Revert / keep-as-is is immediately safe |
| Backup raw write / non-menu BKID · `/usr`·`/system`·NAND flash | persistent flash | **highest (real brick)** | **Forbidden** until the replacement-transition phase |

**Device experiment rules:** no flash writes (run from RAM tmpfs `/android/a5k/`), confirm with the user before any state change, a camera crash = physical power reboot required (no remote recovery).
- **Hidden persistent writes:** av-cam keeps the master copy of the 148 Backup subsystem-0x003 tuning blocks and writes them all back at every clean power-off (`docs/RE/imaging/0018` §7.1). Patching them in av-cam RAM is therefore a persistent Backup write: forbidden on the device.
- **SDCom clients:** disconnect before app mode ends. A client still registered when ScalarDaemon leaves app mode makes `im.elf` abort after 10 s (crash, power cycle). Never SIGKILL a connected probe (`docs/RE/sdcom/0004`).

---

## 2. Project structure
```
root
├── README.md / README_KO.md / CLAUDE.md / .gitignore
├── packages/
│   ├── emulator/           QEMU sony-a5000 machine (experiment ground). Own CLAUDE/README
│   ├── android-app/        Track A: ILCE Remote fork (Android app for UI-design validation)
│   ├── android-app-launcher/  boot2emuNAND: on-camera app that starts the card launcher (emuNAND + custom UI). Own README
│   ├── custom-binary-app/  Track B (current primary): route-b a5kinproc.so (native UI injected into im.elf). STATUS.md
│   ├── custom-firmware/    Replacement transition (future plan). Do NOT apply on a real device
│   ├── mobile-remote/      Companion phone app for the CFW (iOS-first + Android, Expo). GPS replies, background sync, recipes, remote control. Protocol is placeholder + mock. Own CLAUDE/README
│   ├── tools/              Third-party checkouts (gitignored) + scripts/ (our operational scripts, cam.py etc.)
│   └── data/               ⚠️ Private: Sony firmware originals/extracts, decompiles, NAND backups, device dumps, rootfs_usr symlink
└── docs/
    ├── AI_DOCS/            0001.LOCAL_DEV_GUIDE.md, 0002.TODO.md …
    └── RE/                 [category]/[NNNN. name].md + category README.md, global README.md
```
- **`docs/` is a category structure** (RE·AI_DOCS are example categories; make more as needed).
- **`docs/RE/[category]/`**: `NNNN. <name>.md` (4-digit index) + category status `README.md`. Global status `docs/RE/README.md`.

---

## 3. ⭐ Global rules (must follow)
1. **Commit every activity, and always push right after.** Commit often in logical units so recovery / root-cause is easy; say what and why in the message. Every commit is immediately followed by `git push` (remote `origin`, public) — never leave commits unpushed. (The push-always rule assumes the §3.3 public-safe audit has passed.)
2. **Write a report every time you do RE.** Record what you investigated in `docs/RE/[category]/NNNN. name.md` and update the category README and global README. (If a subagent did the RE, turn its result into a report too.)
3. **Commit only content that can go on a public GitHub repo.** Sony IP (firmware originals, decompiles, binaries), NAND backups, personal data, device dumps all go **only in `packages/data/` (gitignored)**. Full audit before publishing.
4. **Documents in English; chat replies in Korean.** Every repository document (READMEs, `docs/**`, package CLAUDE/README/STATUS, code comments) is written in **English**. The **only** Korean document is root `README_KO.md`, kept as the Korean mirror of `README.md`. Translating existing Korean documents is delegated to a **subagent (e.g. Sonnet)**. Replies in chat to the user stay in **Korean**. Zero brick risk (§1). Emulator-first.
5. **Clean up after every experiment.** Once the run has stopped, record the result and keep the evidence needed to verify or reproduce it. Remove disposable VM clones, temporary dumps, duplicate captures, and rebuildable files from that run. Preserve original inputs and files used by active runs. Check free disk space after cleanup.
6. **Create or update `HANDOFF.md` only when the user explicitly asks.** This rule also applies to subagents.

---

## 4. Architecture — two tracks (in parallel)
- **Track A — `packages/android-app/`**: ILCE Remote fork. Reuses proven camera plumbing (CameraEx liveview/focus/parameters, ScalarInput); only the UI/operation is our design. Installable/removable → brick-safe. **Prototype for checking UI shape and operation.**
- **Track B (primary) — `packages/custom-binary-app/`**: ptrace-inject `a5kinproc.so` into im.elf (route-b). As a separate native process it drives the screen (VDF detour-swap), input (createEvent/InfraDial hooks), and camera (engine param read/set) directly. Emulator + real-device validation in progress.
- **Control channel = SDCom** (shared by both tracks): volatile engine state, so reboot recovery = brick-safe.
- **End goal = replacement transition** (`packages/custom-firmware/`): replace the stock app. The only true brick-risk phase → do not start until NAND backup, recovery path, in-person presence, and full verification are in place.

---

## 5. Dev workflow (core paths — reflects the restructure)
- **Device telnet root**: `python3 -I packages/tools/scripts/cam.py '<cmd>'` (192.168.10.181:23, auth-less root). busybox is minimal (no head/tail → `busybox <applet>`).
- **Track B build**: `cd packages/custom-binary-app && ./build.sh a5000-inproc` (docker `a5k-cross`). Output `platform/a5000-inproc/build/a5kinproc.so`.
- **route-b device deploy**: push a5kinproc.so + `packages/emulator/tools/a5kinject` (ARM static) to RAM tmpfs `/android/a5k/` (adb staging → telnet cp) → `a5kinject <im.elf pid> <so> c37cc`. teardown = `/android/a5k/stop` file (.so swap, no reboot needed).
- **Emulator**: `packages/emulator/` (rules in `AI_WORKFLOW.md`). Drive the guest with a5kshell.py / a5kinject, HMP screendump/sendkey.
- **IDA/Ghidra**: `docs/AI_DOCS/0001.LOCAL_DEV_GUIDE.md` (ssh windev IDA 9.4 / ssh oeindev Ghidra).
- Build/injection detail and route-b specifics in `packages/custom-binary-app/CLAUDE.md`.

---

## 6. Status / direction / next — not kept here
CLAUDE.md holds **only stable facts and rules** (rarely change). Status, direction, and next steps live in:
- **Global direction/TODO**: `docs/AI_DOCS/0002.TODO.md`
- **Track B status**: `packages/custom-binary-app/STATUS.md`
- **RE detail/reports**: `docs/RE/` (per category + global `README.md`)
