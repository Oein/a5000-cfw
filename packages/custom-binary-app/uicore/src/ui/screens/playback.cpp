// M3 core: playback / gallery. Track A Gallery parity (app/camera-ui Gallery.java), restyled for the native
// 640x480 panel (X squeezed 0.75 from the 853x480 logical space):
//   - Thumbnail GRID (default): 4 columns x 3 rows = 12 per page, 3:2 cells, centre-cropped, orange selection
//     frame, page-wise paging (like Track A moveGrid), newest photo first, "n / total" + DCF name on top.
//   - SINGLE view: fit to the logical 853x480 (aspect kept in logical space), prev/next (wraps), OK = info
//     overlay (file / date / size / folder), UP or ZOOM_W = back to the grid, DELETE = confirm modal.
//   - Empty state: black screen + "사진이 없습니다" (golden test/golden/gallery__empty.png).
//   - Input = abstract actions only: NAV_* / DIAL_MAIN_* move, CONFIRM opens / info, BACK or PLAYBACK or MENU
//     leave (single -> grid -> exit), ZOOM_T opens the single view from the grid, DELETE.
// Media comes through the Platform Media interface (list + scaled load -> RGBA); no decoding/file code here.
//   - Movie and panorama OK, and DELETE without write access, open stock screens. The gallery stays open below
//     them, loads nothing meanwhile, and shows the same file again when they close (docs/RE/playback/0003).
// Asynchronous providers share a single decoded still between fit, zoom and pan.
// No platform headers: only uicore canvas/gfx/platform interfaces.
#include "uicore/screen.h"
#include "uicore/app.h"
#include "uicore/canvas.h"
#include "uicore/gfx.h"
#include "uicore/platform.h"
#include "uicore/log.h"
#include "menu_actions.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <strings.h>

