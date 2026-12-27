// c++ -std=c++11 -Wall -Wextra -o /tmp/hw test/host/handoff_watch_test.cpp && /tmp/hw
#include "../../platform/a5000-inproc/handoff_watch.h"
#include <cstdio>

static int failures = 0;

int main() {
    // A key pressed while a stock view has the screen: handoffKeyIsOurs(view, live, native).
    auto key = [&](const char *name, bool got, bool want) {
        printf("%s key: %s\n", got == want ? "PASS" : "FAIL", name); failures += got != want;
    };
    key("Drive Mode closed, second MENU (recorded 2026-12-25)", handoffKeyIsOurs(23, 8, true), true);
    key("playback closed", handoffKeyIsOurs(21, 3, true), true);
    key("Focus Magnifier closed", handoffKeyIsOurs(24, 3, true), true);
    key("the MENU that closes the view", handoffKeyIsOurs(23, 23, true), false);
    key("list went on to the frame placing screen", handoffKeyIsOurs(23, 24, true), false);
    key("view not seen yet", handoffKeyIsOurs(-1, 8, true), false);
    key("only the shooting mode changed", handoffKeyIsOurs(7, 8, true), false);
    key("funcMode unknown", handoffKeyIsOurs(23, -1, true), false);
    key("Android app in front", handoffKeyIsOurs(23, 8, false), false);
    return failures != 0;
}
