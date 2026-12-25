#pragma once

// Down carries two native event codes during one physical gesture. When Down
// opens the mode dial, keep both codes through release so the gesture cannot
// move the selection in the dial it just opened.
class ModeDialDown {
public:
    enum { PRIMARY = 0x08, COMPANION = 0x3D };
    enum Route { PASS, KEEP, OPEN };

    ModeDialDown() : held_(0) {}

    Route event(unsigned code, unsigned edge, bool armed, bool unpaired) {
        const unsigned lane = code == PRIMARY ? 1u : code == COMPANION ? 2u : 0u;
        if (!lane) return PASS;
        if (held_ & lane) {
            if (edge == 1u) held_ &= ~lane;
            return KEEP;
        }
        if (edge != 2u || !unpaired) return PASS;
        if (!armed && !(code == COMPANION && (held_ & 1u))) return PASS;
        held_ |= lane;
        return code == PRIMARY ? OPEN : KEEP;
    }

private:
    unsigned held_;
};