namespace uicore {
namespace {

const Color kBlack  = { 0, 0, 0, 255 };
const Color kFrame  = { 0xff, 0xb0, 0x00, 255 };        // selection frame (Track A 0xffffb000)
const Color kWhite  = { 255, 255, 255, 255 };
const Color kHint   = { 0xbf, 0xc2, 0xc6, 255 };        // Track A hint 0xffbfc2c6
const Color kDim    = { 0xb9, 0xbc, 0xc0, 255 };
const Color kCard   = { 0x20, 0x22, 0x26, 255 };
const Color kCardLn = { 0x44, 0x47, 0x4c, 255 };
const Color kBtn    = { 0x3a, 0x3d, 0x42, 255 };
const int kBarOpacity = 120;

enum {
    COLS = 4, ROWS = 3, PER_PAGE = COLS * ROWS,
    TOP_H = 34, FOOT_Y = PANEL_H - 32, CELL_W = PANEL_W / COLS, CELL_H = 136, GRID_Y = TOP_H,
    CACHE = PER_PAGE, THUMB_W = 192, THUMB_H = 144,
    CACHE_BYTES = 600 * 1024,  // eight 160x120 RGBA thumbnails or more smaller ones
    // Allow one above-normal result while retaining the usual eight
    // thumbnails within CACHE_BYTES after it is admitted.
    THUMB_LOADING_BYTES = CACHE_BYTES + (THUMB_W * THUMB_H - 160 * 120) * 4,
    LOADS_PER_FRAME = 3, FLASH_MS = 1800
};

// The panel plane holds 4 bits per colour. Spread the rounding error over a 4x4 pattern, so that smooth
// areas of a photo do not show steps. The result is one of the 16 values that the plane can show.
struct Dither {
    u8 values[2][16][256];
    Dither() {
        static const u8 bayer[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };
        for (int i = 0; i < 16; ++i) {
            for (int v = 0; v < 256; ++v) {
                const int quantized = (v * 15 + bayer[i] * 16 + 8) / 255 * 17;
                values[0][i][v] = (u8)quantized;
                values[1][i][v] = (u8)(quantized * (255 - kBarOpacity) / 255);
            }
        }
    }
};
const Dither dither;

// The weighted sum retains eight extra fractional bits. On the first axis,
// two 8-bit colour values fit in separate 16-bit lanes without carry.
inline u32 weightedSum(u32 left, u32 right, unsigned weight) {
    return (left << 8) + (right - left) * weight;
}

inline u32 rgbaOrder(u32 pixel) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    return __builtin_bswap32(pixel);
#else
    return pixel;
#endif
}

struct Raster {
    Rect area;
    long x, y, stepX, stepY; // source pixel coordinates in 16.16 fixed point
};

Raster raster(Rect rect, int sx, int sy, int sw, int sh) {
    return Raster{rect, (long)sx << 16, (long)sy << 16,
                  rect.w > 0 ? ((long)sw << 16) / rect.w : 0,
                  rect.h > 0 ? ((long)sh << 16) / rect.h : 0};
}

long snapOrigin(long requested, long center, long step, long limit) {
    if (!step) return requested;
    // The dither pattern repeats every four panel pixels. Anchor the sampling
    // grid at the centre and allow exact clamping for the edges of the photo.
    const long period = 4 * step;
    const long offset = requested - center;
    const long snapped = center + (offset + (offset < 0 ? -period / 2 : period / 2)) / period * period;
    if (requested == 0 || snapped < 0) return 0;
    if (requested == limit || snapped > limit) return limit;
    return snapped;
}

bool matchingRaster(const Raster &a, const Raster &b) {
    return a.area.x == b.area.x && a.area.y == b.area.y &&
           a.area.w == b.area.w && a.area.h == b.area.h &&
           a.stepX == b.stepX && a.stepY == b.stepY;
}

Rect intersect(Rect a, Rect b) {
    const int x = a.x > b.x ? a.x : b.x, y = a.y > b.y ? a.y : b.y;
    const int x1 = a.x + a.w < b.x + b.w ? a.x + a.w : b.x + b.w;
    const int y1 = a.y + a.h < b.y + b.h ? a.y + a.h : b.y + b.h;
    return Rect{x, y, x1 - x, y1 - y};
}

struct Column { int left, right, weight; };
struct FilteredPixel { u32 redBlue, green; };

inline FilteredPixel filterPixel(const u8 *input, const Column &col) {
    const u32 redBlueMask = 0x00ff00ff;
    u32 left, right;
    memcpy(&left, input + col.left, 4);
    memcpy(&right, input + col.right, 4);
    left = rgbaOrder(left);
    right = rgbaOrder(right);
    const FilteredPixel color = {
        weightedSum(left & redBlueMask, right & redBlueMask, col.weight),
        weightedSum((left >> 8) & 255, (right >> 8) & 255, col.weight)
    };
    return color;
}

void filterRow(FilteredPixel *output, const u8 *input, const Column *columns, int x0, int x1) {
    for (int x = x0; x < x1; ++x) output[x] = filterPixel(input, columns[x]);
}

inline void putPhotoPixel(u8 *dst, const u8 *lut, u32 red, u32 green, u32 blue) {
    const u32 pixel = rgbaOrder(0xff000000 | (u32)lut[blue] << 16 | (u32)lut[green] << 8 | lut[red]);
    memcpy(dst, &pixel, 4);
}

// Render a region of the raster, keeping its absolute sampling and dither phases.
void blit(Canvas &c, const MediaImage &im, const Raster &r, Rect region,
          bool temporary = false, bool dimBars = false) {
    if (region.w <= 0 || region.h <= 0 || !im.px) return;
    c.markDirty(region.x, region.y, region.w, region.h);
    Column columns[PANEL_W];
    const int endX = region.x + region.w;
    for (int x = region.x; x < endX; x++) {
        long fx = r.x + r.stepX * (x - r.area.x) + (r.stepX >> 1) - 0x8000;
        if (fx < 0) fx = 0;
        int left = (int)(fx >> 16);
        int right = left + 1;
        if (left >= im.w) left = im.w - 1;
        if (right >= im.w) right = im.w - 1;
        columns[x] = Column{left * 4, right * 4, (int)((fx >> 8) & 0xff)};
    }
    u8 *dst = c.pixels();
    // Consecutive panel rows share the same horizontal interpolation at zoom.
    FilteredPixel rows[2][PANEL_W];
    FilteredPixel *top = rows[0], *bottom = rows[1];
    int topKey = -1, bottomKey = -1;
    for (int y = region.y; y < region.y + region.h; y++) {
        if ((y & 15) == 15) beat();
        long fy = r.y + r.stepY * (y - r.area.y) + (r.stepY >> 1) - 0x8000;
        if (fy < 0) fy = 0;
        int y0 = (int)(fy >> 16), wy = (int)((fy >> 8) & 0xff);
        int y1 = y0 + 1; if (y0 >= im.h) y0 = im.h - 1; if (y1 >= im.h) y1 = im.h - 1;
        const u8 *r0 = im.px + (size_t)y0 * im.w * 4, *r1 = im.px + (size_t)y1 * im.w * 4;
        u8 *o = dst + ((size_t)y * PANEL_W + region.x) * 4;
        if (temporary) {
            // A cached thumbnail shown only until the full preview arrives.
            const u8 *row = wy < 128 ? r0 : r1;
            for (int x = region.x; x < endX; ++x, o += 4) {
                const Column &col = columns[x];
                memcpy(o, row + (col.weight < 128 ? col.left : col.right), 4);
            }
            continue;
        }
        const bool dim = dimBars && (y < TOP_H || y >= FOOT_Y);
        const u8 (*tones)[256] = &dither.values[dim][(y & 3) * 4];
        if (wy == 0 || y0 == y1) {
            // Full-height still fits sample whole source rows. A horizontal
            // weighted sum has the same rounding as bilinear with wy == 0.
            for (int x = region.x; x < endX; ++x, o += 4) {
                const FilteredPixel v = filterPixel(r0, columns[x]);
                putPhotoPixel(o, tones[x & 3], (v.redBlue >> 8) & 255, v.green >> 8, v.redBlue >> 24);
            }
            continue;
        }
        if (y0 != topKey) {
            if (y0 == bottomKey) {
                FilteredPixel *saved = top;
                top = bottom;
                bottom = saved;
                bottomKey = -1;
            } else filterRow(top, r0, columns, region.x, endX);
            topKey = y0;
        }
        if (y1 != bottomKey) {
            filterRow(bottom, r1, columns, region.x, endX);
            bottomKey = y1;
        }
        for (int x = region.x; x < endX; ++x, o += 4) {
            const u8 *lut = tones[x & 3];
            const u32 a = top[x].redBlue, b = bottom[x].redBlue;
            const u32 red = weightedSum(a & 0xffff, b & 0xffff, wy) >> 16;
            const u32 green = weightedSum(top[x].green, bottom[x].green, wy) >> 16;
            const u32 blue = weightedSum(a >> 16, b >> 16, wy) >> 16;
            putPhotoPixel(o, lut, red, green, blue);
        }
    }
}

void clearOldPhoto(Canvas &c, Rect old, Rect next) {
    const Rect kept = intersect(old, next);
    if (kept.w <= 0 || kept.h <= 0) {
        c.fillRect(old.x, old.y, old.w, old.h, kBlack);
        return;
    }
    const int lower = kept.y + kept.h, right = kept.x + kept.w;
    c.fillRect(old.x, old.y, old.w, kept.y - old.y, kBlack);
    c.fillRect(old.x, lower, old.w, old.y + old.h - lower, kBlack);
    c.fillRect(old.x, kept.y, kept.x - old.x, kept.h, kBlack);
    c.fillRect(right, kept.y, old.x + old.w - right, kept.h, kBlack);
}

void blitOutside(Canvas &c, const MediaImage &im, const Raster &r, Rect kept) {
    const Rect &a = r.area;
    const int lower = kept.y + kept.h, right = kept.x + kept.w;
    blit(c, im, r, Rect{a.x, a.y, a.w, kept.y - a.y}, false, true);
    blit(c, im, r, Rect{a.x, lower, a.w, a.y + a.h - lower}, false, true);
    blit(c, im, r, Rect{a.x, kept.y, kept.x - a.x, kept.h}, false, true);
    blit(c, im, r, Rect{right, kept.y, a.x + a.w - right, kept.h}, false, true);
}

// Cover-crop an image into a physical cell (Track A CENTER_CROP, aspect judged in logical space).
void blitCover(Canvas &c, int dx, int dy, int dw, int dh, const MediaImage &im) {
    // cell logical aspect = (dw*4/3) : dh ; crop the source to that aspect
    long cellA = (long)dw * 4 * 1000 / (3L * dh), imA = (long)im.w * 1000 / im.h;
    int sx = 0, sy = 0, sw = im.w, sh = im.h;
    if (imA > cellA) { sw = (int)((long)im.h * cellA / 1000); sx = (im.w - sw) / 2; }
    else             { sh = (int)((long)im.w * 1000 / cellA); sy = (im.h - sh) / 2; }
    if (sw > 0 && sh > 0) {
        const Rect area = {dx, dy, dw, dh};
        blit(c, im, raster(area, sx, sy, sw, sh), area);
    }
}

void repeatRows(u8 *out, const u32 *line, int count) {
    const int stride = PANEL_W * 4;
    if (count <= 0) return;
    memcpy(out, line, stride);
    for (int ready = 1; ready < count;) {
        const int next = ready < count - ready ? ready : count - ready;
        memcpy(out + ready * stride, out, next * stride);
        ready += next;
    }
}

void drawGridBackground(Canvas &c, int cells) {
    const u32 black = rgbaOrder(0xff000000);
    const u32 empty = rgbaOrder(0xff1a1a1a);
    u32 blackLine[PANEL_W], cellLine[PANEL_W];
    for (int x = 0; x < PANEL_W; ++x) blackLine[x] = black;
    u8 *pixels = c.pixels();
    const int stride = PANEL_W * 4;
    repeatRows(pixels, blackLine, TOP_H + 2);
    repeatRows(pixels + (GRID_Y + ROWS * CELL_H - 2) * stride, blackLine,
               PANEL_H - GRID_Y - ROWS * CELL_H + 2);
    int previous = 0;
    for (int row = 0; row < ROWS; ++row) {
        u8 *body = pixels + (GRID_Y + row * CELL_H + 2) * stride;
        const int occupied = cells > COLS ? COLS : cells;
        if (occupied > 0 && occupied != previous) {
            memcpy(cellLine, blackLine, stride);
            for (int i = 0; i < occupied; ++i)
                for (int x = i * CELL_W + 2; x < (i + 1) * CELL_W - 2; ++x) cellLine[x] = empty;
        }
        repeatRows(body, occupied > 0 ? cellLine : blackLine, CELL_H - 4);
        if (row + 1 < ROWS) repeatRows(body + (CELL_H - 4) * stride, blackLine, 4);
        cells -= occupied;
        previous = occupied;
        beat();
    }
    c.markDirty(0, 0, PANEL_W, PANEL_H);
}

void frame(Canvas &c, int x, int y, int w, int h, int t, Color col) {
    for (int i = 0; i < t; i++) c.rectOutline(x + i, y + i, w - 2 * i, h - 2 * i, col);
}

// In-gallery zoom factors (relative to fit). Index 0 = fit (not zoomed); 1..ZMAX zoom in.
// Our own zoom+pan so a still never kicks out to the stock Sony viewer.
static const float kZoomFac[] = { 1.0f, 2.0f, 3.5f, 6.0f };

void playTriangle(Canvas &c, int cx, int cy, int r, Color col) {      // movie badge
    for (int y = -r; y <= r; y++) {
        int ay = y < 0 ? -y : y, len = (r - ay) * 3 / 2;
        if (len > 0) c.fillRect(cx - r / 2, cy + y, len, 1, col);
    }
}

class PlaybackScreen : public Screen {
public:
    PlaybackScreen() : grid_(true), sel_(0), infoOn_(false), modal_(false), modalDelete_(false),
                       flashUntil_(0), tick_(0), mediaRef_(0), previewPending_(false),
                       gridCount_(-1), gridSelection_(-1), lastFrame_(0), gridThumbs_(0), cardWasUnavailable_(false),
                       drawnPi_(-1), drawnLevel_(0), drawnX_(0), drawnY_(0), drawnInfo_(false),
                       drawnSource_(Missing), drawnRaster_(), failedPi_(-1), triedThumb_(-1),
                       zoomLvl_(0), zoomPi_(-1), zcx_(0.5f), zcy_(0.5f), away_(false) {
        memset(&awayFile_, 0, sizeof awayFile_);
        memset(cache_, 0, sizeof cache_);
        zoomImg_.px = 0; zoomImg_.w = zoomImg_.h = 0;
        flash_[0] = 0;
    }
    ~PlaybackScreen() { if (mediaRef_) mediaRef_->cancelPreview(true); dropAll(); }

