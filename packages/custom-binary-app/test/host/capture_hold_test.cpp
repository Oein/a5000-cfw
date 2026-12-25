// c++ -std=c++11 -Wall -Wextra -o /tmp/ch test/host/capture_hold_test.cpp && /tmp/ch
// When the capture hold starts for the flipped panel and when our menu ends it (platform/a5000-inproc/capture_hold.h).
#include "../../platform/a5000-inproc/capture_hold.h"
#include <cstdio>

static int failures = 0;
static void expect(const char *name, bool got, bool want) {
    printf("%s %s\n", got == want ? "PASS" : "FAIL", name);
    if (got != want) ++failures;
}

int main() {
    // Self-portrait timer: drive 6 AND timer kind 4.
    expect("flipped panel, 3 s timer", isSelfPortraitTimer(6, 4), true);
    expect("ordinary 2 s self-timer", isSelfPortraitTimer(6, 1), false);
    expect("10 s self-timer", isSelfPortraitTimer(5, 0), false);
    expect("continuous 10 s self-timer", isSelfPortraitTimer(7, 0), false);
    expect("single drive, no timer", isSelfPortraitTimer(0, 2), false);
    expect("speed priority drive, no timer", isSelfPortraitTimer(4, 2), false);
    expect("kind 4 left in Backup, other drive", isSelfPortraitTimer(0, 4), false);
    expect("timer kind unreadable", isSelfPortraitTimer(6, -1), false);
    expect("drive unreadable", isSelfPortraitTimer(-1, 4), false);

    // MENU during a hold.
    const unsigned MENU = 0x11, S2 = 0x03, DOWN = 0x08;
    expect("MENU opened our menu, own plane", menuEndsHold(true, MENU, true, true), true);
    expect("MENU opened our menu, shared buffer free", menuEndsHold(true, MENU, false, false), true);
    expect("shared buffer still with stock", menuEndsHold(true, MENU, false, true), false);
    expect("menu already open when the shutter was pressed", menuEndsHold(true, S2, true, false), false);
    expect("another key", menuEndsHold(true, DOWN, true, false), false);
    expect("MENU pressed, our menu not open yet", menuEndsHold(false, MENU, true, false), false);
    printf("%s (%d failures)\n", failures ? "FAILED" : "ALL PASS", failures);
    return failures != 0;
}
