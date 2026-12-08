# menu — Stock Menu Structure, Inventory, and Action Paths

| No. | Report | Status |
|---|---|---|
| 0001 | [Stock Menu Node Tree Structure](0001.%20stock-menu-node-tree-structure.md) | derived. Conclusion: injecting a 7th tab/item is impossible RAM-only |
| 0002 | [Stock Menu Measured Inventory](0002.%20stock-menu-inventory-device-verified.md) | observed (20 on-device screens) |
| 0003 | [App Launch and Action Items in the Menu](0003.%20app-launch-and-action-items.md) | derived. openView offsets and airplane toggle confirmed; ABT cmd numeric values unconfirmed |
| 0004 | [Menu Item Implementation Path Map](0004.%20menu-item-implementation-map.md) | Track A status + native-only classification |
| 0005 | [UI Object/View Framework](0005.%20ui-object-view-framework.md) | static RE (Ghidra). libObj=`ux::` toolkit + `ViewBase`/viewManagerIf, viewUnified2=UI core (top-level MENU=`ViewGlobalMenu`@0x1492d2), CAMERA_SCN=engine (not UI), zakoMenuUtil=menu builder. seam=route-b (entry blocking + overlay) verified |

## Open Items
- The actual ABT_set_state argument sequence on entering tab 4 (on-device observation)
- The numeric cmd of `requestModelExecute` inside each action view*.so (only needed for direct engine calls; unnecessary if we "openView the stock view")
- Extracting the set of Fn grid items (see the input category [0003](../input/0003.%20exposure-dial-and-fn-menu.md))

Raw data such as the full menu node tree dump, constructor traces, and patch layout JSON are in `packages/data/re/menu/` (private).
