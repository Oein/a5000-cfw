# docs/RE/storage

Reverse-engineering reports on removable-media / filesystem storage paths (SD/FAT media, the engine Fsys, FUSE bridges) — distinct from NAND flash (see [flash](../flash/README.md)) and `/setting` persistence (see [persistence](../persistence/README.md)). Status: 1 report (static Ghidra RE).

| No. | Title | One-line summary |
|---|---|---|
| 0001 | [infrafufsys-fuse-sd-media-bridge](<0001. infrafufsys-fuse-sd-media-bridge.md>) | libInfraFuFsys.so — FUSE bridge exposing the engine Fsys (SD/FAT media) at /android/mnt/sdcard |