    bool wantsFrame() const { return previewPending_; }
    Context context() const { return CTX_PLAYBACK; }
    const char *title() const { return "playback"; }

    // -------------------------------------------------------------- input
    void onAction(Action a, int value, App &app) {
        if (value == 0 && a != ACT_NONE) return;                         // key-down / repeat only
        Media *m = app.media();
        if (stockHasScreen(app, m)) return;
        int n = m && !cardUnavailable(app) ? m->count() : 0;
        if (n > 0 && sel_ >= n) sel_ = n - 1;

        if (modal_) { modalAction(a, app, m, n); return; }
        if (n == 0) { if (a == ACT_BACK || a == ACT_PLAYBACK || a == ACT_MENU) app.popScreen(); return; }

        if (grid_) {
            switch (a) {
                case ACT_NAV_LEFT:  case ACT_DIAL_MAIN_CCW: moveSel(-1, n); break;
                case ACT_NAV_RIGHT: case ACT_DIAL_MAIN_CW:  moveSel(+1, n); break;
                case ACT_NAV_UP:    moveSel(-COLS, n); break;
                case ACT_NAV_DOWN:  moveSel(+COLS, n); break;
                case ACT_CONFIRM: case ACT_ZOOM_T: grid_ = false; infoOn_ = false; break;
                case ACT_DELETE:    askDelete(app, m, n); break;
                case ACT_BACK: case ACT_PLAYBACK: case ACT_MENU: app.popScreen(); break;
                default: break;
            }
        } else if (zoomLvl_ > 0) {
            // --- zoomed still: pan / zoom in / out, all inside our own viewer ---
            switch (a) {
                case ACT_ZOOM_T:    zoomStep(+1); break;
                case ACT_ZOOM_W:    zoomStep(-1); break;
                case ACT_NAV_LEFT:  case ACT_DIAL_MAIN_CCW: pan(-1, 0); break;
                case ACT_NAV_RIGHT: case ACT_DIAL_MAIN_CW:  pan(+1, 0); break;
                case ACT_NAV_UP:    pan(0, -1); break;
                case ACT_NAV_DOWN:  pan(0, +1); break;
                case ACT_CONFIRM: case ACT_BACK: zoomReset(); break;             // back to the fit view
                case ACT_DELETE:    askDelete(app, m, n); break;
                case ACT_PLAYBACK: case ACT_MENU: zoomReset(); app.popScreen(); break;
                default: break;
            }
        } else {
            switch (a) {
                case ACT_NAV_LEFT:  case ACT_DIAL_MAIN_CCW: wrapSel(-1, n); break;
                case ACT_NAV_RIGHT: case ACT_DIAL_MAIN_CW:  wrapSel(+1, n); break;
                case ACT_NAV_UP: case ACT_ZOOM_W: case ACT_BACK: grid_ = true; infoOn_ = false; break;
                case ACT_CONFIRM: {
                    MediaEntry e;
                    if (m && m->info(pidx(n), &e) && (e.movie || e.panorama))
                        toStock(app, m, n, 0, 0, stockView(m, n));   // movie / panorama still open the stock player
                    else infoOn_ = !infoOn_;
                    break;
                }
                case ACT_ZOOM_T: {                                   // stills: our own zoom, never the stock viewer
                    MediaEntry e;
                    if (m && m->info(pidx(n), &e) && !e.movie && !e.panorama) { infoOn_ = false; zoomStep(+1); }
                    break;
                }
                case ACT_DELETE:    askDelete(app, m, n); break;
                case ACT_PLAYBACK: case ACT_MENU: app.popScreen(); break;
                default: break;
            }
        }
    }

