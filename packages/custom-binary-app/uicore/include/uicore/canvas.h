// Software RGBA8888 canvas, 640x480 physical. Memory byte order R,G,B,A per pixel
// (what the a5000 Rigel UX_DEBUG_CLIENT buffers want; TRACKB_RUNTIME §1.5). Pure
// core code: no platform includes.
#pragma once
#include "uicore/types.h"

namespace uicore {

class Canvas {
public:
    Canvas();
    ~Canvas();

    int width()  const { return PANEL_W; }
    int height() const { return PANEL_H; }
    const u8 *pixels() const { return px_; }   // PANEL_W*PANEL_H*4, RGBA
    u8 *pixels() { return px_; }

    void clear(Color c);
    void setPixel(int x, int y, Color c);      // source-over blend when c.a < 255
    void fillRect(int x, int y, int w, int h, Color c);
    void rectOutline(int x, int y, int w, int h, Color c);
    // Move the overlap within the clipped region. The caller repaints exposed pixels.
    void scrollRect(Rect region, int dx, int dy);
    int  text(int x, int y, int scale, const char *s, Color c);
    int  textWidth(const char *s, int scale) const;

    // Logical (853-wide) helpers: X squeezed by 0.75 to physical.
    void lFillRect(int lx, int y, int lw, int h, Color c);
    int  lText(int lx, int y, int scale, const char *s, Color c);

    bool writePPM(const char *path) const;     // binary P6 (RGB, alpha dropped)
    bool writePAM(const char *path) const;     // binary P7 RGB_ALPHA (keeps alpha; for host compositing)

    // A 32-pixel block per bit keeps disjoint writes on a row separate at four bytes per row.
    // Primitives and direct pixel writers mark every block they may change.
    enum { DIRTY_BLOCK = 32, DIRTY_BLOCKS = (PANEL_W + DIRTY_BLOCK - 1) / DIRTY_BLOCK };
    typedef char DirtyRowFitsInWord[(DIRTY_BLOCKS < 32) ? 1 : -1];
    static u32 allDirtyBlocks() { return (u32(1) << DIRTY_BLOCKS) - 1; }
    void resetDirty();
    void markDirty(int x, int y, int w, int h) {
        if (w <= 0 || h <= 0 || x >= PANEL_W || y >= PANEL_H) return;
        // Subtraction is bounded since w and h are positive.
        const int x1 = x > PANEL_W - w ? PANEL_W : x + w;
        const int y1 = y > PANEL_H - h ? PANEL_H : y + h;
        if (x < 0) x = 0;
        if (y < 0) y = 0;
        if (x1 <= x || y1 <= y) return;
        presented_ = false;
        if (scroll_.w && x < scroll_.x + scroll_.w && x1 > scroll_.x &&
            y < scroll_.y + scroll_.h && y1 > scroll_.y) scroll_.w = 0;
        const u32 blocks = ((u32(1) << ((x1 - 1) / DIRTY_BLOCK + 1)) - 1) &
                           ~((u32(1) << (x / DIRTY_BLOCK)) - 1);
        for (int r = y; r < y1; r++) dirty_[r] |= blocks;
    }
    u32 rowDirtyBlocks(int y) const { return dirty_[y]; }
    // Returns the inclusive bounds of marked blocks, or false for a clean row.
    bool rowDirty(int y, int *x0, int *x1) const {
        const u32 blocks = rowDirtyBlocks(y);
        if (!blocks) return false;
        *x0 = __builtin_ctz(blocks) * DIRTY_BLOCK;
        const int end = (32 - __builtin_clz(blocks)) * DIRTY_BLOCK;
        *x1 = (end < PANEL_W ? end : PANEL_W) - 1;
        return true;
    }
    // A display with a complete software shadow can acknowledge it and reuse
    // its pixels after one subsequent scroll. The hint describes the destination.
    void markPresented() const { presented_ = true; scroll_.w = 0; }
    bool scrollHint(Rect &destination, int &dx, int &dy) const {
        if (!scroll_.w) return false;
        destination = scroll_;
        dx = scrollDx_;
        dy = scrollDy_;
        return true;
    }
private:
    u8 *px_;
    u32 dirty_[PANEL_H];
    mutable Rect scroll_;
    int scrollDx_, scrollDy_;
    mutable bool presented_;
};

} // namespace uicore
