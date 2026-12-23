// c++ -std=c++11 -Wall -Wextra -o /tmp/mg test/host/msc_gate_test.cpp && /tmp/mg
// The resident USB storage gate rule and the StartGadget slot check (platform/a5000-inproc/msc_gate.h).
#include "../../platform/a5000-inproc/msc_gate.h"
#include <cstdio>
#include <vector>

using namespace a5kinproc::mscgate;
static int failures = 0;

static void expect(const char *name, bool got, bool want) {
    printf("%s %s\n", got == want ? "PASS" : "FAIL", name);
    if (got != want) ++failures;
}

int main() {
    // Guard ownership (first line of /proc/a5k_emunand).
    expect("UP owns", guardOwnsCard("state=UP sub=- away=0 back=0 why=-\n", true), true);
    expect("AWAY hold owns", guardOwnsCard("state=AWAY sub=hold away=1 back=0 why=x\n", true), true);
    expect("DETACHED released", guardOwnsCard("state=DETACHED sub=- away=0 why=format\n", true), false);
    expect("LATCHED released", guardOwnsCard("state=LATCHED sub=- away=0 why=overflow\n", true), false);
    expect("DETACHEDX is not DETACHED", guardOwnsCard("state=DETACHEDX sub=-\n", true), true);
    expect("garbage line fails closed", guardOwnsCard("\n", true), true);
    expect("empty line fails closed", guardOwnsCard("", true), true);
    expect("unreadable, module loaded", guardOwnsCard(0, true), true);
    expect("no guard", guardOwnsCard(0, false), false);

    // StartGadget slot: checked call site and mapping size.
    std::vector<unsigned char> lib(START_GOT + 0x100, 0);
    static const unsigned char call[] = {0xf7, 0xf7, 0x76, 0xee, 0x00, 0x28, 0x14, 0xbf};
    for (unsigned i = 0; i < sizeof call; ++i) lib[START_CALL + i] = call[i];
    const unsigned long base = (unsigned long)lib.data(), end = base + lib.size();
    StartSlot s;
    expect("slot found", findStartSlot(base, end, &s), true);
    expect("slot address", (unsigned long)s.slot == base + START_GOT, true);
    expect("native target", (unsigned long)s.native == base + START_NATIVE, true);
    expect("lazy value", (unsigned long)s.lazy == base + START_LAZY, true);
    expect("mapping too small", findStartSlot(base, base + START_GOT + 2, &s), false);
    expect("no mapping", findStartSlot(0, 0, &s), false);
    lib[START_CALL + 3] ^= 1;
    expect("other call site", findStartSlot(base, end, &s), false);

    printf("%s (failures=%d)\n", failures ? "FAILED" : "ALL PASSED", failures);
    return failures != 0;
}
