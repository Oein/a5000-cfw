# EMULATOR_EXPERIMENT_PLAN_2026-12 — device-independent experiments ready to run now

> Operator runbook. The real a5000 is unreachable; the local QEMU `sony-a5000`
> machine is available. This plan gives two **concrete, copy-pasteable**
> experiments with exact commands, what to capture, and the pass/fail signal:
>
> 1. **§1.2 +28-vs-+16 path-B ch53-record device-seal** — deliberately drive
>    *stock* into funcMode 23 (nothing consuming the keys) and dump the ch53
>    submit record, resolving whether the FbContainer (path-B) widget record
>    conveys phys at `+20` or only as a BMP handle at `+28`
>    (`docs/RE/display/0005 §1.2 / §6.2 / §8.1`).
> 2. **`engine_host --go` sole-owner-boot bring-up** — reproduce the
>    *deterministic* `dmode=0` sole-owner boot (the `RUNG2_IMPLEMENTATION_SPEC
>    §7.1` nondeterminism is resolved by §7.4; see below) and re-run the `--go`
>    bring-up to its current frontier.
>
> Everything here is analysis / observation only. No device writes. No flash
> writes on the emulated NAND beyond `/setting` (reboot-recoverable). Zero brick
> risk (CLAUDE.md §1). All work on a **copy** of a pre-damage NAND image.

Scope note on fidelity (read first): the emulator is a degraded camera model —
in funcMode 23 it has historically shown `camModelReadable=0` and never
composited the stock menu/info view on the panel (`display/0005 §7 caveat (b)`,
§8.1). So Experiment 1 has **two scientifically useful outcomes**: either the
path-B builder fires and we read the record (device-seal resolved on the
emulator), or it never fires — which independently corroborates the real-device
probe `display/0005 §8.7` (funcMode 23 panel = PATH-A SenserIf, FbContainer
UNBOUND phys=0). Both are reportable results; neither is a "failure".

---

## 0. Common preconditions (do once per session)

All paths below are relative to `packages/emulator/` unless absolute. Use the
**Linux** QEMU binary (`qemu/build/qemu-system-arm` is a macOS Mach-O and will
not run on this host — this was the real cause of earlier "boot failed" reports,
`RUNG2 §7.4(a)`).

```bash
cd /root/projects/sony-a5000-custom-firmware/packages/emulator

# 0.1 Pick the Linux qemu and the firmware tree (device-private, gitignored).
export A5K_QEMU="$PWD/qemu/build-linux/qemu-system-arm"
export A5K_FW="/root/projects/sony-a5000-custom-firmware/packages/data/firmware"
file "$A5K_QEMU"   # must say: ELF 64-bit LSB ... x86-64   (NOT Mach-O)

# 0.2 Work on a COPY of a known-good, pre-damage NAND (never mutate the pristine
#     images). state/a5000.nand may be degraded from prior sessions; the
#     2026-11-13/14 images (e.g. try_v.nand) are full pre-damage provisions.
cp -v state/try_v.nand /tmp/claude-0/s/866548953807/scratchpad/exp.nand
export A5K_NAND=/tmp/claude-0/s/866548953807/scratchpad/exp.nand

# 0.3 Build the a5ktrace TCG plugin as a Linux .so if stale (tools/liba5ktrace.so
#     already present). One-line build if needed:
cc -shared -fPIC -o tools/liba5ktrace.so tools/a5ktrace.c \
   -Iqemu/include/qemu $(pkg-config --cflags --libs glib-2.0) 2>/dev/null \
   || echo "liba5ktrace.so exists; rebuild only if a5ktrace.c changed"
```

Launch convention used throughout (root shell on a TCP socket + an HMP monitor
for `sendkey`/`screendump`; headless because the default GTK display aborts on
this host, `RUNG2 §7.4(a)`):

```bash
# SHELL=46310 (a5kshell.py), MON=56310 (HMP via mon.py), DISPLAY none.
A5K_SHELL=46310 ./run.sh -display none \
  -monitor tcp:127.0.0.1:56310,server,nowait   # add plugin args per experiment
```

Helpers:
- Guest shell:  `python3 tools/a5kshell.py --port 46310 run '<cmd>'`
- HMP monitor:  `python3 tools/mon.py 56310 'sendkey m 300'`  /  `'screendump /tmp/x.ppm vph 1'`
- Panel view:   `python3 tools/panelview.py /tmp/x.ppm`  (applies the 640→853 panel stretch)

