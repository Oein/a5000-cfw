# docs/RE/settings

Reverse-engineering reports on settings apply paths. Status: 2 written, static analysis confirmed + partly proven on a real device.

| No. | Title | One-line summary |
|---|---|---|
| 0001 | [monitor-brightness-apply](<0001. monitor-brightness-apply.md>) | Monitor brightness is applied by a CVPDM group 120 write |
| 0002 | [cvpdm-group-table](<0002. cvpdm-group-table.md>) | CVPDM group read/write path and eventId table |
| 0003 | [cvpdm-apply-chain-and-two-channels](<0003. cvpdm-apply-chain-and-two-channels.md>) | **D3.** Two channels: CVPDM/MWF in-proc (Wrapper→group→Element→`requestModelExecute("@M00x")`+conditional `Bkup_Write`) vs SDCom `0x1003` (volatile, no persist). group→propId = `dword_6F7AC[]`→`factoryElement` switch→propId hardcoded per Element. SDCom covers param axis 256–388 (RAM-safe); menu-only items (peaking/zebra) need in-proc CVPDM (route-b/rung②) |
