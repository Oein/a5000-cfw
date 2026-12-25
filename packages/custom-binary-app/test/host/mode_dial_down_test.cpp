// Compile with the a5000-inproc include directory. No guest is needed.
#include "mode_dial_down.h"

#include <cstdio>

using D = ModeDialDown;

static int failures;

static void check(const char *test, bool passed) {
    std::printf("%s %s\n", passed ? "PASS" : "FAIL", test);
    failures += !passed;
}

int main() {
    {
        D d;
        check("companion first, then one primary opener",
              d.event(D::COMPANION, 2, true, true) == D::KEEP &&
              d.event(D::PRIMARY, 2, true, true) == D::OPEN);
        check("both lanes retain repeats and duplicate presses during handoff",
              d.event(D::COMPANION, 4, false, true) == D::KEEP &&
              d.event(D::PRIMARY, 4, false, true) == D::KEEP &&
              d.event(D::COMPANION, 2, false, true) == D::KEEP &&
              d.event(D::PRIMARY, 2, false, true) == D::KEEP);
        check("companion release leaves primary paired, then both release",
              d.event(D::COMPANION, 1, false, true) == D::KEEP &&
              d.event(D::PRIMARY, 4, false, true) == D::KEEP &&
              d.event(D::PRIMARY, 1, false, true) == D::KEEP);
        check("fresh native dial down gesture is free to move the selection",
              d.event(D::COMPANION, 2, false, true) == D::PASS &&
              d.event(D::PRIMARY, 2, false, true) == D::PASS &&
              d.event(D::COMPANION, 1, false, false) == D::PASS &&
              d.event(D::PRIMARY, 1, false, false) == D::PASS);
    }
    {
        D d;
        check("a delayed companion joins a held opener after ownership transfer",
              d.event(D::PRIMARY, 2, true, true) == D::OPEN &&
              d.event(D::COMPANION, 2, false, true) == D::KEEP);
        check("primary release leaves companion paired independently",
              d.event(D::PRIMARY, 1, false, true) == D::KEEP &&
              d.event(D::COMPANION, 4, false, true) == D::KEEP &&
              d.event(D::COMPANION, 1, false, true) == D::KEEP);
        check("a later shooting gesture opens again",
              d.event(D::PRIMARY, 2, true, true) == D::OPEN);
    }
    {
        D d;
        check("a pre-existing stock press keeps both sides of its route",
              d.event(D::PRIMARY, 2, false, true) == D::PASS &&
              d.event(D::PRIMARY, 2, true, false) == D::PASS &&
              d.event(D::PRIMARY, 4, true, false) == D::PASS &&
              d.event(D::PRIMARY, 1, true, false) == D::PASS);
        check("stray repeats and releases cannot start a new gesture",
              d.event(D::PRIMARY, 4, true, true) == D::PASS &&
              d.event(D::COMPANION, 1, true, true) == D::PASS);
        check("shutter, movie, C and navigation keys always retain their route",
              d.event(0x02, 2, true, true) == D::PASS &&
              d.event(0x03, 2, true, true) == D::PASS &&
              d.event(0x05, 2, true, true) == D::PASS &&
              d.event(0x10, 2, true, true) == D::PASS &&
              d.event(0x09, 2, true, true) == D::PASS);
    }
    {
        D d;
        check("held Left and paired C stay outside an active Down gesture",
              d.event(D::COMPANION, 2, true, true) == D::KEEP &&
              d.event(D::PRIMARY, 2, true, true) == D::OPEN &&
              d.event(0x0A, 2, false, true) == D::PASS &&
              d.event(0x0A, 4, false, false) == D::PASS &&
              d.event(0x10, 2, false, true) == D::PASS &&
              d.event(0x10, 1, false, false) == D::PASS &&
              d.event(0x0A, 1, false, false) == D::PASS &&
              d.event(D::COMPANION, 1, false, true) == D::KEEP &&
              d.event(D::PRIMARY, 1, false, true) == D::KEEP);
    }
    return failures != 0;
}