Key map (verified, `qemu/hw/arm/sony_a5000.c` ~L811-996, README §Keys):
`m` = MENU (front key 2 → opens `ViewSettingMenu`, funcMode 23);
`up`/`down`/`left`/`right` = control-wheel 4-way (ADC ladder); on the a5000 the
**control-wheel UP is the physical DISP** (`display/0005 §8.6`) → repeated `up`
in the stock shooting view cycles DISP → `ViewShootingInfoDisp` (funcMode 23).
`p` = PLAY (funcMode 21). Hold ≥300 ms (av-cam samples buttons ~every 43 ms) and
wait a few seconds before a screendump (the input→engine→UI pipeline lags ~1 key).

---

## 1. Experiment 1 — §1.2 +28-vs-+16 path-B ch53-record device-seal

> ✅ **DONE 2026-12-10 (operator-away). RESULT: RESOLVED (phys@+20).** Ran exactly
> as specified on `a5000_clean.nand`, pure stock. Bootstrap needed one addition the
> draft omitted: `libobj=1` alone does NOT resolve the base (the `find_libobj` walk
> only runs from a `hit()`, and fn= probes can't arm without the base = chicken/egg);
> add a never-matching kernel probe `pc=0x400f9940,r0=0xdeadbeef` (sys_ioctl) so
> every ioctl in the `Appframework` task triggers discovery → `A5KB libObj base
> 059ed000`, 75 libs scanned, 6 probes armed. Use relative `+OFF` probes (depend only
> on libobj_base), not `libObj.so+OFF` (depends on the lib table too). 187 submits,
> **ALL path B** (`pathA_senserif`=0, no sensor), every record **phys@+20**
> (`0x8f758000⇄0x8f7ee000`). Full write-up = `docs/RE/display/0005 §8.9`; raw dump =
> `packages/data/re/display/exp1_pathb_record_dump.txt` (gitignored). Caveats: path-A
> never runs on the emulator (mirror of the device, §8.7); the OSD buffer was empty
> paint (uniform `0x000f`) → §7.42 render-wall re-confirmed.

### 1.1 Objective and the exact question
`display/0005 §1.2` split the ch53 OSD submit into two record formats, both
reaching the single post point `vdf_if_port_send_update` (`sub_5DC3D4`
@`0x5DC3D4`):
- **Path A (SenserIf shooting, `sub_5D99D0` @`0x5D99D0`):** raw phys at **`+20`**,
  constant `0x103`/`1` at `+16`, BMP obj at `+28`. PROVEN; our detour-swap wins here.
- **Path B (FbContainer widget, `sub_5DD33C` @`0x5DD33C` → `gen_struct_for_update`
  `sub_5DD190` @`0x5DD190` → gate `sub_5DCAB4` @`0x5DCAB4` → `sub_5DCC1C`
  @`0x5DCC1C` → `sub_5DC3D4`):** the open question — does the record carry raw
  phys at `+20` (the 2026-11-20 / `display/0007 §7` correction says yes, via
  `BMP_GetPhysicalAddress(bmp, rec+20)`), or **only** a BMP handle at `+28`?

The decision controls whether `my_vdfSend`'s `+20`-only swap can ever win in
funcMode 23, and thus whether fix ③ (swap path-B too) is even viable.

### 1.2 Method — a5ktrace on pure stock (no injection)
"Hook NOT consuming" is realized most cleanly by running **pure stock with no
`a5kinproc.so` injected at all** and observing the engine's own records with the
a5ktrace plugin. This removes every confound from our createEvent hook and from
`my_vdfSend`. a5ktrace resolves `libObj.so`'s runtime base itself (`libobj=1`,
at the first `Appframework` thread hit) and then interprets `libObj.so+OFF`
probe lines (`a5ktrace.c` L58-59, L84-90), dumping words at r0 — exactly the
record pointer `sub_5DC3D4` receives in r0.

### 1.3 Preconditions
- §0 done (Linux qemu, copied NAND, plugin built).
- `/setting/mode/dmode` **absent** (normal stock boot, im.elf runs). If a prior
  experiment planted it: `a5kshell.py ... run 'rm -f /setting/mode/mode/dmode /setting/mode/dmode; sync'` and reboot.
- No `a5kinproc.so` deployed; this is pure stock.

### 1.4 Probe file
Write the probe list (reloadable; a5ktrace re-reads on mtime change):