    // -------------------------------------------------------------- draw
    void draw(Canvas &c, App &app) {
        previewPending_ = false;
        const Gfx &g = app.gfx();
        Media *m = app.media();
        if (stockHasScreen(app, m)) {
            gridCount_ = -1;
            c.clear(kBlack);
            return;
        }
        const bool cardGone = cardUnavailable(app);
        if (m && cardGone != cardWasUnavailable_) {
            cardWasUnavailable_ = cardGone;
            if (cardGone) {
                m->cancelPreview(true);
                dropAll();
                infoOn_ = modal_ = false;
                grid_ = true;
            } else m->refresh();
        }
        int n = m && !cardGone ? m->count() : 0;
        if (n > 0 && sel_ >= n) sel_ = n - 1;
        tick_++;
        const bool flashing = flash_[0] && app.nowMs() < flashUntil_;
        const bool consecutive = app.frame() == lastFrame_ || app.frame() == lastFrame_ + 1;
        lastFrame_ = app.frame();
        const bool redrawGrid = gridCount_ != n || gridSelection_ / PER_PAGE != page() ||
                                !consecutive || modal_ || flashing;
        if (!n) {
            if (gridCount_ || !consecutive) {
                c.clear(kBlack);
                message(c, g, "사진이 없습니다");
                gridCount_ = 0;
            }
            return;
        }
        if (failedPi_ != pidx(n)) failedPi_ = -1;
        if (triedThumb_ != pidx(n)) triedThumb_ = -1;

        if (grid_) {
            drawnPi_ = -1;
            if (zoomPi_ != pidx(n)) releaseZoomSource();
            const int remaining = n - page() * PER_PAGE;
            const int cells = remaining < PER_PAGE ? remaining : PER_PAGE;
            if (redrawGrid) {
                drawGridBackground(c, cells);
                gridThumbs_ = 0;
            }
            int loads = LOADS_PER_FRAME;
            drawGrid(c, g, m, n, &loads, redrawGrid);
            if (!previewPending_) {
                previewPending_ = gridThumbs_ != ((1u << cells) - 1);
                if (!previewPending_ && !modal_ && m->canPrefetch()) {
                    // Exactly one source. Selection changes supersede this job, and
                    // opening the selected still consumes the very same request.
                    MediaEntry e;
                    int pi = pidx(n);
                    if (!m->describe(pi, &e) || e.movie) m->cancelPreview(false);
                    else if (gridSelection_ != sel_) {
                        // Paint the focus ring first. Fast wheel motion should
                        // supersede a request before it starts doing card I/O.
                        m->cancelPreview(false);
                        previewPending_ = true;
                    } else {
                        // The cell can be visible after its thumbnail was
                        // evicted. Restore it before a full decode so OK
                        // never cancels that decode to get a smaller image.
                        ensureThumb(m, pi);
                        if (!previewPending_) requestSource(m, pi);
                    }
                }
            }
            if (redrawGrid || gridSelection_ != sel_) {
                if (!redrawGrid) c.fillRect(0, 0, PANEL_W, TOP_H, kBlack);
                drawBarText(c, g, m, n, true, redrawGrid);
            }
            gridCount_ = modal_ || flashing ? -1 : n;
            gridSelection_ = sel_;
        } else {
            gridCount_ = -1;
            if (!consecutive || modal_ || flashing) drawnPi_ = -1;
            if (!drawSingle(c, g, m, n)) return;
            if (infoOn_) drawInfo(c, g, m, n);
            if (modal_ || flashing) drawnPi_ = -1;
        }
        if (modal_) drawModal(c, g, m, n);
        if (flashing) drawFlash(c, g);
    }

private:
    bool grid_;
    int  sel_;                     // 0 = newest
    bool infoOn_, modal_, modalDelete_;
    long flashUntil_;
    char flash_[48];

    struct Slot { int key; long use; MediaImage img; };
    Slot cache_[CACHE];            // thumbnail cache, keyed by provider index
    long tick_;
    Media *mediaRef_;              // provider-owned pixels go back through release()
    bool previewPending_;
    int gridCount_, gridSelection_;
    unsigned lastFrame_, gridThumbs_;
    bool cardWasUnavailable_;
    // Only the inner pixel of the focus frame covers the underlying thumbnail.
    u32 rim_[2 * (CELL_W + CELL_H)];
    int drawnPi_, drawnLevel_;
    float drawnX_, drawnY_;
    bool drawnInfo_;
    enum Source { Missing, Loading, TemporaryThumb, FullPreview, FinalThumb };
    Source drawnSource_;
    Raster drawnRaster_;
    int failedPi_, triedThumb_;

    // ---- in-gallery zoom (own zoom+pan; a still never falls through to the stock viewer) ----
    enum { ZMAX = 3, PREVIEW_W = 800, PREVIEW_H = 480 };
    MediaImage zoomImg_;          // shared source for fit and zoom within the preview buffer budget
    int   zoomLvl_;               // 0 = fit (not zoomed); 1..ZMAX = zoomed
    int   zoomPi_;                // provider index zoomImg_ belongs to (-1 = none)
    float zcx_, zcy_;             // zoom view centre, fraction 0..1 of the source

    // ---- hand-off to a stock screen: this screen stays open below it ----
    bool       away_;             // a stock screen was opened and its return has not been handled yet
    MediaEntry awayFile_;         // the file that was selected then

