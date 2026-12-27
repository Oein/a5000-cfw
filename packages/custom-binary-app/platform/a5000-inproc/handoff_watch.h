// What the stock funcMode says about the view on top. Pure logic, no engine access (test/host/handoff_watch_test.cpp).
#pragma once

// Stock views: playback 21, menu / DISP info 23, Enlarge Image 22, Specify Printing 2 (menu/0012 s3.8).
static inline bool funcModeIsStockView(int m) { return m == 21 || m == 23 || m == 22 || m == 2; }
// Shooting funcModes: 1, P/A/S/M 3..6, iAuto 7, SCN 8, 9..11, Panorama 12 (camera/0001), Movie P/A/S/M
// 14..17 (settings/0006).
static inline bool funcModeIsShooting(int m) { return m == 1 || (m >= 3 && m <= 12) || (m >= 14 && m <= 17); }

// Whose is a key pressed while a stock view has the screen? The stock view closes on a key at once, but our
// worker takes the screen back later (whatever its loop is busy with). A key
// in between used to reach the stock shooting screen: a second MENU opened the stock tile menu (input/0004
// s7). Read live in the key hook. true = the stock view was up and has closed, so the key is ours.
// view: the funcMode the stock view ran in, -1 = not seen yet. live: funcMode now, -1 = unknown.
// Every doubt leaves the key with
// stock, so an open stock view always gets the keys that close it.
static inline bool handoffKeyIsOurs(int view, int live, bool native) {
    return (funcModeIsStockView(view) || view == 24) && funcModeIsShooting(live) && native;
}
