// The AF frames of the stock shooting view (viewUnified2 ACT_IconAfWindow_C, 0x264A54), as rectangles on
// the 640x480 panel, and the focus mark at the bottom left (ACT_IconAFlock, 0x25E678). Pure geometry, host-tested by test/host/af_frames_test.cpp; rules in focus/0004 s13.
#pragma once
#include "uicore/camera_state.h"

struct AfInfo {
    int state;          // 0 idle, 1 locked, 2 failed or lost, 3 searching, 4 locked in AF-C
    int mask;           // focused cells of a 5x5 grid, bit i = cell i, row by row
    int area;           // 1 Wide, 2 Center, 4 and 6 Flexible Spot, 11 Zone
    int zone;           // 1..9
    int flexSize;       // 0 S, 1 M, 2 L
    int flexX, flexY;   // stored centre, 0..6400 and 0..4800 of the picture
    bool wide;          // 16:9 picture, otherwise 3:2
    bool manual;        // MF
    bool servo;         // AF-C
    bool noDot;         // Backup 0x01070B6E = 1: no mark for a locked focus
};

// The focus mark: the dot, the waves around it, or both. phase = the stock view shows AF results (1..4).
static inline int afMark(const AfInfo &a, bool phase, long now, uicore::AfFrame *out, int max) {
    bool dot = false, waves = false;
    if (a.manual) dot = a.state == 1 && !a.noDot;
    else if (phase) {
        dot = ((a.state == 1 || a.state == 4) && !a.noDot) || (a.state == 2 && now / 625 % 2 == 0);
        waves = a.state == 4 || (a.state == 3 && a.servo);
    }
    const uicore::AfFrame d = { 0, 0, 0, 0, uicore::AF_MARK_DOT }, w = { 0, 0, 0, 0, uicore::AF_MARK_WAVES };
    int n = 0;
    if (dot && n < max) out[n++] = d;
    if (waves && n < max) out[n++] = w;
    return n;
}

static inline int afFrames(const AfInfo &a, uicore::AfFrame *out, int max) {
    static const int kCell[2][6] = { { 108, 85, 43, 79, 84, 78 }, { 68, 101, 3, 95, 100, 94 } };   // x0 dx y0 dy w h
    static const int kZoneSize[2][2] = { { 254, 236 }, { 302, 284 } };
    static const unsigned char kZoneAt[9][2] = { {1,1}, {1,0}, {2,1}, {0,1}, {1,2}, {2,2}, {0,2}, {0,0}, {2,0} };
    static const int kZoneMask[9] = { 0x739C0, 0x39CE, 0xE7380, 0x39CE0, 0xE73800, 0x1CE7000, 0x739C00, 0x1CE7, 0x739C };
    static const int kFlex[2][3][2] = { { {32,38}, {56,60}, {82,82} }, { {38,44}, {68,72}, {98,98} } };
    const int *g = kCell[a.wide];
    const bool locked = a.state == 1 || a.state == 4;
    int n = 0, cells = 0;
    if (a.area == 1 && a.state == 1) cells = a.mask;
    if (a.area == 11 && a.zone >= 1 && a.zone <= 9) {
        const unsigned char *at = kZoneAt[a.zone - 1];
        const uicore::AfFrame f = { g[0] + g[1] * at[0], g[2] + g[3] * at[1], kZoneSize[a.wide][0], kZoneSize[a.wide][1], uicore::AF_FRAME_ZONE };
        if (n < max) out[n++] = f;
        if (a.state == 1) cells = a.mask & kZoneMask[a.zone - 1];
    }
    if (a.area == 2) {
        const uicore::AfFrame f = { a.wide ? 270 : 278, a.wide ? 193 : 200, a.wide ? 98 : 82, a.wide ? 98 : 82,
                                    locked ? uicore::AF_FRAME_OK : uicore::AF_FRAME_IDLE };
        if (n < max) out[n++] = f;
    }
    if ((a.area == 4 || a.area == 6) && a.flexSize >= 0 && a.flexSize <= 2) {
        const int w = kFlex[a.wide][a.flexSize][0], h = kFlex[a.wide][a.flexSize][1];
        const int cx = a.wide ? (a.flexX + 5) / 10 : (a.flexX * 540 + 50 * 6400 + 3200) / 6400, cy = (a.flexY + 5) / 10;
        const uicore::AfFrame f = { cx - w / 2, cy - h / 2, w, h, locked ? uicore::AF_FRAME_OK : uicore::AF_FRAME_IDLE };
        if (n < max) out[n++] = f;
    }
    for (int i = 0; i < 25; i++) {
        const uicore::AfFrame f = { g[0] + g[1] * (i % 5), g[2] + g[3] * (i / 5), g[4], g[5], uicore::AF_FRAME_OK };
        if ((cells >> i & 1) && n < max) out[n++] = f;
    }
    return n;
}
