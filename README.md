# a5000-cfw

A project to replace the stock camera UI of the Sony **α5000 (ILCE-5000)** with a simpler custom UI. The goal is not a side app but to replace the **core camera experience itself**, while **preserving 100% of the stock functions and options** and leaving Sony's imaging/engine processing untouched. All experiments follow a **zero-brick-risk** principle (RAM-only, reversible).

> Project overview and rules: [`CLAUDE.md`](CLAUDE.md). Direction / next steps: [`docs/AI_DOCS/0002.TODO.md`](docs/AI_DOCS/0002.TODO.md). Korean version of this file: [`README_KO.md`](README_KO.md).

## Progress

![Sony a5000 project progress](docs/assets/re-progress.svg)

## Layout (monorepo)
```
packages/
  emulator/            QEMU sony-a5000 machine — the safe experimentation ground
  android-app/         Track A: ILCE Remote fork (Android app for UI-design validation)
  custom-binary-app/   Track B (primary): native custom UI injected into im.elf (route-b)
  custom-firmware/     im.elf-free replacement CFW (QEMU)
  mobile-remote/       Companion phone app for the CFW (iOS-first + Android, Expo) — developed with a mock camera, no device needed
  tools/               Third-party checkouts + operational scripts
  data/                ⚠️ Sony proprietary material, device backups, decompiles — private (only its README is tracked)
docs/
  AI_DOCS/             Dev guide, direction / TODO
  RE/                  Reverse-engineering reports (per category + a global README)
```

## Status

Card CFW and the `im.elf`-free replacement run in QEMU. See the [verification records](docs/verification.md) for tested features and open gaps.

Card CFW passed enrollment, still capture and cold reentry on 8 GiB and 32 GiB FAT32 cards. An 8 GiB card with a fragmented settings image was refused before the NAND guard started. [8 GiB verification](docs/RE/boot/0029.%20card-cfw-final-acceptance-emulator.md#release-card-cfw-on-an-8-gib-fat32-sdhc-fixture) · [32 GiB verification](docs/RE/boot/0029.%20card-cfw-final-acceptance-emulator.md#release-card-cfw-on-a-32-gib-fat32-fixture)
The packaged builder's 128 GiB exFAT profile passed native capture and cold overlay reuse. [128 GiB verification](docs/RE/boot/0029.%20card-cfw-final-acceptance-emulator.md#release-card-cfw-on-a-128-gib-exfat-fixture)

The replacement restores the same emuNAND session after refusing mechanical OFF while the enrolled FAT32 or exFAT card is away. Reinserting the card restores access after emuNAND verifies its identity and file ownership. The FAT32 replay also verified subsequent still capture.

## Building
This repo contains **only code and public-safe documents**. Sony-derived / device-private data such as original firmware, decompiles, NAND backups, and the cross sysroot must be **generated locally under `packages/data/`** (procedure: `docs/AI_DOCS/0001.LOCAL_DEV_GUIDE.md`, `packages/data/README.md`). Track B build: `cd packages/custom-binary-app && ./build.sh a5000-inproc`.

## License / Caution
Sony firmware binaries and decompiled artifacts are not included in this repo (copyright). The reverse-engineering documents contain only behavioral descriptions and offset citations. Use only on a device you own, at your own risk.
