// The functions of the stock Custom Key Settings (S52, menu/0012 s3.4) and who runs them. A screen of
// ours takes every function that would open a stock one; the rest act without a screen and stay with stock.
#pragma once
#include "uicore/keymap_shoot.h"

namespace uicore {

enum CustomKeyKind {
    CK_ITEM,        // the menu row `item`
    CK_STOCK,       // the camera's own key handling: AEL, AF/MF control, AF On, previews
    CK_MODE,        // our mode grid
    CK_STANDARD,    // centre button: aim Lock-on AF or place the focus frame
    CK_NONE
};
struct CustomKey { signed char c, center, arrow; unsigned char kind; const char *item; };  // value ids per key, -1 = not offered

inline const CustomKey &customKeyAt(int i) {
    static const CustomKey k[] = {
        { 0, 0, 0, CK_MODE, "shoot-mode" },         // first: the default of CameraState::customKey
        { -1, 20, -1, CK_STANDARD, 0 },
        { 2, 2, 2, CK_ITEM, "drive" }, { 3, 3, 3, CK_ITEM, "flash-mode" }, { 15, 12, 12, CK_ITEM, "flash-comp" },
        { 4, 4, 4, CK_ITEM, "focus-mode" }, { 5, 5, 5, CK_ITEM, "focus-area" }, { 1, 1, 1, CK_ITEM, "exposure-comp" },
        { 13, 10, 10, CK_ITEM, "iso" }, { 14, 11, 11, CK_ITEM, "metering" }, { 16, 13, 13, CK_ITEM, "white-balance" },
        { 17, 14, 14, CK_ITEM, "dro-hdr" }, { 18, 15, 15, CK_ITEM, "creative-style" },
        { 19, 16, 16, CK_ITEM, "picture-effect" }, { 8, 7, 7, CK_ITEM, "face-detect" },
        { 12, 9, 9, CK_ITEM, "soft-skin" }, { 9, 8, 8, CK_ITEM, "auto-framing" }, { 10, 50, 41, CK_ITEM, "steadyshot" },
        { 20, 17, 17, CK_ITEM, "image-size" }, { 21, 18, 18, CK_ITEM, "image-aspect" }, { 22, 19, 19, CK_ITEM, "quality" },
        { 53, 48, 37, CK_ITEM, "shooting-tips" },   // In-Camera Guide: opens the guide from the shooting screen
        { 23, 21, -1, CK_STOCK, 0 }, { 24, 22, 20, CK_STOCK, 0 }, { 25, 23, -1, CK_STOCK, 0 }, { 26, 24, 21, CK_STOCK, 0 },
        { 30, 28, -1, CK_STOCK, 0 }, { 31, 29, 24, CK_STOCK, 0 }, { 29, 27, 23, CK_ITEM, "lock-on-af" },
        { 33, 31, -1, CK_STOCK, 0 }, { 36, 33, -1, CK_STOCK, 0 }, { 37, 34, -1, CK_STOCK, 0 },
        { 40, 37, 28, CK_ITEM, "focus-magnifier" }, { 44, 51, 42, CK_ITEM, "zebra" }, { 45, 52, 43, CK_ITEM, "grid-line" },
        { 47, 53, 44, CK_ITEM, "peaking-level" }, { 48, 58, 45, CK_ITEM, "peaking-color" },
        { 49, 40, 31, CK_ITEM, "send-smartphone" }, { 51, 41, 32, CK_ITEM, "app-list" }, { 52, 42, 33, CK_ITEM, "app-list" },
        { 42, 47, 38, CK_ITEM, "monitor-brightness" }, { 56, 60, 50, CK_NONE, 0 },
    };
    const int n = sizeof k / sizeof k[0];
    return k[i >= 0 && i < n ? i : n - 1];
}

// Index of the function a key has by the value of its menu group; an unknown value does nothing.
inline int customKeyIndex(ShootKey key, int value) {
    for (int i = 0;; ++i) {
        const CustomKey &f = customKeyAt(i);
        if (f.kind == CK_NONE || (key == SK_C1 ? f.c : key == SK_CENTER ? f.center : f.arrow) == value) return i;
    }
}

} // namespace uicore
