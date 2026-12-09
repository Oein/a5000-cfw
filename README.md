# a5000-cfw

A project to replace the stock camera UI of the Sony **α5000 (ILCE-5000)** with a simpler custom UI. The goal is not a side app but to replace the **core camera experience itself**, while **preserving 100% of the stock functions and options** and leaving Sony's imaging/engine processing untouched. All experiments follow a **zero-brick-risk** principle (RAM-only, reversible).

> Project overview and rules: [`CLAUDE.md`](CLAUDE.md). Direction / next steps: [`docs/AI_DOCS/0002.TODO.md`](docs/AI_DOCS/0002.TODO.md). Korean version of this file: [`README_KO.md`](README_KO.md).

## RE progress

![Sony a5000 reverse-engineering coverage](docs/assets/re-progress.svg)

<sub>Qualitative RE-coverage estimate (not a hard metric): 100% = mechanism reverse-engineered to **D2A-depth** (full causal chain traced end-to-end, both ends of every IPC, reproducibility verdict) + verified on device/emulator. Depth is tracked per subsystem in the [depth ledger](docs/RE/subsystems/0006.%20re-depth-ledger-and-d2a-program.md). The **overall figure spans both firmware RE and emulator RE** (reversing the hardware's behaviour into working QEMU device models — that is RE too, so it counts toward the project total); delivery tracks are implementation and are shown for context but excluded from the RE average. Firmware interfaces are near-complete and the control-plane subsystems (SDCom/D2A, settings, focus, menu/view-manager) are now at D2A-depth; the long tail is the imaging engine's pixel algorithms (DSP kernels are hardware-bound). Both cruxes of the `im.elf`-free replacement (② engine-session ownership via the Arbiter, and the live-view panel bring-up) are now statically mapped. Source: [`docs/RE/README.md`](docs/RE/README.md), [`packages/emulator/docs/`](packages/emulator/docs/), package STATUS files.</sub>

## Layout (monorepo)
```
packages/
  emulator/            QEMU sony-a5000 machine — the safe experimentation ground
  android-app/         Track A: ILCE Remote fork (Android app for UI-design validation)
  custom-binary-app/   Track B (primary): native custom UI injected into im.elf (route-b)
  custom-firmware/     Replacement transition (future plan)
  mobile-remote/       Companion phone app for the CFW (iOS-first + Android, Expo) — developed with a mock camera, no device needed
  tools/               Third-party checkouts + operational scripts
  data/                ⚠️ Sony proprietary material, device backups, decompiles — private (only its README is tracked)
docs/
  AI_DOCS/             Dev guide, direction / TODO
  RE/                  Reverse-engineering reports (per category + a global README)
```

## Status
- **Track B route-b**: render, menu, input, and camera read (while shooting) work on the real device. Current tasks = present responsiveness (cached mapping), per-view-mode overlay visibility. → [`packages/custom-binary-app/STATUS.md`](packages/custom-binary-app/STATUS.md)
- **Reverse engineering**: organized per category — display / camera / settings / input / menu / SDCom / boot / imaging, etc. → [`docs/RE/README.md`](docs/RE/README.md)

## Building
This repo contains **only code and public-safe documents**. Sony-derived / device-private data such as original firmware, decompiles, NAND backups, and the cross sysroot must be **generated locally under `packages/data/`** (procedure: `docs/AI_DOCS/0001.LOCAL_DEV_GUIDE.md`, `packages/data/README.md`). Track B build: `cd packages/custom-binary-app && ./build.sh a5000-inproc`.

## License / Caution
Sony firmware binaries and decompiled artifacts are not included in this repo (copyright). The reverse-engineering documents contain only behavioral descriptions and offset citations. Use only on a device you own, at your own risk.