    // True while the stock screen is open. On the first call after it closed, the card is read again,
    // because the stock can have deleted files, and the same file is selected. If that file is gone, the
    // selection keeps its place in the list. A return to shooting removes this screen instead (App).
    bool stockHasScreen(App &app, Media *m) {
        if (!away_) return false;
        if (app.camera() && app.camera()->stockScreenOpen()) return true;
        away_ = false;
        if (!m) return false;
        dropAll();
        m->refresh();
        int n = m->count(), i = m->find(awayFile_);
        if (i >= 0) sel_ = n - 1 - i;
        else {
            if (sel_ >= n) sel_ = n > 0 ? n - 1 : 0;
            if (n == 0) grid_ = true;
        }
        logf("gallery: back from the stock screen, %s %s, item %d of %d", awayFile_.name,
             i >= 0 ? "selected again" : "is gone", n ? sel_ + 1 : 0, n);
        return false;
    }

    bool cardUnavailable(App &app) const {
        const CameraState &camera = app.model().state();
        return camera.mediaMark == MEDIA_MARK_NO_CARD || camera.cardSession == CARD_DETACHED ||
               camera.cardSession == CARD_AWAY;
    }

    int pidx(int n) const { return n - 1 - sel_; }                       // screen index -> provider index
    int page() const { return sel_ / PER_PAGE; }

    void moveSel(int d, int n) { int v = sel_ + d; if (v < 0) v = 0; if (v >= n) v = n - 1; sel_ = v; }
    void wrapSel(int d, int n) { sel_ = ((sel_ + d) % n + n) % n; }
    void flash(App &app, const char *s) { strncpy(flash_, s, sizeof flash_ - 1); flash_[sizeof flash_ - 1] = 0; flashUntil_ = app.nowMs() + FLASH_MS; }

    // ---- zoom controls (single still view) ----
    void clampPan() {
        float half = 0.5f / kZoomFac[zoomLvl_];
        if (zcx_ < half) zcx_ = half;
        if (zcx_ > 1 - half) zcx_ = 1 - half;
        if (zcy_ < half) zcy_ = half;
        if (zcy_ > 1 - half) zcy_ = 1 - half;
    }
    void zoomStep(int d) {
        int v = zoomLvl_ + d;
        if (v <= 0) { zoomReset(); return; }
        if (v > ZMAX) v = ZMAX;
        if (zoomLvl_ == 0) { zcx_ = 0.5f; zcy_ = 0.5f; }   // entering zoom: centre
        zoomLvl_ = v; clampPan();
    }
    void zoomReset() { zoomLvl_ = 0; }
    void releaseZoomSource() {
        if (zoomImg_.px && mediaRef_) mediaRef_->release(&zoomImg_);
        zoomImg_.px = 0; zoomImg_.w = zoomImg_.h = 0; zoomPi_ = -1;
    }
    void pan(int dx, int dy) {
        float step = 0.16f / kZoomFac[zoomLvl_];
        zcx_ += dx * step; zcy_ += dy * step; clampPan();
    }

    // The stock view mode that lists the selected file: 0 still, 1 MP4, 2 AVCHD.
    int stockView(Media *m, int n) const {
        MediaEntry e;
        if (!m || !m->info(pidx(n), &e) || !e.movie) return 0;
        const char *dot = strrchr(e.name, '.');
        return dot && strncasecmp(dot, ".MP4", 4) ? 2 : 1;
    }

    void toStock(App &app, Media *m, int n, int group, int code, int view) {
        int folder = 0, item = 0;
        if (!m || !m->stockPosition(pidx(n), view, &folder, &item)) {
            flash(app, "재생 위치를 찾을 수 없습니다");
            return;
        }
        char arg[64];
        snprintf(arg, sizeof arg, "%d:%d:%d:%d:%d", group, code, view, folder, item);
        MenuActionDesc d; memset(&d, 0, sizeof d);
        d.kind = MAK_OPEN_VIEW; d.sysAction = SYS_STOCK_PB; d.arg = arg; d.title = "gallery"; d.group = group;
        char msg[sizeof flash_];
        if (!m->info(pidx(n), &awayFile_)) return;
        m->cancelPreview(true);
        if (runMenuAction(app, d, msg, sizeof msg) != SA_DONE) { flash(app, msg); return; }
        away_ = true;
        infoOn_ = false;
        dropAll();                                             // the stock player gets the memory of the images
    }

    void askDelete(App &app, Media *m, int n) {
        if (!app.opt().allowWrite) { toStock(app, m, n, 109, 0, stockView(m, n)); return; }   // stock multi-select
        modal_ = true; modalDelete_ = false;                              // default focus = cancel (safe)
    }

    void modalAction(Action a, App &app, Media *m, int n) {
        switch (a) {
            case ACT_NAV_LEFT: case ACT_NAV_RIGHT: case ACT_NAV_UP: case ACT_NAV_DOWN:
            case ACT_DIAL_MAIN_CW: case ACT_DIAL_MAIN_CCW: modalDelete_ = !modalDelete_; break;
            case ACT_BACK: case ACT_MENU: modal_ = false; break;
            case ACT_CONFIRM:
                modal_ = false;
                if (modalDelete_ && m && m->remove(pidx(n))) {
                    dropAll();                                            // provider indices shifted
                    if (m->count() == 0) grid_ = true;
                    else if (sel_ >= m->count()) sel_ = m->count() - 1;
                    flash(app, "삭제했습니다");
                } else if (modalDelete_) flash(app, "삭제 실패");
                break;
            default: break;
        }
    }

    // ---- caches ----
    void dropAll() {
        gridCount_ = -1;
        for (int i = 0; i < CACHE; i++) {
            if (cache_[i].img.px && mediaRef_) mediaRef_->release(&cache_[i].img);
            cache_[i].img.px = 0; cache_[i].key = 0; cache_[i].use = 0;
        }
        zoomReset();
        releaseZoomSource();
        drawnPi_ = failedPi_ = triedThumb_ = -1;
    }

    const MediaImage *cachedThumb(int pi) {
        for (int i = 0; i < CACHE; i++) {
            if (cache_[i].img.px && cache_[i].key == pi + 1) {
                cache_[i].use = tick_;
                return &cache_[i].img;
            }
        }
        return 0;
    }

    int oldestThumb(int selected) const {
        int victim = -1;
        for (int i = 0; i < CACHE; ++i) {
            if (!cache_[i].img.px || cache_[i].key == selected + 1) continue;
            if (victim < 0 || cache_[i].use < cache_[victim].use) victim = i;
        }
        return victim;
    }

