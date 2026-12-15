# HANDOFF — 2026-12-15

Session handoff for the a5000 card-CFW / emuNAND / emulator work. Read `CLAUDE.md` first; this file is only the state at the end of the session that ran 2026-12-13 … 2026-12-15.

## Follow-up verification

- The isolated HOT wake guard build `2e2672f` completed 30 resumes, restored the five-minute timeout and passed MTP, SD, capture, playback and the final shell check. The earlier harness reported two boot and timing failures. The updated harness completed the full three-wake capture regression with zero failed checks. A separate inner branch `eng-display-wake-ac` at `ab6a319` combines the guard and AC power model with the verified Image Index and HDMI changes. It passed the full 30-wake capture regression with zero failed checks, including MTP, SD reinsertion, JPEG and ARW capture, playback and the final shell check. The tested binary is available as `build-linux-acc/qemu-system-arm.ab6a319`. The direct stock thumbnail repeat passed all eight reference comparisons and ten resize jobs. The full settled 4K HDMI frame and DMA buffer matched the earlier display build byte for byte. See `docs/RE/emulator/RE_EMULATOR_FIDELITY.md` §19.3.
- S85 Demo Mode becomes available on both paths when slot A reports AC power. On the local `48cdf5d` machine model, stock and CFW physical keys changed group 135 from 1 (Off) to 0 (On) and live Backup `0x0107003D` from `00` to `03`. Both cold reads verified byte `03` after lever-off. The CFW persistence repeat used the same apply handler through the debug channel after the key trial committed Off. The separate key comparison verified Off to On on both sides.
- S28 Auto Object Framing is inhibited by the native `@M096` response for feature `0x3F6`. A read-only selector-2 query on stock returned three active factors, `0x9A4`, `0x9CA`, and `0xA35`. All three were set by the same exclusion-engine state writer. Fine JPEG and Single drive each cleared one factor. AF-S cleared the last factor and enabled the stock row. A paired Auto-to-Off key trial matched group 33 and Backup `0x0107095F`. Automatic cropping during capture remains open. See `docs/RE/menu/0012`.

- G3 stock OSD measurement is complete on the pinned emulator. Shooting, tabbed menu, playback, capture samples, S57 search, S58 access-point error, and the Delete selector all used the same two OSD slots. See `docs/RE/display/0013` §7.
- `45961f6` contains the working-tree batch from §5. Both ARM builds passed. The 15 host menu screenshots were byte-identical to the pre-change build. Six fresh injections on the pinned QEMU passed the M1 and M2 input checks, with no leaks and a worst measured heartbeat gap of 3.312 s. The later 24-injection stress run passed in one pinned VM and one `im.elf` process with zero input leaks (`16c0c2c`).
- `cae6d1f` makes the regression harness use the kit lens by default for `-c`. The exact pinned QEMU passed the full three-wake capture regression, including MTP, SD removal and reinsertion, new JPEG and ARW files, playback, and a final shell check. See `docs/RE/emulator/RE_EMULATOR_FIDELITY.md` §19.3.
- `ebf60ef` returns to shooting after a completed S57/S58 stock hand-off. Both items passed five focused patched twin runs on the pinned emulator, including return to shooting and reopening the custom menu. See §4 for the remaining full menu repeat. See `docs/RE/menu/0013` §9.
- The standalone AE/AF WIP commit `6a37955` builds from a separate checkout. A later isolated run populated only the OPD count and sum records and moved the stock P-mode OSD from 30 s to 1/4000 s. The aperture stayed at F1.0. AF-S reached start and release messages without a focus-drive block or an AF peak. See `docs/RE/emulator/RE_EMULATOR_FIDELITY.md` §20.
- The latest standalone acceptance rerun recorded the half-press, the stock `ExitCompleted` broadcast, and `/proc/a5k_emunand` reporting UP before the NAND snapshot. Launcher exit 0 and the CFW aspect and quality changes passed. The later five-session acceptance and final stock cold reload both passed (`docs/RE/boot/0029`).
- The pinned QEMU completed 10 auto-power-off and wake cycles in one boot, followed by still capture and playback. The subsequent MOVIE attempt showed the REC indicator without an advancing timer or a video file. See `docs/RE/emulator/RE_EMULATOR_FIDELITY.md` and `docs/RE/movie/0003`.
- A later integrated trial captured six JPEGs and displayed their thumbnails in the CFW gallery. All six decoded from the SD image. The runner stopped because it expected the stock playback path. The next run accepts either playback path with separate positive checks and still requires five cold sessions. See `docs/RE/boot/0029`.
- The extended single-VM input trial passed eight cycles before an inconclusive PID comparison on the ninth. A retry captures process and kernel diagnostics if the identity check fails. `f55b71d` and `01dcda9` add teardown cleanup for the debug worker, canvas, and gallery index. Runtime validation of the cleanup is pending. See `docs/RE/input/0004`.
- The pinned integrated run on `01dcda9` passed two guarded sessions with lever shutdown. A third cold boot restored the previous card settings and saw all 12 remaining JPEGs. The scripted quality input then wrapped from Standard to RAW and the three shutter presses produced no new JPEGs. The five-session gate remains open. The revised runner alternates Fine and Standard, validates the JPEG grade before capture, and saves the SD and NAND checkpoints after each passing session. See `docs/RE/boot/0029`.
- The older debug reinjection retry passed 12 cycles in the same `im.elf`. The guest shell stopped responding during cycle 13 while HMP remained reachable. The `01dcda9` cleanup build then passed 24/24 in one pinned VM and one `im.elf` process, with no input leaks. Every teardown returned to 159 threads. Library mappings remained and reached 96 at cycle 24. See `docs/RE/input/0004`.

