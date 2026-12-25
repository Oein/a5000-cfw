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
    bool add(size_t size) {
        if (n_ >= MAX) return false;
        void *p = malloc(size);
        if (!p) return false;
        memset(p, 0, size);
        b_[n_].p = p; b_[n_].size = size; b_[n_].used = false; n_++;
        return true;
    }
    // The smallest free buffer that fits. A small request, such as a thumbnail, never holds a large buffer.
    void *get(size_t size) {
        int best = -1;
        for (int i = 0; i < n_; i++)
            if (!b_[i].used && !loanEnd(i) && b_[i].size >= size && size >= b_[i].size / 4 && (best < 0 || b_[i].size < b_[best].size)) best = i;
        if (best < 0) return 0;
        b_[best].used = true;
        return b_[best].p;
    }
    // Decode-only allocations can share the retained buffers. A caller
    // keeps the result in separate memory before returning these loans.
    void *scratch(size_t size) {
        int best = -1;
        size_t offset = 0;
        for (int i = 0; i < n_; ++i) {
            if (b_[i].used) continue;
            const size_t start = (loanEnd(i) + 15u) & ~size_t(15);
            if (start <= b_[i].size && size <= b_[i].size - start &&
                (best < 0 || b_[i].size < b_[best].size)) {
                best = i;
                offset = start;
            }
        }
        if (best >= 0) {
            for (int i = 0; i < MAX_LOANS; ++i) {
                Loan &loan = loans_[i];
                if (loan.p) continue;
                loan.p = static_cast<char *>(b_[best].p) + offset;
                loan.slot = best;
                loan.end = offset + size;
                return loan.p;
            }
        }
        return 0;
    }
    bool put(void *p) {
        if (!p) return false;
        for (int i = 0; i < MAX_LOANS; ++i) {
            if (loans_[i].p == p) { loans_[i].p = 0; return true; }
        }
        for (int i = 0; i < n_; i++) if (b_[i].p == p) { b_[i].used = false; return true; }
        return false;
    }
    void clear() { while (n_ > 0) free(b_[--n_].p); }       // at teardown, with nothing in use
    bool kept(const void *p) const { for (int i = 0; i < n_; i++) if (b_[i].p == p) return true; return false; }
private:
    enum { MAX_LOANS = 12 };
    struct Buf { void *p; size_t size; bool used; } b_[MAX];
    struct Loan {
        Loan() : p(0), slot(0), end(0) {}
        void *p;
        int slot;
        size_t end;
    } loans_[MAX_LOANS];
    size_t loanEnd(int slot) const {
        size_t end = 0;
        for (int i = 0; i < MAX_LOANS; ++i) {
            const Loan &loan = loans_[i];
            if (loan.p && loan.slot == slot && loan.end > end) end = loan.end;
        }
        return end;
    }
    int n_;
};
