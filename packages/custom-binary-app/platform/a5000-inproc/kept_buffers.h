// The large buffers of a preview decode, allocated once and used again. With the camera's memory full, one new page
// can cost the kernel seconds of page reclaim while the stock camera has the CPU, for example just after a
// stock player closed. No heartbeat can be placed inside that (docs/RE/input/0004 s5.4). So the pages are taken
// when the UI starts, before it owns any key. The caller serializes checkout
// and return. test/host/kept_buffers_test.cpp.
#pragma once
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

class KeptBuffers {
public:
    enum { MAX = 6 };
    KeptBuffers() : n_(0) {}
    // Take and touch a buffer now. On a miss the caller can allocate separately.
    void add(size_t size) {
        if (n_ >= MAX) return;
        void *p = malloc(size);
        if (!p) return;
        memset(p, 0, size);
        b_[n_].p = p; b_[n_].size = size; b_[n_].used = false; n_++;
    }
    // The smallest free buffer that fits. A small request, such as a thumbnail, never holds a large buffer.
    void *get(size_t size) {
        int best = -1;
        for (int i = 0; i < n_; i++)
            if (!b_[i].used && b_[i].size >= size && size >= b_[i].size / 4 && (best < 0 || b_[i].size < b_[best].size)) best = i;
        if (best < 0) return 0;
        b_[best].used = true;
        return b_[best].p;
    }
    bool put(void *p) {
        for (int i = 0; i < n_; i++) if (b_[i].p == p) { b_[i].used = false; return true; }
        return false;
    }
    void clear() { while (n_ > 0) free(b_[--n_].p); }       // at teardown, with nothing in use
    bool kept(const void *p) const { for (int i = 0; i < n_; i++) if (b_[i].p == p) return true; return false; }
private:
    struct Buf { void *p; size_t size; bool used; } b_[MAX];
    int n_;
};