    int evictThumb(int victim) {
        MediaImage &image = cache_[victim].img;
        const int bytes = image.w * image.h * 4;
        mediaRef_->release(&image);
        image.px = 0;
        return bytes;
    }

    const MediaImage *thumb(Media *m, int pi, int *budget, bool *pending) {
        mediaRef_ = m;
        const MediaImage *cached = cachedThumb(pi);
        if (cached || *budget <= 0) return cached;
        (*budget)--;
        const int selected = pidx(m->count());
        int residentBytes = 0;
        for (int i = 0; i < CACHE; ++i)
            if (cache_[i].img.px) residentBytes += cache_[i].img.w * cache_[i].img.h * 4;
        // The worker may hold the next image while the cache is still full.
        while (residentBytes + THUMB_W * THUMB_H * 4 > THUMB_LOADING_BYTES) {
            const int victim = oldestThumb(selected);
            if (victim < 0) break;
            residentBytes -= evictThumb(victim);
        }
        MediaImage im = {};
        Media::PreviewState state = m->preview(pi, THUMB_W, THUMB_H, true, &im);
        *pending = state == Media::PREVIEW_LOADING;
        if (state != Media::PREVIEW_READY) return 0;
        int used = im.w * im.h * 4 + residentBytes, slot = -1;
        for (int i = 0; i < CACHE; ++i) {
            if (!cache_[i].img.px) slot = i;
        }
        while (slot < 0 || used > CACHE_BYTES) {
            const int victim = oldestThumb(selected);
            if (victim < 0) { m->release(&im); return 0; }
            used -= evictThumb(victim);
            slot = victim;
        }
        cache_[slot].img = im;
        cache_[slot].key = pi + 1;
        cache_[slot].use = tick_;
        return &cache_[slot].img;
    }

    // ---- drawing ----
    void message(Canvas &c, const Gfx &g, const char *s) {
        int w = g.textWidth(GF_UI_26, s);
        g.text(c, GF_UI_26, (PANEL_W - w) / 2, 240 + g.fontAscent(GF_UI_26) / 2 - 2, s, kWhite, false);
    }

    void rim(Canvas &c, int x, int y, bool save) {
        const int w = CELL_W - 4, h = CELL_H - 4;
        u8 *p = c.pixels() + (y * PANEL_W + x) * 4;
        for (int i = 0; i < 2; ++i) {
            u8 *edge = p + i * (h - 1) * PANEL_W * 4;
            if (save) memcpy(rim_ + i * w, edge, w * 4);
            else memcpy(edge, rim_ + i * w, w * 4);
        }
        for (int j = 1; j < h - 1; ++j) {
            u8 *row = p + j * PANEL_W * 4;
            u32 *v = rim_ + 2 * (w + j);
            if (save) { memcpy(v, row, 4); memcpy(v + 1, row + (w - 1) * 4, 4); }
            else { memcpy(row, v, 4); memcpy(row + (w - 1) * 4, v + 1, 4); }
        }
        if (!save) {
            c.markDirty(x, y, w, 1);
            c.markDirty(x, y + h - 1, w, 1);
            c.markDirty(x, y + 1, 1, h - 2);
            c.markDirty(x + w - 1, y + 1, 1, h - 2);
        }
    }

    void drawGrid(Canvas &c, const Gfx &g, Media *m, int n, int *loads, bool full) {
        int first = page() * PER_PAGE;
        if (!full && gridSelection_ != sel_) {
            const int k = gridSelection_ - first;
            const int x = (k % COLS) * CELL_W, y = GRID_Y + (k / COLS) * CELL_H;
            frame(c, x, y, CELL_W, CELL_H, 2, kBlack);
            rim(c, x + 2, y + 2, false);
        }
        // Cursor first. Paint all resident cells before any more admissions
        // can evict them on a page larger than the thumbnail cache.
        for (int pass = 0; pass < 3; pass++) {
            for (int k = 0; k < PER_PAGE; k++) {
                int si = first + k;
                if (si >= n) break;
                bool isSel = (si == sel_);
                if ((pass == 0) != isSel) continue;
                const unsigned bit = 1u << k;
                const bool ready = (gridThumbs_ & bit) != 0;
                const bool focusChanged = gridSelection_ != sel_ && isSel;
                if (ready && !focusChanged) continue;
                if (pass == 1 && !cachedThumb(n - 1 - si)) continue;
                const bool tryLoad = !ready && *loads > 0;
                bool pending = false;
                const MediaImage *im = ready ? 0 : thumb(m, n - 1 - si, loads, &pending);
                if (pending) {
                    *loads = 0;
                    previewPending_ = true;
                } else if (im || tryLoad) gridThumbs_ |= bit;
                if (!im && !focusChanged && !(full && isSel)) continue;
                const int x = (k % COLS) * CELL_W + 2, y = GRID_Y + (k / COLS) * CELL_H + 2;
                const int w = CELL_W - 4, h = CELL_H - 4;
                if (im) {
                    blitCover(c, x, y, w, h, *im);
                    MediaEntry e;
                    if (m->describe(n - 1 - si, &e)) {
                        if (e.movie) playTriangle(c, x + 18, y + h - 20, 12, kWhite);
                        if (e.prot) g.text(c, GF_UI_19, x + w - g.textWidth(GF_UI_19, "잠김") - 4, y + h - 6, "잠김", kFrame, true);
                    }
                }
                if (isSel) {
                    rim(c, x, y, true);
                    frame(c, x - 2, y - 2, w + 4, h + 4, 3, kFrame);
                }
                beat();
            }
        }
    }

    const MediaImage *ensureThumb(Media *m, int pi) {
        const MediaImage *im = cachedThumb(pi);
        if (im || zoomImg_.px || triedThumb_ == pi || !m->canPrefetch()) return im;
        int budget = 1;
        im = thumb(m, pi, &budget, &previewPending_);
        if (!previewPending_) triedThumb_ = pi;
        return im;
    }

    void requestSource(Media *m, int pi) {
        mediaRef_ = m;
        if (zoomPi_ == pi && zoomImg_.px) return;
        releaseZoomSource();
        if (failedPi_ == pi) return;
        Media::PreviewState state = m->preview(pi, PREVIEW_W, PREVIEW_H, false, &zoomImg_);
        if (state == Media::PREVIEW_READY) {
            zoomPi_ = pi;
            failedPi_ = -1;
        } else if (state == Media::PREVIEW_LOADING) previewPending_ = true;
        else failedPi_ = pi;
    }

