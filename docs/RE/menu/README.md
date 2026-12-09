# menu — Stock Menu Structure, Inventory, and Action Paths

| No. | Report | Status |
|---|---|---|
| 0001 | [Stock Menu Node Tree Structure](0001.%20stock-menu-node-tree-structure.md) | derived. Conclusion: injecting a 7th tab/item is impossible RAM-only |
| 0002 | [Stock Menu Measured Inventory](0002.%20stock-menu-inventory-device-verified.md) | observed (20 on-device screens) |
| 0003 | [App Launch and Action Items in the Menu](0003.%20app-launch-and-action-items.md) | derived. openView offsets and airplane toggle confirmed; ABT cmd numeric values unconfirmed |
| 0004 | [Menu Item Implementation Path Map](0004.%20menu-item-implementation-map.md) | Track A status + native-only classification |
| 0005 | [UI Object/View Framework](0005.%20ui-object-view-framework.md) | static RE (Ghidra). libObj=`ux::` toolkit + `ViewBase`/viewManagerIf, viewUnified2=UI core (top-level MENU=`ViewGlobalMenu`@0x1492d2), CAMERA_SCN=engine (not UI), zakoMenuUtil=menu builder. seam=route-b (entry blocking + overlay) verified |
| 0006 | [viewUnified2–8 family map](0006.%20viewunified-family-map.md) | The stock UI body is split across 7 shared libraries by feature domain: 2=root/rec/global-menu, 3=playback zoom/clip, 4=focus/Fn/shooting-settings, 5=playback view-mode/edit, 6=USB/version/waterproof, 7=WB/image-size/flash params, 8=setup tree/LCD/lens-comp/DB-repair. Defines what route-b suppresses per domain (100% coverage audit) |
| 0007 | [view-manager shooting-mode dispatch seam](<0007. view-manager-shooting-mode-dispatch-seam.md>) | **D3.** The seam that fires shooting bring-up = `viewManagerIf::openView` @0x394a1c → `Event(0x11012001)` → VMNG core (`sub_70C6B8`→`sub_70BF90`/`sub_70B338`) which fires `ABT_set_state` SET_A (`sub_7098E0`, engine/D2A) + activates the view → Obj* live-view. Shooting view = **`view/STLREC`** (ScalarView = Android-app container, not shooting). Seam bound to stock view graph → rung② re-emits its 2 downstream primitives (SET_A + Obj*) directly |

## Open Items
- The actual ABT_set_state argument sequence on entering tab 4 (on-device observation)
- The numeric cmd of `requestModelExecute` inside each action view*.so (only needed for direct engine calls; unnecessary if we "openView the stock view")
- Extracting the set of Fn grid items (see the input category [0003](../input/0003.%20exposure-dial-and-fn-menu.md))

Raw data such as the full menu node tree dump, constructor traces, and patch layout JSON are in `packages/data/re/menu/` (private).