- Pinned acceptance Part 2A passed five guarded sessions and the
  final cold-boot continuity check. The fifth session passed on retry
  from the verified session-4 checkpoint. Final reload restored 3:2
  Fine and all 27 JPEGs. Auto power-off, NAND identity, both FAT checks
  and decoding all 27 primary frames passed. See `docs/RE/boot/0029`.
- The pinned USBX constructor timeout case passed with the same camera
  process and working menu and capture. The first two power cuts passed
  NAND comparison, SD FAT checks, fresh stock boot and relaunch. The
  second cut was timed from the shutter input. The card-absent cut then
  passed after a nonzero backlog was verified. Format refusal passed with
  the guard up and clean NAND and SD FAT. The latest detached run passed
  lever shutdown and cold recovery with unchanged NAND and clean FAT. See `docs/RE/boot/0029`.

## 1. Goal and definition of done

- Active goal: **"CFW and emuNAND complete in the emulator, and the emulator itself working fully."**
- Owner's definition of "CFW complete": it boots, **and every stock menu item works through our UI in the emulator and gives the same result as the stock firmware** (twin-run comparison: same keys on stock and on ours, compare stored Backup bytes / CVPDM group reads / screens).
- Not done yet. See §4 for what is open.

## 2. Standing rules learned this session (in addition to CLAUDE.md)

- **Real camera: do not touch it.** It was handed to another agent. Device state changes only on an explicit instruction for that exact step; a status report ("telnet is on") is not approval.
- Emulator work: do everything without asking.
- None of our files on `/setting` on the real device; everything on the SD card. No card ⇒ stock boot.
- Parallel work with opus subagents, each on its own emulator ports and scratch dir.
- Emulator harness rules: stop VMs with the HMP `quit`; never `pkill -f`/`pgrep -f` with a pattern that matches your own command line; no `sleep N` followed by another command in one Bash call (use until-loops / background jobs); always work on a copy of `packages/emulator/state/a5000_clean.nand`.
- Recommended emulator mode: `export A5K_DET=1` with `packages/emulator/run.sh` (deterministic SMP; run.sh adds `rr-irq-hold=1`). gdb breakpoints miss code on vCPUs 2/3 — use the `a5ktrace` plugin. HMP `xp` of GIC registers returns 0 — use the gdb stub.
- **Binaries handed to others must correspond to a commit**: pinned builds live in `packages/emulator/qemu/build-linux-acc/qemu-system-arm.<shortcommit>`. `build-linux-eng` is a working build and may contain uncommitted WIP.

## 3. What is done (all committed and pushed; HEAD 22883c3 at the time of writing)

### Card CFW / emuNAND
- Guard module (FTL-leaf shadow on an SD extent, `/setting` overlay, SD gate, card-away states, NOHOT, monotonic away clock), card checker (`a5kstore watch`), Mass-Storage defence, `/proc/a5k_emunand`, launcher exit codes 0/1/2/3/4/5. Emulator acceptance 2 PASS (boot/0028).
- Launcher app `packages/android-app-launcher/` (b2e-8).
- Second-session hang fixed: a loader-lock deadlock (a constructor touched the FUSE card from inside dlopen). `a5kinject` now has bounded waits (exit 0 ok / 3 fault / 4 timeout / 5 cannot stop thread / 6 attach timeout), and the usbx step is non-fatal (usb/0004).
- **Settings persistence across guarded sessions**: a sweep of all 64 value rows (menu/0014). Six models read their value only at boot (Folder Name, File Number, HDMI Res., CTRL FOR HDMI, Language, Airplane Mode). After resync they are repaired through stock Element writes (`resync.cpp` `kCached`). NAND is byte-identical per session.

