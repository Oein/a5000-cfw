// c++ -std=c++11 -Wall -Wextra -Iuicore/include -o /tmp/af test/host/af_frames_test.cpp && /tmp/af
// The rectangles measured on the stock screen (focus/0004 s13).
#include "../../platform/a5000-inproc/af_frames.h"
#include <cstdio>
using namespace uicore;
static int failures = 0;
static void expect(const char *name, AfInfo a, int count, int at, AfFrame want) {
    AfFrame f[AF_FRAMES_MAX]; int n = afFrames(a, f, AF_FRAMES_MAX);
    const AfFrame &g = f[at];
    bool ok = n == count && (n == 0 || (g.x == want.x && g.y == want.y && g.w == want.w && g.h == want.h && g.kind == want.kind));
    printf("%s %s: %d frames, %d,%d %dx%d kind %d\n", ok ? "PASS" : "FAIL", name, n, g.x, g.y, g.w, g.h, g.kind);
    failures += !ok;
}
// want: bit 0 = dot, bit 1 = waves
static void mark(const char *name, int state, bool manual, bool servo, bool noDot, bool phase, long now, int want) {
    AfInfo a = { state, 0, 1, 1, 1, 0, 0, true, manual, servo, noDot };
    AfFrame f[AF_FRAMES_MAX]; int got = 0;
    for (int i = 0, n = afMark(a, phase, now, f, AF_FRAMES_MAX); i < n; i++) got |= f[i].kind == AF_MARK_DOT ? 1 : 2;
    printf("%s %s: %d\n", got == want ? "PASS" : "FAIL", name, got);
    failures += got != want;
}
int main() {
    mark("idle", 0, false, false, false, true, 0, 0);
    mark("AF-S locked", 1, false, false, false, true, 0, 1);
    mark("AF-S searching", 3, false, false, false, true, 0, 0);
    mark("AF-C searching", 3, false, true, false, true, 0, 2);
    mark("AF-C locked", 4, false, true, false, true, 0, 3);
    mark("AF-C locked, dot off", 4, false, true, true, true, 0, 2);
    mark("failed, on", 2, false, false, true, true, 1300, 1);
    mark("failed, off", 2, false, false, true, true, 700, 0);
    mark("no AF phase", 1, false, false, false, false, 0, 0);
    mark("MF in focus", 1, true, false, false, false, 0, 1);
    mark("MF out of focus", 2, true, false, false, true, 0, 0);
    const AfFrame none = { 0, 0, 0, 0, 0 };
    expect("Wide idle", AfInfo{0, 0, 1, 1, 1, 3200, 2400, true, false, false, false}, 0, 0, none);
    expect("Wide nine", AfInfo{1, 0x739C0, 1, 1, 1, 3200, 2400, true, false, false, false}, 9, 4, AfFrame{270, 193, 100, 94, AF_FRAME_OK});
    expect("Wide right column", AfInfo{1, 0x42100, 1, 1, 1, 3200, 2400, true, false, false, false}, 3, 0, AfFrame{371, 98, 100, 94, AF_FRAME_OK});
    expect("Wide AF-C", AfInfo{4, 0, 1, 1, 1, 3200, 2400, true, false, false, false}, 0, 0, none);
    expect("Center idle", AfInfo{0, 0, 2, 1, 1, 3200, 2400, true, false, false, false}, 1, 0, AfFrame{270, 193, 98, 98, AF_FRAME_IDLE});
    expect("Center 3:2 locked", AfInfo{1, 0x1000, 2, 1, 1, 3200, 2400, false, false, false, false}, 1, 0, AfFrame{278, 200, 82, 82, AF_FRAME_OK});
    expect("Zone idle", AfInfo{0, 0, 11, 1, 1, 3200, 2400, true, false, false, false}, 1, 0, AfFrame{169, 98, 302, 284, AF_FRAME_ZONE});
    expect("Zone 3:2 idle", AfInfo{0, 0, 11, 1, 1, 3200, 2400, false, false, false, false}, 1, 0, AfFrame{193, 122, 254, 236, AF_FRAME_ZONE});
    expect("Zone locked", AfInfo{1, 0x1FFFFFF, 11, 1, 1, 3200, 2400, true, false, false, false}, 10, 5, AfFrame{270, 193, 100, 94, AF_FRAME_OK});
    expect("Flex S", AfInfo{0, 0, 4, 1, 0, 4100, 2200, true, false, false, false}, 1, 0, AfFrame{391, 198, 38, 44, AF_FRAME_IDLE});
    expect("Flex M failed", AfInfo{2, 0, 4, 1, 1, 4100, 2200, true, false, false, false}, 1, 0, AfFrame{376, 184, 68, 72, AF_FRAME_IDLE});
    expect("Flex L AF-C", AfInfo{4, 0, 4, 1, 2, 4100, 2200, true, false, false, false}, 1, 0, AfFrame{361, 171, 98, 98, AF_FRAME_OK});
    expect("Flex M 3:2", AfInfo{0, 0, 4, 1, 1, 3200, 2400, false, false, false, false}, 1, 0, AfFrame{292, 210, 56, 60, AF_FRAME_IDLE});
    expect("Flex M 3:2 moved", AfInfo{0, 0, 4, 1, 1, 3556, 2400, false, false, false, false}, 1, 0, AfFrame{322, 210, 56, 60, AF_FRAME_IDLE});
    return failures != 0;
}
