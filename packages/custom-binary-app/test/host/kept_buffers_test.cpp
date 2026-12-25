// g++ -std=c++11 -O1 -Iplatform/a5000-inproc test/host/kept_buffers_test.cpp -o /tmp/kept && /tmp/kept
// The kept decode buffers (docs/RE/input/0004 s5.4): reuse, best fit, and clean misses.
#include "kept_buffers.h"
#include <stdint.h>
#include <stdio.h>
static int failures = 0;
static void check(const char *name, bool ok) { printf("%s %s\n", ok ? "PASS" : "FAIL", name); failures += !ok; }

int main() {
    KeptBuffers k;
    k.add(1000000); k.add(300000); k.add(300000);
    void *a = k.get(280000), *b = k.get(250000), *c = k.get(290000);
    check("the smallest buffers that fit are used first", k.kept(a) && k.kept(b) && a != b);
    check("then the next larger one", k.kept(c) && c != a && c != b);
    check("cannot borrow a reserved buffer when all are in use", !k.get(280000));
    check("recognizes its own buffer on return", k.put(b));
    check("a returned buffer is used again", k.get(270000) == b);
    k.put(a); k.put(b); k.put(c);
    check("a small request does not hold a large buffer", !k.get(50000));
    check("an oversized request cannot use a reserved buffer", !k.get(2000000));
    int unrelated = 0;
    check("the caller owns unrecognized pointers", !k.put(&unrelated) && !k.put(0));
    k.clear();
    KeptBuffers none;
    check("falls back cleanly with no kept buffer", !none.get(100));

    KeptBuffers loans;
    check("taking a reserve reports success", loans.add(1024) && loans.add(512));
    void *full = loans.get(900);
    void *first = loans.scratch(64), *second = loans.scratch(80);
    const uintptr_t a0 = reinterpret_cast<uintptr_t>(first), a1 = reinterpret_cast<uintptr_t>(second);
    check("small scratch requests share disjoint portions of an idle reserve",
          full && first && second && (a0 + 64 <= a1 || a1 + 80 <= a0));
    check("full-buffer checkout cannot overlap live scratch", !loans.get(500));
    check("a scratch miss leaves allocation to the caller", !loans.scratch(2048));
    check("returning one scratch loan keeps the other live", loans.put(first) && !loans.get(500));
    check("the reserve can be checked out again after its last scratch loan returns",
          loans.put(second) && loans.get(500) == first);
    loans.put(first);
    loans.put(full);
    loans.clear();
    return failures != 0;
}