    // The canvas keeps the last complete view. Key releases, heartbeat frames
    // and polling a running job never rebuild the same fitted or zoomed photo.
    bool drawSingle(Canvas &c, const Gfx &g, Media *m, int n) {
        int pi = pidx(n);
        mediaRef_ = m;
        if (zoomPi_ != pi) releaseZoomSource();
        // Wraps, page boundaries and a fast OK can have no cached cell.
        const MediaImage *small = ensureThumb(m, pi);
        MediaEntry e;
        bool known = m->describe(pi, &e), movie = known && e.movie;
        if (!previewPending_) {
            if (!movie || (!small && !m->canPrefetch())) requestSource(m, pi);
            else m->cancelPreview(false);
        }
        const MediaImage *im = zoomImg_.px ? &zoomImg_ : small;
        const bool temporary = im && im == small && previewPending_;
        Source source = previewPending_ ? Loading : Missing;
        if (small) source = temporary ? TemporaryThumb : FinalThumb;
        if (zoomImg_.px) source = FullPreview;
        if (!im && !previewPending_) zoomReset();
        if (drawnPi_ == pi && drawnLevel_ == zoomLvl_ && drawnSource_ == source &&
            drawnX_ == zcx_ && drawnY_ == zcy_ && drawnInfo_ == infoOn_) return false;
        Raster view = {};
        if (im) {
            int width = im->w, height = im->h;
            // Embedded thumbnails can contain padding on the panel axis.
            if (im == small && known && e.w > 0 && e.h > 0 && !movie) {
                if (width < height && e.w > e.h) {
                    int w = (int)((long)height * e.h / e.w);
                    if (w > 0 && w < width && barred(*im, true)) width = w;
                } else {
                    int h = (int)((long)width * e.h / e.w);
                    if (h > 0 && h < height && barred(*im, false)) height = h;
                }
            }
            float zf = kZoomFac[zoomLvl_];
            int sw = (int)(width / zf), sh = (int)(height / zf);
            if (sw < 1) sw = 1;
            if (sh < 1) sh = 1;
            int sx = (int)(zcx_ * width) - sw / 2, sy = (int)(zcy_ * height) - sh / 2;
            if (sx < 0) sx = 0;
            else if (sx > width - sw) sx = width - sw;
            if (sy < 0) sy = 0;
            else if (sy > height - sh) sy = height - sh;
            const int cropX = (im->w - width) / 2, cropY = (im->h - height) / 2;
            view = previewRaster(sx + cropX, sy + cropY, sw, sh);
            if (zoomLvl_ > 0 && source == FullPreview) {
                view.x = ((long)cropX << 16) +
                         snapOrigin((long)sx << 16, (long)(width / 2 - sw / 2) << 16,
                                    view.stepX, (long)(width - sw) << 16);
                view.y = ((long)cropY << 16) +
                         snapOrigin((long)sy << 16, (long)(height / 2 - sh / 2) << 16,
                                    view.stepY, (long)(height - sh) << 16);
            }
        }
        const bool sameLayout = zoomLvl_ > 0 && drawnPi_ == pi && drawnLevel_ == zoomLvl_ &&
                                source == FullPreview && drawnSource_ == source && !movie && !infoOn_ &&
                                !drawnInfo_ && matchingRaster(view, drawnRaster_);
        if (sameLayout && view.x == drawnRaster_.x && view.y == drawnRaster_.y) {
            drawnX_ = zcx_; drawnY_ = zcy_;
            return false;
        }
        bool header = true, footer = true;
        const bool clippedBars = sameLayout && g.hasFonts();
        if (sameLayout) {
            header = view.area.y < TOP_H;
            footer = view.area.y + view.area.h > FOOT_Y;
            drawPan(c, *im, view, header && !clippedBars, footer && !clippedBars);
        } else {
            if (drawnPi_ == pi && source == FullPreview && drawnSource_ == FullPreview &&
                !movie && !infoOn_ && !drawnInfo_) {
                // A fitted or zoomed still owns only its photo and the bars.
                clearOldPhoto(c, drawnRaster_.area, view.area);
                c.fillRect(0, 0, PANEL_W, TOP_H, kBlack);
                c.fillRect(0, FOOT_Y, PANEL_W, PANEL_H - FOOT_Y, kBlack);
            } else c.clear(kBlack);
            if (im) blit(c, *im, view, view.area, temporary, !temporary);
            else if (!movie && !previewPending_) message(c, g, "미리보기 없음");
        }
        if (movie) {
            c.fillRect(PANEL_W / 2 - 34, PANEL_H / 2 - 34, 68, 68, rgba(0, 0, 0, 120));
            playTriangle(c, PANEL_W / 2 - 2, PANEL_H / 2, 24, kWhite);
        }
        if (temporary) {
            const Color shade = rgba(0, 0, 0, kBarOpacity);
            c.fillRect(0, 0, PANEL_W, TOP_H, shade);
            c.fillRect(0, FOOT_Y, PANEL_W, PANEL_H - FOOT_Y, shade);
        }
        drawBarText(c, g, m, n, header, footer, clippedBars ? &view.area : 0);
        drawnPi_ = pi; drawnLevel_ = zoomLvl_; drawnSource_ = source;
        drawnX_ = zcx_; drawnY_ = zcy_; drawnInfo_ = infoOn_; drawnRaster_ = view;
        return true;
    }

    void drawPan(Canvas &c, const MediaImage &im, const Raster &view, bool header, bool footer) {
        const long shiftX = drawnRaster_.x - view.x, shiftY = drawnRaster_.y - view.y;
        Rect overlap = {};
        if (view.stepX && view.stepY &&
            shiftX % (4 * view.stepX) == 0 && shiftY % (4 * view.stepY) == 0) {
            const int dx = (int)(shiftX / view.stepX), dy = (int)(shiftY / view.stepY);
            // The bars contain alpha-blended text and cannot supply photo pixels.
            const Rect body = intersect(view.area, Rect{0, TOP_H, PANEL_W, FOOT_Y - TOP_H});
            overlap = intersect(body, Rect{body.x + dx, body.y + dy, body.w, body.h});
            if (overlap.w > 0 && overlap.h > 0) c.scrollRect(body, dx, dy);
        }
        if (header) c.fillRect(0, 0, PANEL_W, TOP_H, kBlack);
        if (footer) c.fillRect(0, FOOT_Y, PANEL_W, PANEL_H - FOOT_Y, kBlack);
        if (overlap.w > 0 && overlap.h > 0) blitOutside(c, im, view, overlap);
        else blit(c, im, view, view.area, false, true);
    }

