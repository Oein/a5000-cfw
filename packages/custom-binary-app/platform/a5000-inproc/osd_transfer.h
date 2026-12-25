#pragma once

#include "uicore/canvas.h"
#include <string.h>

namespace a5kinproc {
namespace osd {

using uicore::Canvas;
using uicore::u8;
using uicore::u16;
using uicore::u32;

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
static inline u32 pairedNibbles(const u8 *rgba) {
    // Join the R/G and B/A nibbles with a shift that operates on both pairs.
    u32 pixel;
    memcpy(&pixel, rgba, sizeof pixel);
    pixel &= 0xf0f0f0f0u;
    return pixel | (pixel >> 12);
}
#endif

static inline u16 packPixel(const u8 *rgba) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    const u32 pairs = pairedNibbles(rgba) & 0x00ff00ffu;
    return (u16)((pairs << 8) | (pairs >> 16));
#else
    return (u16)(((rgba[0] & 0xf0u) << 8) | ((rgba[1] & 0xf0u) << 4) |
                 (rgba[2] & 0xf0u) | (rgba[3] >> 4));
#endif
}

static inline void packSpan(u16 *packed, const u8 *src, int left, int end) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    int x = left;
    if ((x & 1) && x < end) { packed[x] = packPixel(src + x * 4); x++; }
    for (; x + 1 < end; x += 2) {
        const u32 pair = u32(packPixel(src + x * 4)) | (u32(packPixel(src + (x + 1) * 4)) << 16);
        memcpy(packed + x, &pair, sizeof pair);
    }
    if (x < end) packed[x] = packPixel(src + x * 4);
#else
    for (int x = left; x < end; x++) packed[x] = packPixel(src + x * 4);
#endif
}

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
static inline u32 packPairForCompare(const u8 *src) {
    const u32 a = pairedNibbles(src);
    const u32 b = pairedNibbles(src + 4);
    return ((a >> 16) & 0xffu) | ((a & 0xffu) << 8) |
           (b & 0x00ff0000u) | (b << 24);
}
#endif

// Compare the scanout pixels directly when a sweep reaches a row whose
// writes were not reported. An equal row needs no scratch conversion.
static inline bool matchesPackedSpan(const u16 *shadow, const u8 *src, int left, int end) {
    int x = left;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    for (; x + 3 < end; x += 4) {
        u32 old0, old1;
        memcpy(&old0, shadow + x, sizeof old0);
        memcpy(&old1, shadow + x + 2, sizeof old1);
        const u32 pair0 = packPairForCompare(src + x * 4);
        const u32 pair1 = packPairForCompare(src + (x + 2) * 4);
        if ((old0 ^ pair0) | (old1 ^ pair1)) return false;
    }
#endif
    for (; x < end; ++x) {
        if (shadow[x] != packPixel(src + x * 4)) return false;
    }
    return true;
}

static inline int copySpan(u16 *dst, u16 *shadow, const u16 *packed, int left, int end) {
    const size_t bytes = (end - left) * sizeof(u16);
    if (shadow) memcpy(shadow + left, packed + left, bytes);
    memcpy(dst + left, packed + left, bytes);
    return end - left;
}

// Skip clean internal blocks. Merge neighboring changed blocks into one write,
// trimming unchanged pixels at the beginning and end of each write.
static inline int copyChanges(u16 *dst, u16 *shadow, const u16 *packed, int left, int end) {
    if (end - left > 64 && memcmp(shadow + left, packed + left, (end - left) * sizeof(u16)) == 0)
        return 0;
    const int blockSize = Canvas::DIRTY_BLOCK;
    int written = 0;
    int start = left;
    for (int x = left; x < end; x += blockSize) {
        const int n = end - x < blockSize ? end - x : blockSize;
        // A moving image often changes the first two pixels. Test them inline.
        if (n >= 2) {
            u32 oldWord, newWord;
            memcpy(&oldWord, shadow + x, sizeof oldWord);
            memcpy(&newWord, packed + x, sizeof newWord);
            if (oldWord != newWord) continue;
        }
        if (memcmp(shadow + x, packed + x, n * sizeof(u16)) != 0) continue;
        if (start < x) {
            int last = x;
            while (shadow[start] == packed[start]) start++;
            while (shadow[last - 1] == packed[last - 1]) last--;
            written += copySpan(dst, shadow, packed, start, last);
        }
        start = x + n;
    }
    if (start < end) {
        while (shadow[start] == packed[start]) start++;
        while (shadow[end - 1] == packed[end - 1]) end--;
        written += copySpan(dst, shadow, packed, start, end);
    }
    return written;
}

static inline int convertChanges(u16 *dst, u16 *shadow, u16 *packed, const u8 *src, int left, int end) {
    packSpan(packed, src, left, end);
    return copyChanges(dst, shadow, packed, left, end);
}

// For a scroll, moved points to the old packed pixels that go at [moveLeft, moveEnd).
// Process this span before other writes in the row. The caller visits rows in the
// direction that preserves the old source rows until they are read.
static inline int updateRow(u16 *dst, u16 *shadow, u16 *packed, const u8 *src, u32 blocks,
                            const u16 *moved = 0, int moveLeft = 0, int moveEnd = 0) {
    int written = 0;
    if (moved) {
        memcpy(packed + moveLeft, moved, (moveEnd - moveLeft) * sizeof(u16));
        written += copyChanges(dst, shadow, packed, moveLeft, moveEnd);
    }
    while (blocks) {
        const int left = __builtin_ctz(blocks) * Canvas::DIRTY_BLOCK;
        // Set the bits before this run so the first zero identifies its end.
        const int endBlock = __builtin_ctz(~(blocks | (blocks - 1)));
        const int boundary = endBlock * Canvas::DIRTY_BLOCK;
        const int end = boundary < uicore::PANEL_W ? boundary : uicore::PANEL_W;
        blocks &= (~u32(0) << endBlock);
        if (!moved || end <= moveLeft || left >= moveEnd) {
            written += convertChanges(dst, shadow, packed, src, left, end);
        } else {
            if (left < moveLeft) written += convertChanges(dst, shadow, packed, src, left, moveLeft);
            if (end > moveEnd) written += convertChanges(dst, shadow, packed, src, moveEnd, end);
        }
    }
    return written;
}

} // namespace osd
} // namespace a5kinproc
