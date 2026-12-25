// When has a stock view that we handed the screen to closed again? Pure logic, no engine access, so
// test/host/handoff_watch_test.cpp can replay recorded funcMode traces.
#pragma once

// Stock views: playback 21, menu / DISP info 23, Enlarge Image 22, Specify Printing 2 (menu/0012 s3.8).
static inline bool funcModeIsStockView(int m) { return m == 21 || m == 23 || m == 22 || m == 2; }
// Shooting funcModes: 1, P/A/S/M 3..6, iAuto 7, SCN 8, 9..11, Panorama 12 (camera/0001), Movie P/A/S/M
// 14..17 (settings/0006).
static inline bool funcModeIsShooting(int m) { return m == 1 || (m >= 3 && m <= 12) || (m >= 14 && m <= 17); }

// Where a closed stock item leaves the user: our menu, or the shooting screen.
enum HandoffExit { EXIT_MENU = 0, EXIT_SHOOTING, EXIT_PICKER };

// Stock closes every screen to shooting on a half press (0x02, 0x03, 0x25, 0x2B) and on MOVIE (0x05). A
// full-screen picker (Drive Mode, White Balance, ...) also closes to shooting when a value is confirmed, and
// goes back to the menu only on MENU (0x11). key: the code of the last key pressed.
static inline bool handoffEndsInShooting(HandoffExit e, unsigned key) {
    if (e == EXIT_SHOOTING || key == 0x02 || key == 0x03 || key == 0x25 || key == 0x2b || key == 0x05) return true;
    return e == EXIT_PICKER && key != 0x11;
}

struct HandoffWatch {
    enum Result { WAIT, CLOSED, MISSED, NOTHING, TIMEOUT };
    int  pre, item;             // funcMode at the hand-off, funcMode the stock view ran in
    bool placed;                // a list (23) led on to the frame placing screen (24), see step()
    bool saw, back;             // the view came up; it looks closed now
    long start, backSince, missedSince;

    void begin(int mode, long now) {
        pre = mode; item = -1; placed = saw = back = false; start = now; backSince = missedSince = 0;
    }
    // The key hook saw the stock view before the worker did (a stalled worker must not miss the view).
    void viewSeen(int mode) {
        if (!funcModeIsStockView(mode) && mode != 24) return;
        if (!saw || funcModeIsShooting(item)) { saw = true; item = mode; }
    }
    // m: funcMode (-1 unknown). foreign: an Android view is in front. moved: the current view is not the
    // one from begin().
    Result step(int m, bool foreign, bool moved, long now, long timeoutMs) {
        // 24 is the magnified view, and also the screen that places the Flexible Spot. The Focus Area list
        // opens it when the user confirms, and stock ends in the shooting screen then (focus/0004 s13).
        bool view = funcModeIsStockView(m) || m == 24 || foreign;
        if (m == 24 && item == 23) placed = true;
        if (!saw && (moved || view || (m >= 0 && pre >= 0 && m != pre))) { saw = true; item = m; }
        // The first change can be the shooting mode itself instead of the view: a mode change that was
        // still landing, or a Shooting Mode screen that opened and closed while the worker was stalled
        // (menu/0012 s6). Take the view's own funcMode once it shows, and treat a settled shooting mode
        // as a closed view. If the view opens later after all, the funcMode gate steps back for it.
        if (saw && funcModeIsStockView(m) && funcModeIsShooting(item)) item = m;
        back = saw && !view && !moved && m >= 0 && m != item;
        bool missed = saw && !view && !moved && m == item && funcModeIsShooting(m);
        if (!back) backSince = 0; else if (!backSince) backSince = now;
        if (!missed) missedSince = 0; else if (!missedSince) missedSince = now;
        if (back && now - backSince >= 400) return CLOSED;          // debounce view-to-view transitions
        if (missed && now - missedSince >= 4000) return MISSED;
        if (!saw && now - start >= 4000) return NOTHING;            // the item opened no screen
        // Fail-safe, only with an unreadable funcMode: while a stock view is up the panel and the keys are
        // with the stock camera, which is the safe state, and a user may take long in a Date/Time screen.
        return m < 0 && now - start >= timeoutMs ? TIMEOUT : WAIT;
    }
};

// Whose is a key pressed while a stock view has the screen? The stock view closes on a key at once, but our
// worker takes the screen back later (the 400 ms debounce above, plus whatever its loop is busy with). A key
// in between used to reach the stock shooting screen: a second MENU opened the stock tile menu (input/0004
// s7). Read live in the key hook. true = the stock view was up and has closed, so the key is ours.
// view: the funcMode the stock view ran in, -1 = not seen yet. live: funcMode now, -1 = unknown.
// moved: the ViewManager current view is not the one from the hand-off. Every doubt leaves the key with
// stock, so an open stock view always gets the keys that close it.
static inline bool handoffKeyIsOurs(int view, int live, bool native, bool moved) {
    return (funcModeIsStockView(view) || view == 24) && funcModeIsShooting(live) && native && !moved;
}