```bash
cat > /tmp/claude-0/s/866548953807/scratchpad/vdf_probes.txt <<'EOF'
libObj.so+0x5DC3D4 vdf_submit
libObj.so+0x5D99D0 pathA_senserif
libObj.so+0x5DD33C pathB_flush
libObj.so+0x5DD190 pathB_genstruct
libObj.so+0x5DCAB4 pathB_gate
libObj.so+0x5DCC1C pathB_update
EOF
```

### 1.5 Launch with the plugin
`fnwords=8` dumps the 8 words (32 B) at r0 — the full record `sub_5DC3D4` is
posting; `fncap=3000` so the hot path is not truncated; `ts=1` timestamps every
hit so a `pathB_flush`/`pathA_senserif` line can be attributed to the
`vdf_submit` that immediately follows it; `libobj=1` triggers base discovery.

```bash
A5K_SHELL=46310 A5K_QEMU="$A5K_QEMU" A5K_FW="$A5K_FW" A5K_NAND="$A5K_NAND" \
  ./run.sh -display none -monitor tcp:127.0.0.1:56310,server,nowait \
  -d plugin -D /tmp/claude-0/s/866548953807/scratchpad/vdf_trace.log \
  -plugin "$PWD/tools/liba5ktrace.so,libobj=1,fn=/tmp/claude-0/s/866548953807/scratchpad/vdf_probes.txt,fncap=3000,fnwords=8,ts=1"
```

Wait for the full boot (≈60-90 s; stock UI = live-view). Confirm libObj base was
found (proves probes are armed):

```bash
grep -m1 "A5KB libObj base" /tmp/claude-0/s/866548953807/scratchpad/vdf_trace.log
```

### 1.6 Drive stock into funcMode 23 (two independent triggers)
Do these one at a time, pausing ~3 s, so the trace is attributable:

```bash
M=56310
# (a) MENU -> ViewSettingMenu (funcMode 23)
python3 tools/mon.py $M 'sendkey m 300'
sleep 3
python3 tools/mon.py $M 'sendkey down 300'; sleep 2   # move the menu highlight (dirties a widget)
python3 tools/mon.py $M 'sendkey up 300';   sleep 2
python3 tools/mon.py $M 'screendump /tmp/claude-0/s/866548953807/scratchpad/menu.ppm vph 1'
# exit back to shooting, then:
python3 tools/mon.py $M 'sendkey m 300'; sleep 3

# (b) DISP (control-wheel UP in shooting) -> ViewShootingInfoDisp (funcMode 23)
for i in 1 2 3 4; do python3 tools/mon.py $M 'sendkey up 300'; sleep 2; done
python3 tools/mon.py $M 'screendump /tmp/claude-0/s/866548953807/scratchpad/disp.ppm vph 1'

# (c) PLAY (funcMode 21) widget path, for a third path-B sample
python3 tools/mon.py $M 'sendkey p 300'; sleep 3
```

Optional corroboration that the engine really is in 23 (read-only, in-proc):
inject the read-only `mdl_so.c` probe (`getCurrentFuncEventMode`) OR simpler,
just confirm from the panel screendump that the menu/info view is up.

### 1.7 What to capture
- `vdf_trace.log` — grep the record dumps and the path labels:
  ```bash
  L=/tmp/claude-0/s/866548953807/scratchpad/vdf_trace.log
  grep -nE "pathB_flush|pathB_genstruct|pathB_gate|pathB_update" $L | head
  grep -nE "pathA_senserif" $L | head
  # the 8-word record each vdf_submit posts (r0 words):
  grep -nE "vdf_submit" $L | head -40
  ```
- `menu.ppm` / `disp.ppm` panel screendumps (did the stock menu/info composite
  at all, or is the panel still the shooting OSD → camModelReadable=0 case).

### 1.8 Pass / fail signal
Attribute each `vdf_submit` to the probe that fired just before it (by `ts=`).
For a **path-B** submit (preceded by `pathB_flush`/`pathB_update`, NOT
`pathA_senserif`), read the 8 r0 words = the 32-B record:

| Field | Word idx (r0) | Reading |
|---|---|---|
| `+16` pin/layer | word 4 | `0x103`/`1` = layer id (path A value) vs a container field (path B) |
| `+20` raw phys | word 5 | **non-zero `0x8xxxxxxx`/`0x9xxxxxxx` ⇒ phys IS written at +20** |
| `+28` BMP handle | word 7 | small heap handle (`0x00xxxxxx`) |

