# backup — Backup.bin / BKID Persistent Settings

The `/setting/Backup.bin` structure, the safe write set (Tier A/B/C), and the measured setting↔propId mapping. (The CVPDM group write path and the setting option tree belong to the settings category.)

| No. | Report | Status |
|---|---|---|
| 0001 | [Backup.bin structure and write-safety tiers](0001.%20backup-bin-structure-and-write-safety.md) | derived + observed |
| 0002 | [Measured setting ↔ propId mapping](0002.%20propid-mapping-measured.md) | observed (6 confirmed) |
| 0003 | [Zebra live apply path](0003.%20zebra-live-apply-path.md) | derived (not possible via SDCom) |
| 0004 | [Peaking live apply path and LCD registers](0004.%20peaking-live-apply-path-and-lcd-registers.md) | static, Low/Red matches the live baseline |

## Open items
- ~~Tier B / Superior Auto propIds~~: resolved ([0002](0002.%20propid-mapping-measured.md)): NTSC/PAL `0x010704FD`, language `0x01070076`, area `0x00900001`, summer time `0x00900000`, date format `0x01070040`; Superior Auto has no own propId (`0x01070009` = 8, `0x01070A5E` = 8, dial `0x010708BF` = 0x12).
- Writing new values that need a valid value range
- ~~Zebra PARAMIDs / BKID symbol~~: resolved ([0003](0003.%20zebra-live-apply-path.md)): ZEBRA_ON 0x1030, ZEBRA_GRAY 0x1064, ZEBRA_OUT_DISP 0x1034; grey level from `BKID_RENDERER_ZEBRA_GREY_LEVEL` `0x00290063`. Remaining: run-time ConvertCid/ConvertCmdMid results, only needed for a hand-built OSAL message.

The original Backup.bin parse result, the 173 list, and the BKID symbol list (197) are in `packages/data/re/` (private).
