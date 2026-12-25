// Whole-buffer read in chunks, with a call after each chunk that really arrived. The gallery reads previews
// of up to 2 MB on the UI worker, and one pread() of that size next to a busy stock camera can take longer than
// the heartbeat allows (docs/RE/input/0004). A read that never returns makes no call, so the keys still go
// back to the stock camera then. No engine access: test/host/card_read_test.cpp.
#pragma once
#include <sys/types.h>
#include <unistd.h>

enum { CARD_CHUNK = 8 * 1024 };                // two pages of a new buffer, see input/0004 s5.4

template <class ReadFn>
static bool readChunks(ReadFn rd, unsigned char *buf, size_t len, off_t at, void (*step)()) {
    for (size_t done = 0; done < len;) {
        size_t want = len - done < (size_t)CARD_CHUNK ? len - done : (size_t)CARD_CHUNK;
        ssize_t got = rd(buf + done, want, at + (off_t)done);
        if (got <= 0) return false;                         // error or end of file
        done += (size_t)got;
        if (step) step();
    }
    return true;
}

struct FdReader {
    int fd;
    ssize_t operator()(unsigned char *b, size_t n, off_t at) const { return pread(fd, b, n, at); }
};
static inline bool readCard(int fd, unsigned char *buf, size_t len, off_t at, void (*step)()) {
    FdReader r = { fd };
    return readChunks(r, buf, len, at, step);
}
