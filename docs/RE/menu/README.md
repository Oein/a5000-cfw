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
| 0008 | [STLREC view → live-view message edge](<0008. stlrec-view-to-liveview-message-edge.md>) | **D3, closes 0007 #1/#4.** Full edge: `sub_70BF90`→{`sub_7098E0`=SET_A}+{deferred Event→`EventManager::push` after gate `dword_F13D84`}→ObjStillRec `pvt_ActionSetInit`→`pvt_ExeEEStartCmd`→`IssueCommandAsync(ObjCamera, ObjMsg{0x3100,0x7500}+0x9503)` EE_START→dmpNative YC1Pin(ch51)/OSDPin(ch53)→0x59000E. **rung-② bypass = 3 primitives** (SET_A · EE_START · VDF pin-connect). `s_postEventFunc` registrant = ScalarBase ctor (confirms subsystems/0007) |
| 0009 | [cfw-view-utils-mr-fn-cvpdm-shift](<0009. cfw-view-utils-mr-fn-cvpdm-shift.md>) | CFW-UI common view helpers: cmnviewMRUtil (Memory-Recall r/w), cmnFnWrapper (Fn custom-key), CmnViewIroiroConDataMgr (CVPDM family), cmnShiftExposureCompensation (EV belt, sibling of cmnShiftIso), recUtil |
| 0010 | [cfwui-shift-rec-feature-helpers](<0010. cfwui-shift-rec-feature-helpers.md>) | CFW-UI exposure-belt shift helpers cmnShiftShutterSpeed/cmnShiftIris (complete the P/A/S/M belt set with cmnShiftIso/ExposureCompensation in 0009) + stillRecUtil/movieRecUtil (recording utils) + featureManager (capability gating) + ModelCautionConfig (caution/warning config) |
| 0011 | [full-menu-coverage-audit](<0011. full-menu-coverage-audit.md>) | **measured (emulator twin runs).** 101 stock items / 385 options vs our 140 rows: WORKS 20, STORED-ONLY 12, DISPLAY-ONLY 3, PLACEHOLDER 54, REFUSED 2, BROKEN 49, MISSING 6; vs stock SAME 15 / DIFFERENT 78 / n/c 8. Open-view ids lack "view/"; flash-comp/focus-area/WB/HDR write wrong values; ISO has no route; prioritised fix plan + acceptance test design |

## Open Items
- The actual ABT_set_state argument sequence on entering tab 4 (on-device observation)
- The numeric cmd of `requestModelExecute` inside each action view*.so (only needed for direct engine calls; unnecessary if we "openView the stock view")
- Extracting the set of Fn grid items (see the input category [0003](../input/0003.%20exposure-dial-and-fn-menu.md))

Raw data such as the full menu node tree dump, constructor traces, and patch layout JSON are in `packages/data/re/menu/` (private).
