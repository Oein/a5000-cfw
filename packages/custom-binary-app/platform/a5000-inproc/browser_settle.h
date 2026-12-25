// Is the stock browser model (@M010) ready after setInitForPlay? Pure logic for browserPrepare (resync.cpp),
// tested by test/host/browser_settle_test.cpp. docs/RE/playback/0003, "The first OK on an AVCHD clip".
#pragma once

// After setInitForPlay the model can still answer "ready" for its previous state before it goes down and comes
// up again. Such an early answer counts only if it holds for SETTLE_HOLD_MS. A "ready" that follows a "down"
// belongs to the new state and counts at once.
enum { SETTLE_HOLD_MS = 1000, SETTLE_STEP_MS = 100 };

struct BrowserSettle {
    bool sawDown;
    int  readyMs;                       // how long the answer has been "ready"
    explicit BrowserSettle(bool wasDown) : sawDown(wasDown), readyMs(-SETTLE_STEP_MS) {}
    // answer: 0 = ready, else not. Called every SETTLE_STEP_MS.
    bool step(int answer) {
        if (answer != 0) { sawDown = true; readyMs = -SETTLE_STEP_MS; return false; }
        readyMs += SETTLE_STEP_MS;
        return sawDown || readyMs >= SETTLE_HOLD_MS;
    }
};