### Custom USB channel
- Ext-cmd 0xA5 over MTP vendor ops, protocol 3. The hang was a lock-order deadlock with Sony's PTP thread (usb/0003). 65 min soak: 0 hangs.

### Our UI (Track B) — menu
- Menu = the stock inventory (101 items, 107 rows), generated from `uicore/tools/a5000_menu.py`. Writes go only through stock handlers (Element setValue / execProc / stock model call / stock views).
- **Twin-walk score SAME 99 / 101** (menu/0012 → 0013). Baseline in menu/0011 was 15.
- Playback greying fixed: model/BROWSER is prepared when our menu opens, as the stock menu does. Stock option lists for delete / view mode / index / protect / print.
- Our overlay now owns its **own 600 KiB OSD plane** (MA calls as the stock screen table uses) instead of the stock `grm_sens_work` buffer. Holding that buffer blocked captures and the Wi-Fi apps' image-DB check (display/0013).
- Overlay visible again after the Wi-Fi app exits (deferred present-disable). Gallery rescans on PLAY.
- Mode-dependent greying matches stock 101/101 in M and SCN.

### Emulator
- Timing: lost ticks fixed; det mode; monotonic virtual clock; `rr-irq-hold` (hot-unplug race); GIC config kept through warm off; boot-time SoC watchdog armed as on the device; SS power-on reaches the UI. Mixed session 12/12; `a5k_regress.sh` green.
- Run-time card in/out (`a5kkey.py card in <img>`), USB sessions repeat (replug hold 1.5 s).
- Lens HLE stays attached (capability blocks 02/03/04, per-frame 05/06), lens power-off fast.
- **Still capture**: full press writes `_DSCxxxx.JPG` + `.ARW` through the firmware's own file path. The chain is the CA sub-micro handshake, the IDT frame end, SPICA units and the SA0 JPEG codec HLE. The picture is synthetic.
- **Playback shows the picture** (rotate/resize unit, mdma linked lists, YUV layer). Orientation sensor = level (Exif 1).
- Face-detection pyramid unit modelled. Before, capture/PLAY died after ~4 live-view sessions.
- `a5k_regress.sh -c` checks capture → file → playback.

## 4. Open items, in priority order

### CFW (owner of the last work: the "CFW finish" agent)
1. **First-MENU fixes verified.** The original batch is in `45961f6`, and the later teardown build passed 24 consecutive cycles in one pinned VM without input leaks (`docs/RE/input/0004`).
2. **S57 Send to Computer / S58 View on TV**: five pinned twin pairs per item passed, including CFW return to shooting and menu reopen (menu/0013 §9). The full 101-item repeat remains open.
3. **Area Setting / DST**: verified on the pinned emulator with `7d80667`. Session 2 restored +570 minutes and DST +60 on both stock screens, the UTC base was unchanged, and NAND matched its guard-up snapshot at both shutdowns (`RE_RTC` §10). **Display Rotation** offers Manual and Off on stock a5000. CFW now follows the stock Auto visibility rule (`425b28f`). Pinned CFW key input reproduced Manual → Off → Manual and the matching Backup values. The guarded cold-boot repeat restored Off and kept it after the stock menu walk.
4. Movie P menu availability matched on all 101 stock item IDs. The pinned stock menu opened after both MENU edges reached ViewManager about 49 s after enqueue. M and SCN also passed (menu/0012).
5. The UI-only capture and Delete pair matched the surviving stock JPEG and rendered ARW pixels (menu/0013). The eight availability-only items in the original audit have focused follow-up evidence. S28 matched the Auto-to-Off group and Backup changes after switching to Fine JPEG, Single drive and AF-S. Subject cropping during capture remains open. S85 matched live and cold Backup reads, and the new stored-value check passed for On and Off. Demo playback remains open.
   S05/S06 matched the stock Backup and group changes through the CFW menu keys in native Panorama mode. A complete panorama capture remains open. S76 reached 4K output setup with both line channels. The packed diagnostic produced the correct colors at eight sampled 4K positions. The descriptor-driven candidate accounts for the RC unit’s 28-word strip transfer and reproduced the diagnostic colors on the stock path. CFW and stock produced byte-identical confirmation and 4K output frames on `377e6c5`.
   The pinned S45 repeat matched the Pre-AF change in AF-S mode on both sides (menu/0013).
   The pinned S80 repeat verified the CFW Volume picker 0 → 1 against the stock forward slider step (group 123 raw 14). The CFW Backup snapshots also verified `0x0107004A: 01 → 02`.
