# docs/RE/settings

Reverse-engineering reports on settings apply paths. Status: 4 written, static analysis confirmed + partly proven on a real device.

| No. | Title | One-line summary |
|---|---|---|
| 0001 | [monitor-brightness-apply](<0001. monitor-brightness-apply.md>) | Monitor brightness is applied by a CVPDM group 120 write |
| 0002 | [cvpdm-group-table](<0002. cvpdm-group-table.md>) | CVPDM group read/write path and eventId table |
| 0004 | [setting-persistence-through-our-ui](<0004. setting-persistence-through-our-ui.md>) | **Measured (emulator).** A CVPDM group write runs the stock Element, which stores the setting exactly as the stock menu does (same RAM-image diff; survives a cold boot natively and via the emuNAND card). Per-group stored-property map (sweep), the static 173-ID list misses most of it. emuNAND reload leaves the engine stale until a stock mode selection; stale Element writes re-store other settings' old values. Fix: whitelist + read-only store check, quality enum, read-back polling, grid/aspect/size/brightness routes, menu reads live values |
| 0003 | [cvpdm-apply-chain-and-two-channels](<0003. cvpdm-apply-chain-and-two-channels.md>) | **D3.** Two channels: CVPDM/MWF in-proc (Wrapper→group→Element→`requestModelExecute("@M00x")`+conditional `Bkup_Write`) vs SDCom `0x1003` (volatile, no persist). group→propId = `dword_6F7AC[]`→`factoryElement` switch→propId hardcoded per Element. SDCom covers param axis 256–388 (RAM-safe); menu-only items (peaking/zebra) need in-proc CVPDM (route-b/rung②) |