- **RESOLVED (phys@+20):** a path-B-attributed submit shows a non-zero phys in
  word 5 **and** a correlated handle in word 7 ⇒ confirms the `display/0007 §7`
  correction; fix ③ (swap path-B at +20) becomes viable. Update `display/0005
  §1.2`/§6.2 from `[?]` to PROVEN-on-emulator.
- **RESOLVED (handle-only):** path-B submit shows word 5 == 0 (phys NOT at +20),
  phys conveyed only via word 7 ⇒ original §1.2 claim holds; `my_vdfSend`'s
  `+20`-only swap can never win in 23; the only fixes are ①② (block entry) or ③
  teaching `my_vdfSend` the `+28` handle format.
- **DECISIVE NEGATIVE (path-B never fires):** `pathB_flush`/`pathB_genstruct`
  produce **zero** hits across (a)(b)(c) while `pathA_senserif`+`vdf_submit`
  keep firing (n=1, 640×480 records) — i.e. the emulator feeds ch53 only via
  path A even in 23, and the FbContainer widget path never runs
  (`camModelReadable=0`, panel shows stock shooting OSD not the menu). This is a
  **reportable result**: it independently reproduces the real-device probe
  `display/0005 §8.7` (ch53==SenserIf 0x9ac00000, FbContainer UNBOUND) and
  confirms §1.2's genuine FbContainer format is **not isolable on this emulator**
  → stays device-sealed. (This is the most likely outcome given §8.1.)

### 1.9 Teardown
```bash
pkill -f qemu-system-arm          # never reuse the monitor port
rm -f /tmp/claude-0/s/866548953807/scratchpad/exp.nand   # the working NAND copy
# pristine state/*.nand untouched; no git-tracked file changed.
```

### 1.10 Fallback (if pure-stock path-B won't fire but you still want the record)
Deploy the instrumented route-b `a5kinproc.so` (FM:/vdf23: build,
`display/0005 §7`) with the SD FAT injector (serial push corrupts binaries;
`display/0005 §7 "Deploy unblock"`): write the `.so` into a copy of a known-good
FAT32 `state/sd.img` with a stdlib FAT32 injector (`fatinject.py` family),
boot with `A5K_SD=<copy>`, copy from `/android/mnt/sdcard` to tmpfs
`/android/a5k/` (md5-verify), then `tools/a5kinject <im.elf-pid> <so> c37cc`.
This still only sees records that stock actually submits, so it does not escape
the §1.8 DECISIVE-NEGATIVE case — the a5ktrace pure-stock path is strictly more
informative and is the recommended primary.

---

## 2. Experiment 2 — `engine_host --go` sole-owner-boot bring-up

### 2.1 Objective + status correction
`RUNG2 §7.1` reported the `dmode=0 → no im.elf` sole-owner boot as
**nondeterministic**. **That nondeterminism is resolved** (`§7.4(b)`): it was the
*degraded FAT*, not the mechanism. On a **clean pre-damage NAND** with the Linux
qemu, `dmode=0` deterministically yields a cold boot where
im.elf/bootin/scalaralauncher are all absent (69 procs vs 229). So the executable
"next step" is: reproduce that deterministic baseline, then run the §7.4-§7.10
sole-owner engine bring-up and re-run `--go` to the current frontier (the later
§7.x campaign already advanced far past first-boot; this step re-establishes the
reproducible launch pad the campaign depends on).

### 2.2 Preconditions
- §0 done. Use the **clean** copy as the NAND (`exp.nand` from §0.2, or copy
  `state/a5000_clean.nand`). Do NOT use `state/a5000.nand` (may be degraded) or
  `state/*.degraded*`.
- `engine_host` binary present: `packages/custom-firmware/build/engine_host`
  (and variants `engine_host_media`, `engine_host_pushev`). Confirm it is the ARM
  build intended for the guest (`file ...` → ARM).
- A reliable deploy channel. Serial push corrupts binaries under TCG
  (`§7.1 ❌`); in a **full normal boot** the `/android` tmpfs is writable and the
  serial push to `/android/a5k` is reliable (`§7.3`), so stage the binary during
  the normal boot **before** switching to `dmode=0`, OR use the SD FAT injector
  (§1.10) which is boot-mode-independent.

