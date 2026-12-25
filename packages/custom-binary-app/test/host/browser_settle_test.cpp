// g++ -std=c++11 -O1 -Iplatform/a5000-inproc test/host/browser_settle_test.cpp -o /tmp/browser_settle && /tmp/browser_settle
// When browserPrepare may trust "@M010 is ready" (docs/RE/playback/0003): answers every 100 ms, 0 = ready, -1 = none.
#include "browser_settle.h"
#include <stdio.h>

static int failures = 0;
static void check(const char *name, bool ok) { printf("%s %s\n", ok ? "PASS" : "FAIL", name); failures += !ok; }

// The time at which the answers are accepted, -1 = never. The last answer repeats up to 4 s.
static int acceptedAt(bool wasDown, const int *a, int n) {
    BrowserSettle s(wasDown);
    for (int i = 0; i * SETTLE_STEP_MS <= 4000; i++) if (s.step(a[i < n ? i : n - 1])) return i * SETTLE_STEP_MS;
    return -1;
}

int main() {
    const int cold[] = { -1, -1, -1, 0 };
    check("cold model: accepted when it comes up", acceptedAt(true, cold, 4) == 300);
    const int stale[] = { 0, 0, 0, 0, -1, -1, -1, 0 };          // still ready for the old state at 300 ms
    check("an answer for the old state is not accepted", acceptedAt(false, stale, 8) == 700);
    const int steady[] = { 0 };
    check("a model that never goes down is accepted after the hold time", acceptedAt(false, steady, 1) == SETTLE_HOLD_MS);
    const int empty[] = { 0, 1 };
    check("a model with nothing to show is never ready", acceptedAt(false, empty, 2) == -1);
    const int down[] = { 0, -1 };
    check("a model that stays down is never ready", acceptedAt(false, down, 2) == -1);
    return failures != 0;
}
