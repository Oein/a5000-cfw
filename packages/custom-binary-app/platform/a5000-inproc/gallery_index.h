#pragma once

#include <algorithm>
#include <stdint.h>
#include <string.h>
#include <strings.h>

namespace a5kinproc {

template <class Entry>
int compareGalleryStems(const Entry &a, const Entry &b, size_t nameOffset) {
    if (a.stemLength != b.stemLength) return (int)a.stemLength - b.stemLength;
    return strncasecmp(a.path + nameOffset, b.path + nameOffset, a.stemLength);
}

template <class Entry>
struct GalleryStemOrder {
    const Entry *entries;
    size_t nameOffset;
    unsigned *comparisons;
    void (*beat)();

    bool operator()(uint16_t a, uint16_t b) const {
        if ((++*comparisons & 1023) == 0) beat();
        int stem = compareGalleryStems(entries[a], entries[b], nameOffset);
        return stem ? stem < 0 : entries[a].raw < entries[b].raw;
    }
};

// Each batch comes from one opendir. Keep the original slots until every
// directory has been scanned so hidden entries still count toward the cap.
template <class Entry>
void hidePairedRaw(Entry *entries, int count, size_t nameOffset, uint16_t *order, void (*beat)()) {
    int stills = 0, raws = 0;
    for (int i = 0; i < count; ++i) {
        if (entries[i].movie) continue;
        order[stills++] = i;
        raws += entries[i].raw;
    }
    if (!raws || raws == stills) return;

    unsigned comparisons = 0;
    GalleryStemOrder<Entry> compare = {entries, nameOffset, &comparisons, beat};
    std::sort(order, order + stills, compare);

    const Entry *jpeg = 0;
    for (int i = 0; i < stills; ++i) {
        Entry &e = entries[order[i]];
        if (!e.raw) jpeg = &e;
        else if (jpeg && compareGalleryStems(*jpeg, e, nameOffset) == 0) e.dead = true;
    }
}

template <class Entry>
long galleryDcfKey(const Entry &e) {
    return (e.movie ? 1000000000L : 0) + (long)e.folderNo * 100000 + e.fileNo;
}

template <class Entry>
struct GalleryDcfOrder {
    const Entry *entries;
    unsigned *comparisons;
    void (*beat)();

    bool operator()(uint16_t a, uint16_t b) const {
        if ((++*comparisons & 1023) == 0) beat();
        long ka = galleryDcfKey(entries[a]), kb = galleryDcfKey(entries[b]);
        return ka == kb ? a < b : ka < kb;
    }
};

template <class Entry, class Mtime>
void orderGallery(Entry *entries, int &count, uint16_t *order, Mtime mtime, void (*beat)()) {
    bool sorted = true;
    long previousKey = -1;
    int live = 0, stills = 0;
    for (int i = 0; i < count; ++i) {
        if ((i & 255) == 255) beat();
        if (entries[i].dead) continue;
        if (i != live) entries[live] = entries[i];
        order[live] = live;
        ++live;
        stills += !entries[i].movie;
        long key = galleryDcfKey(entries[i]);
        sorted &= previousKey <= key;
        previousKey = key;
    }
    count = live;

    if (!sorted) {
        unsigned comparisons = 0;
        GalleryDcfOrder<Entry> compare = {entries, &comparisons, beat};
        std::sort(order, order + count, compare);
    }

    // Keep the existing insertion into the DCF-ordered prefix. Still times
    // can be out of sequence and are read only as the search visits them.
    for (int i = stills; i < count; ++i) {
        uint16_t movie = order[i];
        long t = mtime(entries[movie]);
        int lo = 0, hi = i;
        while (lo < hi) {
            int mid = (lo + hi) / 2;
            if (mtime(entries[order[mid]]) <= t) lo = mid + 1;
            else hi = mid;
        }
        if (lo != i) {
            memmove(order + lo + 1, order + lo, (size_t)(i - lo) * sizeof(*order));
            order[lo] = movie;
        }
        beat();
    }

    // Apply each permutation cycle with a single Entry temporary. Mark fixed
    // slots in the same index buffer so no second catalog is needed.
    for (int i = 0; i < count; ++i) {
        if ((i & 255) == 255) beat();
        if (order[i] == i) continue;
        Entry saved = entries[i];
        int slot = i;
        while (order[slot] != i) {
            int source = order[slot];
            entries[slot] = entries[source];
            order[slot] = slot;
            slot = source;
        }
        entries[slot] = saved;
        order[slot] = slot;
    }
}

}  // namespace a5kinproc