### 2.3 Step A — verify the deterministic sole-owner boot

> ✅ **DONE 2026-12-10. RESULT: deterministic sole-owner boot CONFIRMED.** On a
> clean `a5000_clean.nand` copy, a normal boot = 229 procs / `im.elf` pid 147;
> after `echo -n 0 > /setting/mode/dmode; sync` + HMP `system_reset`, the reboot
> yields **nproc=70 with `im.elf`/`bootin`/`scalaralauncher` all ABSENT**. This
> reproduces the §7.4(b) finding (the earlier `§7.1` nondeterminism was the
> degraded FAT, not the mechanism) and re-establishes the rung-② launch pad. NB:
> the guest ash has no `printf` applet — use `echo -n 0` to plant dmode. Step B
> (full engine_host `--go` bring-up) needs an ARM `engine_host` binary (only
> `engine_host_media`/`engine_host_pushev` variants are built) and is the
> open-ended rung-② render-wall (TODO §7.49.67/83 = in-person replacement-
> transition, not autonomous); Exp 1 §8.9 already showed the engine's own OSD
> buffer is empty-paint, so the wall is the view-paint stage, not the launch pad.
```bash
cp -v state/a5000_clean.nand /tmp/claude-0/s/866548953807/scratchpad/go.nand
export A5K_NAND=/tmp/claude-0/s/866548953807/scratchpad/go.nand

# Boot normally first, plant dmode=0, sync, reboot.
A5K_SHELL=46310 ./run.sh -display none -monitor tcp:127.0.0.1:56310,server,nowait &
# wait for full boot, then:
python3 tools/a5kshell.py --port 46310 run 'mkdir -p /setting/mode; printf 0 > /setting/mode/dmode; sync; cat /setting/mode/dmode'
python3 tools/mon.py 56310 'system_reset'
sleep 90
# Confirm sole-owner: im.elf / bootin / scalaralauncher ABSENT, ~69 procs.
python3 tools/a5kshell.py --port 46310 run 'for p in /proc/[0-9]*/comm; do cat $p; done | sort | uniq -c | egrep "im.elf|bootin|scalaralauncher|engine_host"; echo "nproc:"; ls -d /proc/[0-9]* | wc -l'
```
- **PASS:** no `im.elf`/`bootin`/`scalaralauncher` lines; nproc ≈ 69.
- **FAIL:** im.elf present or nproc ≈ 229 → the NAND copy is degraded; re-copy a
  different pre-damage image (`try_v.nand`, `try_main.nand`) and retry. (`§7.1`
  pinned the sole candidate as the `/setting` mount-vs-`check_mode_file` race on
  a torn FAT — a clean image removes it.)

### 2.4 Step B — engine kernel bring-up (sole owner), then `--go`
In `dmode=0` only the storage stack is insmod'd and `/android` tmpfs is absent
(`§7.4(c)`). Mount `/usr`+`/system`, insmod the 33 `/usr/kmod` engine modules in
init's authoritative order (`§7.4(d)`), insmod `liro adr=0x43541000`
(`§7.6`), then run `engine_host --go` backgrounded to a log file (the §6 method —
foreground streaming through the TCG getty is itself the bottleneck).

```bash
SH="python3 tools/a5kshell.py --port 46310 run"
# mounts (ext2→cramfs→vfat fallback per §7.4):
$SH 'mount -t ext2 /dev/nflasha16 /usr 2>/dev/null; mount /system 2>/dev/null; mount /setting 2>/dev/null; ls /usr/kmod | head'
# self-mount a fast RAM scratch + deploy engine_host there (or via SD injector §1.10):
$SH 'mount -t tmpfs tmpfs /mnt'
python3 tools/a5kshell.py --port 46310 push ../custom-firmware/build/engine_host /mnt/engine_host   # md5-checked
# insmod the engine modules in order (abbreviated; full list = §7.4(d)):
$SH 'cd /usr/kmod; for m in osal_utm osal_uipc utimer backup osal_ulogio input udate indctr i2c sircs stream stream2 usb_portMonitor usbg_sen usb_extcmd kikilog dmm upm nfc grm_ma grm_gles hdmi cec accel mag compass mcmn_drv ms_drv mmc_drv sprop; do insmod $m.ko 2>&1 | sed "s/^/$m: /"; done'
# the two with config args (as init uses them):
$SH 'cd /usr/kmod; insmod osal_ulogio.ko ulogio_initfile=/setting/ulogio.bin; insmod dmm.ko DmmConfig=/setting/DmmConfig.bin; insmod liro.ko adr=0x43541000'
$SH 'cat /proc/modules | wc -l; cat /sys/module/liro/parameters/adr 2>/dev/null'
# run --go backgrounded to a log (NOT foreground):
$SH '/mnt/engine_host --go > /mnt/eh_go.log 2>&1 &'
sleep 25
python3 tools/a5kshell.py --port 46310 run 'cat /mnt/eh_go.log'
```

