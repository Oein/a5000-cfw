#include "menu_wake.h"

#include <climits>
#include <cstdio>

using namespace a5kinproc;

static unsigned failures;

static void check(const char *name, bool pass) {
    std::printf("%s %s\n", pass ? "PASS" : "FAIL", name);
    failures += !pass;
}

int main() {
    MenuWake queue;
    check("native shooting passthrough admits a wake", menuWakeAllowed(true, true, 3));
    check("ordinary stock input does not claim MENU", !menuWakeAllowed(false, true, 3));
    check("an Android view keeps its MENU", !menuWakeAllowed(true, false, 3));
    check("unknown mode stays with stock", !menuWakeAllowed(true, true, -1));
    check("native playback keeps MENU", !menuWakeAllowed(true, true, 21));
    check("native picker keeps MENU", !menuWakeAllowed(true, true, 23));
    check("native focus magnifier keeps MENU", !menuWakeAllowed(true, true, 24));
    check("a held wake repeat follows the consumed press", menuEdge(4, true) == MENU_OWNED_EDGE);
    check("a held stock MENU repeat follows its press", menuEdge(4, false) == MENU_STOCK_EDGE);
    check("release remains matched after the owner changes", menuEdge(1, true) == MENU_OWNED_EDGE);
    check("unmatched release belongs to native", menuEdge(1, false) == MENU_STOCK_EDGE);

    const unsigned first = queue.stamp();
    const unsigned second = queue.stamp();
    check("same-poll capture release retains a consumed wake",
          replayAfterStock(40, 44, false, queue.valid(first)));
    check("two distinct down edges remain two accepted wake presses",
          menuEdge(2, false) == MENU_NEW_PRESS && menuEdge(2, true) == MENU_NEW_PRESS &&
          replayAfterStock(40, 44, false, queue.valid(first)) &&
          replayAfterStock(42, 44, false, queue.valid(second)));
    check("ordinary stock keys after a kept MENU stay out of dispatch",
          !replayAfterStock(41, 44, false, queue.valid(0)) &&
          !replayAfterStock(43, 44, false, queue.valid(0)));
    check("normal post-handoff CFW events are still delivered",
          replayAfterStock(44, 44, false, queue.valid(0)));
    check("the native picker return key remains kept",
          replayAfterStock(41, 44, true, queue.valid(0)));
    check("cursor wrap keeps the stock prefix distinct",
          !replayAfterStock(UINT_MAX - 1, 1, false, false) &&
          replayAfterStock(1, 1, false, false) &&
          replayAfterStock(UINT_MAX, 1, false, true));

    queue.invalidate();
    check("a new stock view invalidates queued wake presses",
          !replayAfterStock(40, 44, false, queue.valid(first)) &&
          !replayAfterStock(42, 44, false, queue.valid(second)));
    check("a new valid capture can accept fresh wake presses", queue.valid(queue.stamp()));
    return failures != 0;
}
