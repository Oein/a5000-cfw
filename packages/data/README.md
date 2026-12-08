# packages/data — private data (never published)

This directory holds **Sony proprietary material + private device data**. The repo is PUBLIC, so **only this `README.md` and `.gitignore` are tracked**; everything else is gitignored — never commit or publish it.

## Contents (local only)
| Path | Contents | Why private |
|---|---|---|
| `firmware/` | Original Sony firmware (`Update_ILCE5000V110.exe` → `.dat` → `unpacked/`) | Sony copyright |
| `rootfs_usr` (symlink) | Camera `/usr` binaries (`im.elf`, `libObj.so`, `viewUnified*.so`, etc.) | Sony copyright |
| `backup/` | **NAND.BIN / SETTING.TAR — the recovery lifeline** | Device-unique; never delete, never publish |
| `re/ida/`, `re/strings/`, `re/dumps/` | Decompiler output, strings, memory dumps | Firmware-derived |
| `re/{wbi,device,android,images,captures}/` | Device dumps, captures, personal data | Device-private |
| `android-design/` | UI assets extracted from framework-res | Firmware-derived |

## Re-acquisition
Anyone who clones the public repo must **generate/extract this data themselves**: extract the firmware from the Sony update (`fwtool`), take the NAND backup from your own device, and decompile with IDA/Ghidra. For the detailed procedure see `docs/AI_DOCS/0001.LOCAL_DEV_GUIDE.md`.

## Rules
- Do **not copy and commit** anything from here into another package or `docs/`. RE reports (`docs/RE/`) contain behavior descriptions + offset citations only (no decompiled source text or dumps).