### 2.5 What to capture
- The insmod roll-up (expect **36 modules load OK**; `sata_drv`/`msen_drv`/
  `usbg_adb` fail with "unknown symbol" and are harmless, `§7.5`).
- `liro` params read back (`adr=1129582592`=`0x43541000`).
- `eh_go.log` — the `--go` init roll: `odl_init → MWF_Init → ABT_init → infra_*
  → input_servant_init (the DRY-RUN-deferred step, first real sole-owner test) →
  uxengine/grm/DDS/udate → ScalarDaemon_Init → register sync-cb on 0x94016a →
  OSAL rcv loop → openView("view/STLREC")`.
- HMP `screendump /tmp/.../go.ppm vph 1` after `openView` (does the live-view /
  STILL_REC view render).

### 2.6 Pass / fail signal
- **PASS (baseline re-established):** 36 modules load, liro at `0x43541000`,
  `engine_host --go` reaches the OSAL rcv loop with no getty wedge, and the log
  shows the init symbols resolving as in the DRY-RUN (`§6`, 12/12 +1). This hands
  off to the current campaign frontier (the liro firmware-handoff / render
  object-graph work, `§7.6-§7.10` onward) — note the campaign has already driven
  this far; this step is the reproducible launch pad, not new ground.
- **PARTIAL:** `--go` stalls at `input_servant_init` (watch for a TCG CPU pin /
  getty wedge — the `§7.1`/`§7.3` risk). Then pin what its ctor waits on (OSAL
  queue id / device node) and stage it after the OSAL loop is live.
- **FAIL (getty dead / system hang):** matches `§7.3` kill-im.elf symptom — but
  here no im.elf was ever started, so a hang points at a missing engine driver
  insmod or the liro firmware handoff; `monitor quit`, re-copy a clean NAND,
  retry. Do **not** fall back to kill-im.elf (`§7.3`: HANGS/CRASHES; not a valid
  bring-up).

### 2.7 Teardown
```bash
pkill -f qemu-system-arm
rm -f /tmp/claude-0/s/866548953807/scratchpad/go.nand
# Removing /setting/mode/dmode (or just discarding the NAND copy) restores stock boot.
```

---

## 3. CFW relevance

- **Experiment 1** closes (or formally device-seals) the last open `[?]` in the
  ch53 OSD submit RE (`display/0005 §1.2`). The answer decides whether Track B's
  menu-in-funcMode-23 can ever ride path-B via `my_vdfSend` (fix ③) or must rely
  solely on blocking entry to 23 (fixes ①②, already shipped) — directly informing
  the render-cadence work (`display/0005 §8.6-§8.8`, funcMode-23 auto-exit).
- **Experiment 2** re-establishes the deterministic sole-owner (`dmode=0`, clean
  NAND) launch pad that the im.elf-free rung-② replacement path (`RUNG2 §7`,
  Option A) is built on — the engine_host `--go` bring-up that is the core of the
  future replacement transition (CLAUDE.md §4), exercised entirely in the
  emulator with zero brick risk.

## 4. Honest limits (what the emulator cannot settle)

- The genuine **FbContainer path-B record format** may be unreachable on this
  emulator (§1.8 DECISIVE-NEGATIVE) because the degraded model does not composite
  the stock menu (`camModelReadable=0`). The real device already answered the
  downstream question (`display/0005 §8.7`: ch53-in-23 = PATH-A, FbContainer
  unbound); the emulator run's value is to confirm reproducibility, not to
  override the device finding.
- The QEMU panel is **not a render oracle** for the engine view (`RUNG2 §7.32`);
  judge render by the `/dev/mem` buffer dump + `present rate` log, never by the
  screendump alone.
- Full im.elf-free rung-② live-view *implementation* is the in-person
  replacement-transition phase (CLAUDE.md §4) and is **out of scope** here; this
  plan stops at the observation-only bring-up.