6. **Final integrated acceptance (Part 2)** → `docs/RE/boot/0029. card-cfw-final-acceptance-emulator.md`:
   - A: passed five consecutive guarded sessions and the final stock cold boot, with byte-identical NAND and clean FAT.
   - B: the negative and safety cases passed, including orderly detached shutdown and fresh recovery.
   - C: the 64-row persistence sweep passed with both guarded shutdowns. The full twin-walk regression remains open.
     The current generic run names 84 of 101 rows on the stock side and 93 on the CFW side. Some named rows only open a view or check availability. Count the final result from the row evidence and the focused action runs. The fresh Image Index key repeat passed the 12-to-30 selection, Backup byte and stock index entry on both sides. Those pinned index grids matched and the thumbnails remained black. The separate `426f8e9` emulator build rendered eight distinct thumbnails and both portrait rotations by wiring both resize instances. The stock grid and all 19 P3D checks passed. Cold capture and playback matched on pinned and dual-resize builds. The three-wake run still failed its timing, capture, and playback checks (`RE_SA_JPEG`).
     S23 entered the same native magnifier views through both menus. The first comparison exposed a different half-press return target. Commit `209afd5` changes that return path and passes both ARM builds. Its pinned repeat returned to CFW shooting on half-press and reopened the CFW menu. The stock scaler trace recorded different ratios at ×1.0 and ×6.8 (RE_LIVEVIEW_IMAGE §1.3).
     Fresh pinned S01 key runs committed P → A on both sides (`group 193: 2 → 3`, `0x01070009: 01 → 02`). Stock showed A on the shooting display. CFW opened the stock dial and returned to its own Shooting Mode menu row after confirmation.
     Focused S95 runs created `101MSDCF` and `102MSDCF`, confirmed `101MSDCF`, and verified new JPEG/ARW pairs in that folder on both sides. The CFW run entered the native picker through action dispatch. S96 created `101MSDCF` in Standard Form on both sides. The Date Form trial created `10161216` on both sides and matched Backup `0x01070021` through stock and CFW menu keys (menu/0012).
     S50 Superior Auto image extract matched with normal stock and CFW keys in Single drive, including group 72 and Backup `0x01070785`. S40 saved the same DISP checklist byte. The custom shooting OSD now cycles enabled layouts and samples channel 51 for its histogram. The pinned physical-input repeat used the FuFsys-compatible keymap filename. It cycled all four modes, returned to an identical initial frame, and matched the seven luma histogram bins. S99 and S100 native dialog contents matched once the media counts settled (menu/0012).
   - D: passed on the pinned emulator. 10 JPEG + 10 ARW; lowest MemFree 8,080 kB from 51 in-burst samples.

   Use the **pinned emulator binary** `packages/emulator/qemu/build-linux-acc/qemu-system-arm.a1c673d` (md5 2d614e6b5b59f5fa326985d1f21e8d06, eng a1c673d = outer 22883c3).

### Emulator (owner of the last work: the "Emulator: playback, AF, movie, flash" agent; inner worktree `/root/projects/a5k-qemu-eng`, branch `eng`)
1. **AF + AE metering**. The clean NAND is in MF (Backup 0x010700AF = 1); set AF via the stock menu. Live-view AE statistics are not written by the model (OPD result +0xF48 = 0x1000, luma at +0x600), so P/Auto settle on 30" F1.0. WIP for the AE stats is in `hw/misc/cxd90014_opd.c`, behind a default-off property. Then decode the lens 05/06 fields (focus position, aperture f/3.5–5.6, AF/MF), focus drive, and an AF evaluation peak [H].
2. Auto review saves JPEG and ARW and opens the review overlay, with black image pixels on-screen. The saved preview and thumbnail decode offline. Diagnostic index builds made all eight thumbnails visible by preserving the fragment accumulator, but still showed wrong colors or unwritten areas. The pinned index path and general shader fix remain open (`RE_SA_JPEG` §6 and §7).
3. Flash: charge state and pop-up → OSD; flash capture.
4. Movie: MOVIE shows REC but writes no clip. Find the gate; expect a video-encoder HLE.
5. Intermittent power-off and wake failures remain open (RE_EMULATOR_FIDELITY §19.3). A pinned soak passed 30 hot resumes. The same run failed the following USB, SD and capture checks. Separate runs verified the five-minute timeout restoration and MTP, with intermittent SD, capture, and shell failures.
6. The pinned `build-linux-acc` file passed `a5k_regress -n 3 -c` with zero failed checks (`RE_EMULATOR_FIDELITY` §19.3).

