// g++ -std=c++11 -O1 -Iplatform/a5000-inproc test/host/card_read_test.cpp -o /tmp/card_read && /tmp/card_read
// The gallery's chunked card read (docs/RE/input/0004): one heartbeat call per chunk that arrived, none for a
// read that fails, and the same bytes as one large read.
#include "card_read.h"
#include <stdio.h>
#include <string.h>
#include <vector>

static int failures = 0, steps = 0;
static void check(const char *name, bool ok) { printf("%s %s\n", ok ? "PASS" : "FAIL", name); failures += !ok; }
static void step() { steps++; }

struct Source {
    const std::vector<unsigned char> *data;
    size_t most;                 // the largest part one call returns
    int *calls, failAt;          // the call that fails, -1 = none
    ssize_t operator()(unsigned char *b, size_t n, off_t at) const {
        if ((*calls)++ == failAt) return -1;
        if ((size_t)at >= data->size()) return 0;
        size_t left = data->size() - (size_t)at;
        if (n > left) n = left;
        if (n > most) n = most;
        memcpy(b, &(*data)[(size_t)at], n);
        return (ssize_t)n;
    }
};

int main() {
    std::vector<unsigned char> file(300000), out(200000);
    for (size_t i = 0; i < file.size(); i++) file[i] = (unsigned char)(i * 7 + (i >> 8));
    int calls = 0;
    Source s = { &file, (size_t)-1, &calls, -1 };
    check("reads all bytes at the offset", readChunks(s, &out[0], out.size(), 1000, step) && !memcmp(&out[0], &file[1000], out.size()));
    check("one step per chunk", steps == calls && steps == (int)((out.size() + CARD_CHUNK - 1) / CARD_CHUNK));

    calls = steps = 0; s.most = 5000; memset(&out[0], 0, out.size());
    check("short reads continue", readChunks(s, &out[0], out.size(), 1000, step) && !memcmp(&out[0], &file[1000], out.size()) && steps == calls);

    calls = steps = 0; s.most = (size_t)-1; s.failAt = 2;
    check("an error fails the read", !readChunks(s, &out[0], out.size(), 0, step));
    check("no step for the failed chunk", steps == 2);

    calls = steps = 0; s.failAt = -1;
    check("end of file fails the read", !readChunks(s, &out[0], out.size(), 200000, step));
    check("works without a step function", readChunks(s, &out[0], 10, 0, 0));
    return failures != 0;
}
