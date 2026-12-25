#include "uicore/canvas.h"
#include "font_data.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "uicore/log.h"

namespace uicore {

Canvas::Canvas() : presented_(false) {
    px_ = (u8 *)malloc((size_t)PANEL_W * PANEL_H * 4);
    resetDirty();
    Color black = { 0, 0, 0, 255 };
    clear(black);
}
Canvas::~Canvas() { free(px_); }

void Canvas::resetDirty() {
    memset(dirty_, 0, sizeof dirty_);
    scroll_.w = 0;
}

void Canvas::scrollRect(Rect region, int dx, int dy) {
    if (region.w <= 0 || region.h <= 0 || (!dx && !dy)) return;
    const int right = region.x > PANEL_W - region.w ? PANEL_W : region.x + region.w;
    const int bottom = region.y > PANEL_H - region.h ? PANEL_H : region.y + region.h;
    const int left = region.x < 0 ? 0 : region.x;
    const int top = region.y < 0 ? 0 : region.y;
    if (right <= left || bottom <= top) return;
    const int w = right - left, h = bottom - top;
    if (dx <= -w || dx >= w || dy <= -h || dy >= h) return;
    Rect moved = { dx > 0 ? left + dx : left, dy > 0 ? top + dy : top,
                   w - (dx < 0 ? -dx : dx), h - (dy < 0 ? -dy : dy) };
    const bool canReuse = presented_;
    markDirty(moved.x, moved.y, moved.w, moved.h);
    if (canReuse) {
        scroll_ = moved;
        scrollDx_ = dx;
        scrollDy_ = dy;
    }
    const int end = dy > 0 ? -1 : moved.h;
    const int step = dy > 0 ? -1 : 1;
    int rows = 0;
    for (int row = dy > 0 ? moved.h - 1 : 0; row != end; row += step) {
        u8 *destination = px_ + ((moved.y + row) * PANEL_W + moved.x) * 4;
        u8 *source = destination - (dy * PANEL_W + dx) * 4;
        memmove(destination, source, moved.w * 4);
        if ((++rows & 63) == 0) beat();
    }
}

void Canvas::clear(Color c) {
    // Build one RGBA row, then use aligned bulk copies for the panel.
    const u8 bytes[] = { c.r, c.g, c.b, c.a };
    u32 pixel;
    memcpy(&pixel, bytes, sizeof pixel);
    u32 row[PANEL_W] __attribute__((aligned(8)));
    for (int x = 0; x < PANEL_W; x++) row[x] = pixel;
    for (int y = 0; y < PANEL_H; y++) {
        memcpy(px_ + y * sizeof row, row, sizeof row);
        if ((y & 63) == 63) beat();
    }
    markDirty(0, 0, PANEL_W, PANEL_H);
    beat();
}

void Canvas::setPixel(int x, int y, Color c) {
    if (x < 0 || x >= PANEL_W || y < 0 || y >= PANEL_H) return;
    markDirty(x, y, 1, 1);
    u8 *p = &px_[(y * PANEL_W + x) * 4];
    if (c.a == 255) { p[0] = c.r; p[1] = c.g; p[2] = c.b; p[3] = 255; return; }
    if (c.a == 0) return;
    int a = c.a, ia = 255 - a;
    p[0] = (u8)((c.r * a + p[0] * ia) / 255);
    p[1] = (u8)((c.g * a + p[1] * ia) / 255);
    p[2] = (u8)((c.b * a + p[2] * ia) / 255);
    p[3] = (u8)(a + p[3] * ia / 255);
}

void Canvas::fillRect(int x, int y, int w, int h, Color c) {
    // Same result as setPixel() per pixel (same clip, same dirty span, same blend), without the
    // per-pixel call + dirty update (input/0004).
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = x + w > PANEL_W ? PANEL_W : x + w, y1 = y + h > PANEL_H ? PANEL_H : y + h;
    if (x1 <= x0 || y1 <= y0) return;
    markDirty(x0, y0, x1 - x0, y1 - y0);
    if (c.a == 0) return;
    int a = c.a, ia = 255 - a;
    // A large translucent fill (the menu dims its two columns with one) looks the blend up: four divisions
    // per pixel made each of them over 1 s of CPU on the emulated a5000, and up to 7 s without a beat while
    // the camera saved a photo (input/0004 s8).
    u8 lut[4][256];
    const bool useLut = a != 255 && (x1 - x0) * (y1 - y0) >= 4096;
    if (useLut) for (int v = 0; v < 256; v++) {
        lut[0][v] = (u8)((c.r * a + v * ia) / 255);
        lut[1][v] = (u8)((c.g * a + v * ia) / 255);
        lut[2][v] = (u8)((c.b * a + v * ia) / 255);
        lut[3][v] = (u8)(a + v * ia / 255);
    }
    const u8 colorBytes[4] = { c.r, c.g, c.b, 255 };
    u32 opaque; memcpy(&opaque, colorBytes, 4);
    int sinceBeat = 0;
    for (int j = y0; j < y1; j++) {
        u8 *p = &px_[(j * PANEL_W + x0) * 4];
        if (a == 255) {
            u32 *row = (u32 *)p;
            for (int i = 0; i < x1 - x0; i++) row[i] = opaque;
        } else if (useLut) {
            for (int i = x0; i < x1; i++, p += 4) {
                p[0] = lut[0][p[0]]; p[1] = lut[1][p[1]]; p[2] = lut[2][p[2]]; p[3] = lut[3][p[3]];
            }
        } else {
            for (int i = x0; i < x1; i++, p += 4) {
                p[0] = (u8)((c.r * a + p[0] * ia) / 255);
                p[1] = (u8)((c.g * a + p[1] * ia) / 255);
                p[2] = (u8)((c.b * a + p[2] * ia) / 255);
                p[3] = (u8)(a + p[3] * ia / 255);
            }
        }
        sinceBeat += x1 - x0;
        if (sinceBeat >= 16384) { sinceBeat = 0; beat(); }
    }
}

void Canvas::rectOutline(int x, int y, int w, int h, Color c) {
    fillRect(x, y, w, 1, c);
    fillRect(x, y + h - 1, w, 1, c);
    fillRect(x, y, 1, h, c);
    fillRect(x + w - 1, y, 1, h, c);
}

static const Glyph5x7 *glyph(char ch) {
    if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
    for (int i = 0; i < kFont5x7Count; i++)
        if (kFont5x7[i].c == ch) return &kFont5x7[i];
    return 0;
}

// The built-in 5x7 fallback is authored in square (logical) pixels but, like every
// other uicore element, must be PRE-SQUEEZED on X by 0.75 so the panel's 640->853
// horizontal stretch un-squeezes it to correct proportions (same as the baked fonts,
// whose glyphs are rastered at xscale_q8=192). Without this the fallback text renders
// at full width and the panel stretch makes it oversized and run off-screen (the exact
// real-device symptom when the baked assets are absent). Height (Y) stays 1:1 -- the
// panel only stretches X. SQ() maps a logical-X span to physical, consistent with LX().
static inline int sqx(int logical) { return (logical * 3) / 4; }

int Canvas::textWidth(const char *s, int scale) const {
    int n = 0; for (const char *p = s; *p; p++) n++;
    return sqx(n * 6 * scale);
}

int Canvas::text(int x, int y, int scale, const char *s, Color c) {
    int ci = 0;
    for (; *s; s++, ci++) {
        const Glyph5x7 *g = glyph(*s);
        int base = ci * 6 * scale;                 // this cell's logical-X origin
        if (!g) continue;
        for (int r = 0; r < 7; r++) {
            u8 bits = g->rows[r];
            for (int k = 0; k < 5; k++)
                if (bits & (1 << (4 - k))) {
                    int px0 = x + sqx(base + k * scale);
                    int px1 = x + sqx(base + (k + 1) * scale);
                    int w = px1 - px0; if (w < 1) w = 1;   // keep thin columns visible
                    fillRect(px0, y + r * scale, w, scale, c);
                }
        }
    }
    return x + sqx(ci * 6 * scale);
}

void Canvas::lFillRect(int lx, int y, int lw, int h, Color c) {
    int x0 = LX(lx), x1 = LX(lx + lw);
    fillRect(x0, y, x1 - x0, h, c);
}

int Canvas::lText(int lx, int y, int scale, const char *s, Color c) {
    return text(LX(lx), y, scale, s, c);
}

bool Canvas::writePAM(const char *path) const {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    fprintf(f, "P7\nWIDTH %d\nHEIGHT %d\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", PANEL_W, PANEL_H);
    fwrite(px_, 1, (size_t)PANEL_W * PANEL_H * 4, f);
    fclose(f);
    return true;
}

bool Canvas::writePPM(const char *path) const {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    fprintf(f, "P6\n%d %d\n255\n", PANEL_W, PANEL_H);
    u8 row[PANEL_W * 3];
    bool ok = true;
    for (int y = 0; y < PANEL_H && ok; y++) {
        for (int x = 0; x < PANEL_W; x++) {
            const u8 *p = &px_[(y * PANEL_W + x) * 4];
            row[x * 3 + 0] = p[0]; row[x * 3 + 1] = p[1]; row[x * 3 + 2] = p[2];
        }
        ok = fwrite(row, 1, sizeof row, f) == sizeof row;
    }
    return fclose(f) == 0 && ok;
}

} // namespace uicore
