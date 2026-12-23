// Native USB storage start gate: the libUsbControl.so StartGadget slot (firmware 1.10) and the
// guard-ownership rule (docs/RE/usb/0002 §48, usb/0005 §8). No engine access, so
// test/host/msc_gate_test.cpp can check it on the host.
//
// Two libraries install a gate in the same GOT slot, never both at once:
//  - a5kresync.so (resident for the whole guarded session, injected by the launcher's part 1):
//    refuses every storage start (mask bit 0) while the guard owns the card;
//  - a5kinproc.so (the UI): takes the slot over from the resident gate while it runs, so that
//    its confirmed one-time hand-off can admit one start, and puts the resident gate back
//    when it stops.
// Both gates call the native StartGadget directly. No gate ever calls the other.
#pragma once

#include <string.h>

namespace a5kinproc {
namespace mscgate {

typedef int (*StartGadget)(void *, int, int);

// libUsbControl.so, firmware 1.10: GOT slot of the StartGadget call at +0x11cca, its resolved
// target and the lazy PLT resolver value.
const unsigned long START_GOT = 0x1e6e8;
const unsigned long START_CALL = 0x11cca;
const unsigned long START_NATIVE = 0x129ed;
const unsigned long START_LAZY = 0x9278;

struct StartSlot {
    StartGadget volatile *slot;
    StartGadget native;   // the resolved native function (Thumb)
    StartGadget lazy;     // the slot value before the first call
};

// base/end: the libUsbControl.so mapping. False when the mapping is too small or the checked
// call site differs (another firmware build).
inline bool findStartSlot(unsigned long base, unsigned long end, StartSlot *out) {
    static const unsigned char checkedCall[] = {0xf7, 0xf7, 0x76, 0xee, 0x00, 0x28, 0x14, 0xbf};
    if (!base || end < base || end - base < START_GOT + sizeof(StartGadget) ||
        end - base < START_CALL + sizeof checkedCall ||
        memcmp((const void *)(base + START_CALL), checkedCall, sizeof checkedCall)) return false;
    out->slot = (StartGadget volatile *)(base + START_GOT);
    out->native = (StartGadget)(base + START_NATIVE);
    out->lazy = (StartGadget)(base + START_LAZY);
    return true;
}

// Does the guard own the card? `line` is the first line of /proc/a5k_emunand, 0 when the node
// could not be read; `moduleLoaded` says whether the guard is in /proc/modules.
// UP and AWAY: yes (AWAY re-acquires and flushes when the card returns). DETACHED and LATCHED
// are terminal: the guard never touches the card again, so a storage export cannot corrupt
// guarded state. A loaded guard with an unreadable or unknown state line counts as owning
// (fail closed). No guard: no.
inline bool guardOwnsCard(const char *line, bool moduleLoaded) {
    if (!line) return moduleLoaded;
    if (!strncmp(line, "state=DETACHED ", 15) || !strncmp(line, "state=LATCHED ", 14)) return false;
    return true;
}

}  // namespace mscgate
}  // namespace a5kinproc