### Real device (only on the owner's explicit go; device currently with another agent)
- The no-HOT probe (boot/0026) shows whether the bootloader honours `pm.sus_error`.
- The card still holds the OLD module (37ad59c7). Re-upload the current builds before any device test.
- New `a5kinject`, own OSD plane, capture with our UI, USB protocol 3: none of these have been run on the device.

## 5. Files from the original working-tree batch

```
packages/custom-binary-app/platform/a5000-inproc/{camera_inproc.cpp, display_rigel.cpp, input_createevent.cpp, resync.cpp, resync.h}
packages/custom-binary-app/uicore/include/uicore/{app.h, camera_model.h, log.h, platform.h}
packages/custom-binary-app/uicore/src/{app.cpp, canvas.cpp, gfx/gfx.cpp, log.cpp, model/camera_model.cpp, ui/screens/menu_cascade.cpp}
docs/RE/input/0004. first-menu-leak-heartbeat-and-key-pairing.md   (new)
docs/RE/input/README.md, docs/RE/display/0013 (§7 partial)
```

Inner emulator tree: `eng` is clean at a1c673d; the AE/AF work-in-progress was parked on branch `eng-wip-ae-af` (6a37955, not regression-tested).

Session end: both background agents were stopped (TaskStop) before sending final reports; their VMs were shut down (HMP quit), stray Ghidra servers killed, NAND copies in the scratch deleted. The TODO checklist is in `docs/AI_DOCS/0002.TODO.md` (top block "OPEN — CFW / emuNAND / emulator").

Before committing:
1. `cd packages/custom-binary-app && ./build.sh a5000-inproc`.
2. Run the host build and `menu_compare` (uicore changed).
3. Re-run the first-MENU verification.

## 6. Where things are

- **Scratch harnesses** (may be lost on reboot):
  - `/tmp/claude-0/s/866548953807/scratchpad/emu3/`
    - `final/`: CFW finish, twin/acceptance queue scripts `q.sh`, `h2.sh`, `p2.sh`, `g3.sh`.
    - `pb/`: menu twins, sweep sw1–sw4.
    - `audit/`: twin-walk harness, image-DB card recipe.
    - `eng/`: emulator capture/regress drivers, `tools/fatcat.py`.
    - `usbhang/s2/`: two-session launcher runs.
    - `fin/`: acceptance 2.
  - Each has an `env.sh` pattern (TAG, ports).
- **Emulator builds**:
  - `build-linux-acc` (pinned, per commit).
  - `build-linux-eng` (working).
  - `build-linux-fid`, `build-linux-hot` (older; do not rebuild in place).
  - Export inner → outer: `QEMU_TREE=/root/projects/a5k-qemu-eng packages/emulator/tools/export-qemu.sh` (exports HEAD only).
- **Key reports**:
  - boot/0028 (CFW integration),
  - menu/0011–0014,
  - display/0013,
  - usb/0003–0004,
  - emulator/RE_EMULATOR_FIDELITY (§14–19), RE_ENGINE_START, RE_SA_JPEG, RE_LENS_EMOUNT,
  - input/0004 (uncommitted).
- **Builds** (from `packages/custom-binary-app`):
  - `./build.sh a5000-inproc`
  - module: `docker run --rm -v "$PWD":/work a5k-cross make -C /work/emunand emunand shadow` (the `shadow` target must stay md5 6c31410791ebbbf74a8fdd28479ae646)
  - usb: `make -C /work/usb` in the same container
  - `sh -n emunand/launcher/LAUNCH.SH`

## 7. Suggested first steps next session

1. `git status`: deal with the §5 batch (build, verify, commit, push).
2. Check whether the two background agents left a final report in the conversation. If not, their state is the files listed above plus the inner `eng` branch log.
3. Restart work as two agents:
   - **CFW finish**: §4 CFW items 1–6, ending with boot/0029.
   - **Emulator**: §4 emulator items 1–6.

   Keep the pinned-binary rule. Update `docs/assets/re-progress.svg` and `packages/custom-binary-app/STATUS.md` after the acceptance.
