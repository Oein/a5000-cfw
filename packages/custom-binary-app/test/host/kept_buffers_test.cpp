// g++ -std=c++11 -O1 -Iplatform/a5000-inproc test/host/kept_buffers_test.cpp -o /tmp/kept && /tmp/kept
// The kept decode buffers (docs/RE/input/0004 s5.4): reuse, best fit, and malloc for everything else.
#include "kept_buffers.h"
#include <stdio.h>
static int failures = 0;
static void check(const char *name, bool ok) { printf("%s %s\n", ok ? "PASS" : "FAIL", name); failures += !ok; }

int main() {
    KeptBuffers k;
    k.add(1000000); k.add(300000); k.add(300000);
    void *a = k.get(280000), *b = k.get(250000), *c = k.get(290000);
    check("the smallest buffers that fit are used first", k.kept(a) && k.kept(b) && a != b);
    check("then the next larger one", k.kept(c) && c != a && c != b);
    void *d = k.get(280000);
    check("malloc when all are in use", d && !k.kept(d));
    k.put(d); k.put(b);
    check("a returned buffer is used again", k.get(270000) == b);
    k.put(a); k.put(b); k.put(c);
    void *t = k.get(50000);
    check("a small request does not hold a large buffer", t && !k.kept(t));
    k.put(t);
    void *e = k.get(2000000);
    check("a request above every buffer uses malloc", e && !k.kept(e));
    k.put(e); k.put(0);
    KeptBuffers none;
    void *f = none.get(100);
    check("works with no kept buffer", f != 0);
    none.put(f);
    return failures != 0;
}
