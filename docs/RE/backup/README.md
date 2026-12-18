# backup — Backup.bin / BKID Persistent Settings

The `/setting/Backup.bin` structure, the safe write set (Tier A/B/C), and the measured setting↔propId mapping. (The CVPDM group write path and the setting option tree belong to the settings category.)

| No. | Report | Status |
|---|---|---|
| 0001 | [Backup.bin structure and write-safety tiers](0001.%20backup-bin-structure-and-write-safety.md) | derived + observed |
| 0002 | [Measured setting ↔ propId mapping](0002.%20propid-mapping-measured.md) | observed (6 confirmed) |
| 0003 | [Zebra live apply path](0003.%20zebra-live-apply-path.md) | derived (not possible via SDCom) |
| 0004 | [Peaking live apply path and LCD registers](0004.%20peaking-live-apply-path-and-lcd-registers.md) | static, Low/Red matches the live baseline |

## Open items
- Tier B (PAL/language/region) propIds, Superior Auto propId
- Writing new values that need a valid value range
- Zebra PARAMID numbers, BKID symbol reconciliation

The original Backup.bin parse result, the 173 list, and the BKID symbol list (197) are in `packages/data/re/` (private).
