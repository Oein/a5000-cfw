// MENU accepted while a native capture or shooting passthrough holds the
// panel is still ours if that hold ends before the input worker polls again.
#pragma once

#include "handoff_watch.h"

namespace a5kinproc {

static inline bool menuWakeAllowed(bool passthrough, bool native, int mode) {
    return passthrough && native && funcModeIsShooting(mode);
}

// Only the physical down edge starts a MENU action. Repeats and release
// follow the original owner's route, even after that action changes the view.
enum MenuEdge { MENU_NEW_PRESS, MENU_OWNED_EDGE, MENU_STOCK_EDGE };

static inline MenuEdge menuEdge(unsigned edge, bool wasConsumed) {
    if (edge == 2u) return MENU_NEW_PRESS;
    return wasConsumed ? MENU_OWNED_EDGE : MENU_STOCK_EDGE;
}

class MenuWake {
public:
    MenuWake() : generation_(1) {}

    // Zero denotes an ordinary ring entry.
    unsigned stamp() { return __sync_fetch_and_or(&generation_, 0u); }

    void invalidate() {
        if (__sync_add_and_fetch(&generation_, 1u) == 0)
            __sync_add_and_fetch(&generation_, 1u);
    }

    bool valid(unsigned recorded) { return recorded != 0 && recorded == stamp(); }

private:
    unsigned generation_;
};

static inline bool replayAfterStock(unsigned sequence, unsigned stockBefore, bool kept, bool wake) {
    return (int)(sequence - stockBefore) >= 0 || kept || wake;
}

} // namespace a5kinproc