    static bool barred(const MediaImage &im, bool sides) {
        const int end = sides ? im.h : im.w;
        const int step = sides ? im.w : 1;
        const int delta = sides ? im.w - 1 : (im.h - 1) * im.w;
        for (int i = 0; i < end; ++i)
            for (int ch = 0; ch < 3; ++ch)
                if (im.px[i * step * 4 + ch] > 24 || im.px[(i * step + delta) * 4 + ch] > 24) return false;
        return true;
    }

    // Blit a source sub-rect (sx,sy,sw,sh) fitted into logical 853x480 (aspect of the sub-rect),
    // then squeezed x*0.75 to the panel. The zoom view passes a window; the fit view the full width.
    Raster previewRaster(int sx, int sy, int sw, int sh) {
        long a = (long)sw * 1000 / sh;                              // aspect in logical space
        int lw, lh;
        if (a >= 853L * 1000 / 480) { lw = 853; lh = (int)(853L * 1000 / a); } else { lh = 480; lw = (int)(480L * a / 1000); }
        int dw = LX(lw), dx = (PANEL_W - dw) / 2, dy = (PANEL_H - lh) / 2;
        return raster(Rect{dx, dy, dw, lh}, sx, sy, sw, sh);
    }

    void infoLine(char *out, int outN, const MediaEntry &e, int n) {
        char extra[24] = ""; if (e.raw) snprintf(extra, sizeof extra, "   RAW"); 
        snprintf(out, outN, "%d-%04d    %d / %d%s%s", e.folderNo, e.fileNo % 10000, sel_ + 1, n, extra, e.prot ? "   [잠김]" : "");
    }

    void drawBarText(Canvas &c, const Gfx &g, Media *m, int n, bool header, bool footer, const Rect *image = 0) {
        if (!header && !footer) return;
        MediaEntry e;
        bool ok = m->describe(pidx(n), &e);
        if (header && ok) {
            char line[64];
            if (e.movie && !e.durationSec) snprintf(line, sizeof line, "%s    %d / %d", e.name, sel_ + 1, n);
            else if (e.movie) snprintf(line, sizeof line, "%s    %d / %d   %d:%02d", e.name, sel_ + 1, n, e.durationSec / 60, e.durationSec % 60);
            else         infoLine(line, sizeof line, e, n);
            if (image) g.atlasTextClipped(c, GF_UI_20, 10, 25, line, kWhite, true,
                                          intersect(*image, Rect{0, 0, PANEL_W, TOP_H}));
            else g.text(c, GF_UI_20, 10, 25, line, kWhite, !grid_);
        }
        if (!footer) return;
        const char *h = "좌우 이동   위 인덱스   OK 정보   T 확대   삭제   재생 나가기";
        if (zoomLvl_ > 0) h = "방향 이동   T 확대   W 축소   OK 원래대로   재생 나가기";
        else if (grid_) h = "방향/다이얼 선택   OK 보기   재생 나가기";
        else if (ok && e.movie) h = "OK 재생   좌우 이동   위 인덱스   삭제   재생 나가기";
        else if (ok && e.panorama) h = "OK 스크롤   좌우 이동   위 인덱스   삭제   재생 나가기";
        if (image) g.atlasTextClipped(c, GF_UI_19, 10, PANEL_H - 10, h, kHint, true,
                                      intersect(*image, Rect{0, FOOT_Y, PANEL_W, PANEL_H - FOOT_Y}));
        else g.text(c, GF_UI_19, 10, PANEL_H - 10, h, kHint, !grid_);
    }

    void drawInfo(Canvas &c, const Gfx &g, Media *m, int n) {
        MediaEntry e;
        if (!m->info(pidx(n), &e)) return;
        char l[5][64];
        snprintf(l[0], 64, "파일  %s", e.name);
        if (e.year > 0) snprintf(l[1], 64, "날짜  %04d-%02d-%02d  %02d:%02d:%02d", e.year, e.mon, e.day, e.hour, e.min, e.sec);
        else snprintf(l[1], 64, "날짜  —");
        snprintf(l[2], 64, "크기  %d x %d", e.w, e.h);
        snprintf(l[3], 64, "용량  %.1f MB", e.size / (1024.0 * 1024.0));
        snprintf(l[4], 64, "폴더  %s%s", e.folder, e.prot ? "   [잠김]" : "");
        int bw = 330, bh = 12 + 5 * 28 + 6;
        c.fillRect(10, TOP_H + 6, bw, bh, rgba(0, 0, 0, 150));
        for (int i = 0; i < 5; i++) g.text(c, GF_UI_20, 20, TOP_H + 6 + 28 * (i + 1) + 2, l[i], kWhite, true);
    }

    void drawModal(Canvas &c, const Gfx &g, Media *m, int n) {
        MediaEntry e; bool ok = m->info(pidx(n), &e);
        c.fillRect(0, 0, PANEL_W, PANEL_H, rgba(0, 0, 0, 150));
        int x = 120, y = 150, w = 400, h = 180;
        c.fillRect(x, y, w, h, kCard); c.rectOutline(x, y, w, h, kCardLn);
        g.text(c, GF_UI_24, x + 20, y + 38, "삭제", kWhite, false);
        if (ok) g.text(c, GF_UI_20, x + 20, y + 76, e.name, kDim, false);
        g.text(c, GF_UI_20, x + 20, y + 104, "삭제하시겠습니까?", kWhite, false);
        const char *lab[2] = { "삭제", "취소" };
        for (int i = 0; i < 2; i++) {
            bool foc = (i == 0) == modalDelete_;
            int bx = x + 20 + i * 190, by = y + h - 46, bw = 170, bh = 34;
            c.fillRect(bx, by, bw, bh, foc ? sonyOrange() : kBtn);
            int tw = g.textWidth(GF_UI_20, lab[i]);
            g.text(c, GF_UI_20, bx + (bw - tw) / 2, by + 24, lab[i], kWhite, false);
        }
    }

    void drawFlash(Canvas &c, const Gfx &g) {
        int tw = g.textWidth(GF_UI_20, flash_), w = tw + 36, x = (PANEL_W - w) / 2, y = PANEL_H - 92;
        c.fillRect(x, y, w, 36, rgba(0x20, 0x22, 0x26, 230));
        g.text(c, GF_UI_20, x + 18, y + 26, flash_, kWhite, false);
    }
};

} // namespace

Screen *createPlaybackScreen() { return new PlaybackScreen(); }

} // namespace uicore
