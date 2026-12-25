// Is the UI worker slow, or hung? Pure logic, no engine access (test/host/worker_watch_test.cpp).
//
// Our key hook takes a key only while the worker is alive: a hung worker must give the keys back to the
// stock camera. The age of the last beat alone cannot tell. While the camera saves a photo (guest load 79)
// the worker got 10 % of the CPU and the beats were up to 10.7 s apart; a MENU pressed then went to stock
// and opened the stock tile menu (input/0004 s8). So an old beat does not decide on its own: the first
// key after it is still ours and starts a grace period. A beat after that key proves the worker alive.
// Without one the worker is hung, and every key goes to stock from the end of the grace period on.
// A hung worker therefore costs the keys of one grace period, and can never lock the user out.
#pragma once

struct WorkerWatch {
    enum { STALE_MS = 4000, GRACE_MS = 4000 };
    volatile long beatMs;           // the last beat, 0 = none yet
    volatile long askedMs;          // the first key that found that beat old
    volatile long askedBeat;        // the beat it found: a newer beat voids the question by itself, so
                                    // beat() and a key on another thread cannot leave a half-reset state

    void beat(long now) { beatMs = now; }
    // Call it only for a key that is ours if the worker is alive: it can start the grace period.
    bool alive(long now) {
        const long b = beatMs;
        if (!b) return false;
        if (now - b < STALE_MS) return true;
        if (askedBeat != b) { askedMs = now; askedBeat = b; }
        return now - askedMs < GRACE_MS;
    }
};
