// Zoom normally follows the active CFW screen. PLAY accepted on the shooting
// screen can be queued behind a slow capture or render, so share that pending
// switch with the input hook until the worker dispatches it.
#pragma once

class ZoomKeys {
public:
    enum Route { NATIVE, SHOOTING, OWNED, PROMISED };
    enum { PLAY_TIMEOUT_MS = 15000 };

    void publish(Route owner, bool playHandled) {
        unsigned before;
        unsigned after;
        do {
            before = __sync_fetch_and_or(&route_, 0);
            after = !playHandled && before == PROMISED && owner == SHOOTING ? PROMISED : owner;
        } while (!__sync_bool_compare_and_swap(&route_, before, after));
    }

    void cancelPlay() { __sync_bool_compare_and_swap(&route_, PROMISED, SHOOTING); }

    void play(long now) {
        const Route current = owner(now);
        if (current == PROMISED) {
            cancelPlay();
        } else if (current == SHOOTING) {
            issued_ = now;
            __sync_bool_compare_and_swap(&route_, SHOOTING, PROMISED);
        }
    }

    Route owner(long now) {
        const Route current = (Route)__sync_fetch_and_or(&route_, 0);
        if (current == PROMISED && (unsigned long)now - (unsigned long)issued_ >= PLAY_TIMEOUT_MS) {
            cancelPlay();
            return SHOOTING;
        }
        return current;
    }

private:
    unsigned route_;
    long issued_;
};
