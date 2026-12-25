// c++ -std=c++11 -Wall -Wextra -o /tmp/hw test/host/handoff_watch_test.cpp && /tmp/hw
// Replays funcMode traces through HandoffWatch. Each step is {milliseconds since the hand-off, funcMode}.
#include "../../platform/a5000-inproc/handoff_watch.h"
#include <cstdio>
#include <vector>

struct Step { long t; int m; };
static int failures = 0;

static void expect(const char *name, int pre, const std::vector<Step> &trace, long until,
                   HandoffWatch::Result want, long from, long to) {
    HandoffWatch w; w.begin(pre, 1000);
    size_t i = 0; int m = pre; HandoffWatch::Result r = HandoffWatch::WAIT; long t = 0;
    for (; t <= until && r == HandoffWatch::WAIT; t += 100) {
        while (i < trace.size() && trace[i].t <= t) m = trace[i++].m;
        r = w.step(m, false, false, 1000 + t, 60000);
    }
    t -= 100;
    bool ok = r == want && (want == HandoffWatch::WAIT || (t >= from && t <= to));
    printf("%s %s: result %d at %ld ms\n", ok ? "PASS" : "FAIL", name, r, t);
    failures += !ok;
}

int main() {
    typedef HandoffWatch H;
    expect("mode screen, new mode", 3, {{300, 23}, {9000, 8}}, 20000, H::CLOSED, 9400, 9500);
    expect("mode screen, same mode", 3, {{300, 23}, {9000, 3}}, 20000, H::CLOSED, 9400, 9500);
    // recorded 2026-12-19: the earlier change 8 -> 7 landed first, then the view opened and closed
    expect("late mode change, then view", 8, {{300, 7}, {3000, 23}, {30000, 7}}, 400000, H::CLOSED, 30400, 30500);
    expect("view missed by a stalled worker", 8, {{500, 7}}, 400000, H::MISSED, 4500, 4600);
    expect("movie mode, view missed", 12, {{500, 14}}, 400000, H::MISSED, 4500, 4600);
    expect("view stays open", 3, {{300, 23}}, 600000, H::WAIT, 0, 0);
    expect("Focus Magnifier stays open", 3, {{300, 24}}, 600000, H::WAIT, 0, 0);
    expect("Focus Magnifier closed", 3, {{300, 24}, {8000, 3}}, 20000, H::CLOSED, 8400, 8500);
    expect("Focus Area list, Flexible Spot placed", 3, {{300, 23}, {20000, 24}, {40000, 3}}, 60000, H::CLOSED, 40400, 40500);
    expect("view to view, short gap", 3, {{300, 23}, {5000, 3}, {5200, 23}}, 60000, H::WAIT, 0, 0);
    expect("nothing opened", 3, {}, 20000, H::NOTHING, 4000, 4000);
    expect("funcMode unreadable", -1, {}, 90000, H::NOTHING, 4000, 4000);
    expect("funcMode lost with the view up", 3, {{300, 23}, {5000, -1}}, 90000, H::TIMEOUT, 60000, 60000);
    auto ends = [&](const char *name, HandoffExit e, unsigned key, bool want) {
        bool ok = handoffEndsInShooting(e, key) == want;
        printf("%s exit: %s\n", ok ? "PASS" : "FAIL", name); failures += !ok;
    };
    ends("picker confirmed", EXIT_PICKER, 0x06, true);
    ends("picker cancelled with MENU", EXIT_PICKER, 0x11, false);
    ends("Version closed", EXIT_MENU, 0x06, false);
    ends("half press in Version", EXIT_MENU, 0x02, true);
    ends("MOVIE in Version", EXIT_MENU, 0x05, true);
    ends("Focus Magnifier closed with MENU", EXIT_SHOOTING, 0x11, true);
    // A key pressed while a stock view has the screen: handoffKeyIsOurs(view, live, native, moved).
    auto key = [&](const char *name, bool got, bool want) {
        printf("%s key: %s\n", got == want ? "PASS" : "FAIL", name); failures += got != want;
    };
    key("Drive Mode closed, second MENU (recorded 2026-12-25)", handoffKeyIsOurs(23, 8, true, false), true);
    key("playback closed", handoffKeyIsOurs(21, 3, true, false), true);
    key("Focus Magnifier closed", handoffKeyIsOurs(24, 3, true, false), true);
    key("the MENU that closes the view", handoffKeyIsOurs(23, 23, true, false), false);
    key("list went on to the frame placing screen", handoffKeyIsOurs(23, 24, true, false), false);
    key("view not seen yet", handoffKeyIsOurs(-1, 8, true, false), false);
    key("only the shooting mode changed", handoffKeyIsOurs(7, 8, true, false), false);
    key("funcMode unknown", handoffKeyIsOurs(23, -1, true, false), false);
    key("Android app in front", handoffKeyIsOurs(23, 8, false, false), false);
    key("another stock view is current", handoffKeyIsOurs(23, 8, true, true), false);
    {   // the view opened and closed while the worker was stalled, but the key hook saw it
        HandoffWatch w; w.begin(8, 1000);
        w.viewSeen(8);
        key("a shooting mode is no view", w.saw, false);
        w.viewSeen(23);
        H::Result a = w.step(8, false, false, 3000, 60000), b = w.step(8, false, false, 3400, 60000);
        key("view seen by the key hook only: closed after the debounce", a == H::WAIT && b == H::CLOSED, true);
    }
    return failures != 0;
}
