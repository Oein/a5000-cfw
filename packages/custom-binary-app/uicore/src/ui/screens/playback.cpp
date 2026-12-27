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
//   - The Playback menu opens the gallery with a task: tick files for delete / protect / print, one date or folder
//     at once, rotate, enlarge, slide show. The camera changes the files through Media::editBegin; no view of it
//     is on the panel (docs/RE/playback/0014). Movies play in movie_player.cpp, panoramas scroll here.
//   - A provider without canEdit() still hands movies, panoramas and delete to the camera's own screens. The
//     gallery stays open below them and shows the same file again when they close (docs/RE/playback/0003).
// Asynchronous providers share a single decoded still between fit, zoom and pan.
// No platform headers: only uicore canvas/gfx/platform interfaces.
#include "uicore/screen.h"
#include "uicore/app.h"
#include "uicore/canvas.h"
#include "uicore/gfx.h"
#include "uicore/platform.h"
#include "uicore/log.h"
#include "uicore/menu_gen.h"
#include "uicore/camera_model.h"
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
    TOP_H = 34, FOOT_Y = PANEL_H - 32, GRID_Y = TOP_H, MAX_CELL_W = PANEL_W / 4, MAX_CELL_H = 136,
    CACHE = 12, THUMB_W = 192, THUMB_H = 144,
    CACHE_BYTES = 600 * 1024,  // eight 160x120 RGBA thumbnails or more smaller ones
    // Allow one above-normal result while retaining the usual eight
    // thumbnails within CACHE_BYTES after it is admitted.
    THUMB_LOADING_BYTES = CACHE_BYTES + (THUMB_W * THUMB_H - 160 * 120) * 4,
    BOX_X = 90, BOX_W = 460,
    LOADS_PER_FRAME = 3, FLASH_MS = 1800
};

// Image Index: 12 or 30 pictures on a page.
struct Grid { int cols, rows, w, h; };
const Grid kGrid12 = { 4, 3, PANEL_W / 4, MAX_CELL_H }, kGrid30 = { 6, 5, PANEL_W / 6, 81 };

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

void drawGridBackground(Canvas &c, const Grid &grid, int cells) {
    const int COLS = grid.cols, ROWS = grid.rows, CELL_W = grid.w, CELL_H = grid.h;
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
const int kSlideSeconds[] = { 1, 3, 5, 10, 30 };

void playTriangle(Canvas &c, int cx, int cy, int r, Color col) {      // movie badge
    for (int y = -r; y <= r; y++) {
        int ay = y < 0 ? -y : y, len = (r - ay) * 3 / 2;
        if (len > 0) c.fillRect(cx - r / 2, cy + y, len, 1, col);
    }
}

class PlaybackScreen : public Screen {
public:
    explicit PlaybackScreen(int task) : grid_(true), sel_(0), infoOn_(false), headDirty_(false),
                       flashUntil_(0), tick_(0), mediaRef_(0), previewPending_(false),
                       gridCount_(-1), gridSelection_(-1), lastFrame_(0), gridThumbs_(0), cardWasUnavailable_(false),
                       drawnPi_(-1), drawnLevel_(0), drawnX_(0), drawnY_(0), drawnInfo_(false),
                       drawnSource_(Missing), drawnRaster_(), failedPi_(-1), triedThumb_(-1),
                       zoomLvl_(0), zoomPi_(-1), zcx_(0.5f), zcy_(0.5f), away_(false),
                       task_(task), layout_(kGrid12), started_(false), box_(BOX_NONE), boxDirty_(false), boxRow_(0),
                       footDirty_(false), badgeAt_(-1), marks_(0), marksN_(0), marked_(0), scan_(0), jobs_(0), jobAt_(0), jobSplit_(0),
                       jobItems_(0), jobDone_(0), jobFailed_(0), jobTask_(0), slide_(false), slideSec_(3), slideRepeat_(false),
                       slideAt_(0), movie_(false), panoAt_(0), media_(0) {
        memset(&job_, 0, sizeof job_);
        memset(&awayFile_, 0, sizeof awayFile_);
        memset(cache_, 0, sizeof cache_);
        zoomImg_.px = 0; zoomImg_.w = zoomImg_.h = 0;
        flash_[0] = 0;
    }
    ~PlaybackScreen() {
        if (box_ == BOX_WORK && media_) media_->editEnd();
        if (mediaRef_) mediaRef_->cancelPreview(true);
        dropAll();
        free(marks_);
        free(jobItems_);
        if (media_) media_->closed();
    }

    bool wantsFrame() const {
        return previewPending_ || box_ == BOX_WORK || box_ == BOX_SCAN || (box_ && boxDirty_) || zoomLvl_ == PANO || footDirty_;
    }
    Context context() const { return CTX_PLAYBACK; }
    const char *title() const { return "playback"; }

    // -------------------------------------------------------------- input
    void onAction(Action a, int value, App &app) {
        if (value == 0 && a != ACT_NONE) return;                         // key-down / repeat only
        Media *m = app.media();
        if (stockHasScreen(app, m)) return;
        int n = m && !cardUnavailable(app) ? m->count() : 0;
        if (n > 0 && sel_ >= n) sel_ = n - 1;

        if (box_) { boxAction(a, app, m, n); return; }
        if (n == 0) { if (a == ACT_BACK || a == ACT_PLAYBACK || a == ACT_MENU) app.popScreen(); return; }

        if (slide_) { slideAction(a, app, n); return; }
        if (zoomLvl_ == PANO) {                                          // a scrolling panorama: any key ends it
            zoomReset();
            if (a == ACT_CONFIRM || a == ACT_BACK) return;
        }
        if (taskAction(a, app, m, n)) return;
        const int COLS = layout_.cols;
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
                    if (!m || !m->info(pidx(n), &e) || !(e.movie || e.panorama)) infoOn_ = !infoOn_;
                    else if (!m->canEdit()) toStock(app, m, n, 0, 0, stockView(m, n));
                    else if (e.movie) playMovie(app, m, n);
                    else startPanorama(app);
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
                infoOn_ = slide_ = false;
                if (box_ != BOX_WORK) box_ = BOX_NONE;
                grid_ = true;
            } else m->refresh();
        }
        int n = m && !cardGone ? m->count() : 0;
        if (n > 0 && sel_ >= n) sel_ = n - 1;
        tick_++;
        if (flash_[0] && app.nowMs() >= flashUntil_) { flash_[0] = 0; footDirty_ = true; }
        const bool consecutive = app.frame() == lastFrame_ || app.frame() == lastFrame_ + 1;
        lastFrame_ = app.frame();
        if (box_) {                                                      // over the last picture, which stays
            if (!consecutive) c.clear(kBlack);
            if (!consecutive || boxDirty_) drawBox(c, g, m, n);
            boxDirty_ = false;
            gridCount_ = drawnPi_ = -1;
            return;
        }
        const int PER_PAGE = layout_.cols * layout_.rows;
        const bool redrawGrid = gridCount_ != n || gridSelection_ / PER_PAGE != page() || !consecutive;
        if (!n) {
            if (gridCount_ || !consecutive) {
                c.clear(kBlack);
                message(c, g, "사진이 없습니다");
                if (flash_[0]) drawFoot(c, g, flash_, kFrame);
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
                drawGridBackground(c, layout_, cells);
                gridThumbs_ = 0;
            }
            int loads = LOADS_PER_FRAME;
            drawGrid(c, g, m, n, &loads, redrawGrid);
            if (!previewPending_) {
                previewPending_ = gridThumbs_ != ((1u << cells) - 1);
                if (!previewPending_ && m->canPrefetch()) {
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
            if (redrawGrid || gridSelection_ != sel_ || headDirty_) {
                if (!redrawGrid) c.fillRect(0, 0, PANEL_W, TOP_H, kBlack);
                drawBarText(c, g, m, n, true, false);
            }
            if (redrawGrid || footDirty_) {
                if (!redrawGrid) c.fillRect(0, FOOT_Y, PANEL_W, PANEL_H - FOOT_Y, kBlack);
                drawBarText(c, g, m, n, false, true);
            }
            footDirty_ = headDirty_ = false;
            gridCount_ = n;
            gridSelection_ = sel_;
        } else {
            gridCount_ = -1;
            if (!consecutive || footDirty_ || headDirty_) drawnPi_ = -1;
            footDirty_ = headDirty_ = false;
            if (!drawSingle(c, g, m, n)) return;
            if (infoOn_) drawInfo(c, g, m, n);
        }
    }

    // -------------------------------------------------------------- work that runs between frames
    void update(App &app) {
        Media *m = app.media();
        media_ = m;
        if (!m || cardUnavailable(app)) {
            // The card left during a job: the camera's view must still be closed.
            if (box_ == BOX_WORK && m) { m->editEnd(); box_ = BOX_NONE; }
            return;
        }
        if (!started_) start(app, m);
        const int n = m->count();
        if (movie_) {                                                     // the player closed (this screen is on top again)
            movie_ = false;
            if (slide_) slideNext(app, m, n);
        }
        if (box_ == BOX_SCAN) scanSet(app, m, n);
        else if (box_ == BOX_WORK) runJob(app, m);
        else if (zoomLvl_ == PANO) {
            const float t = (app.nowMs() - panoAt_) / 8000.0f;
            if (t >= 1.15f) zoomReset();
            else zcx_ = t < 0 ? 0 : t > 1 ? 1 : t;
        } else if (slide_ && n > 0) {
            MediaEntry e;
            if (m->describe(pidx(n), &e) && e.movie) playMovie(app, m, n);
            else if (previewPending_ || drawnPi_ != pidx(n)) slideAt_ = app.nowMs() + slideSec_ * 1000L;
            else if (app.nowMs() >= slideAt_) slideNext(app, m, n);
        }
    }

private:
    bool grid_;
    int  sel_;                     // 0 = newest
    bool infoOn_;
    bool headDirty_;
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
    u32 rim_[2 * (MAX_CELL_W + MAX_CELL_H)];
    int drawnPi_, drawnLevel_;
    float drawnX_, drawnY_;
    bool drawnInfo_;
    enum Source { Missing, Loading, TemporaryThumb, FullPreview, FinalThumb };
    Source drawnSource_;
    Raster drawnRaster_;
    int failedPi_, triedThumb_;

    // ---- in-gallery zoom (own zoom+pan; a still never falls through to the stock viewer) ----
    enum { ZMAX = 3, PANO = 4, PREVIEW_W = 800, PREVIEW_H = 480 };
    MediaImage zoomImg_;          // shared source for fit and zoom within the preview buffer budget
    int   zoomLvl_;               // 0 = fit (not zoomed); 1..ZMAX = zoomed; PANO = scrolling
    int   zoomPi_;                // provider index zoomImg_ belongs to (-1 = none)
    float zcx_, zcy_;             // zoom view centre, fraction 0..1 of the source

    // ---- hand-off to a stock screen: this screen stays open below it ----
    bool       away_;             // a stock screen was opened and its return has not been handled yet
    MediaEntry awayFile_;         // the file that was selected then

    // ---- tasks ----
    int  task_;                   // GalleryTask
    Grid layout_;
    bool started_;
    int  box_;                    // Box over the picture, 0 = none
    bool boxDirty_;
    int  boxRow_;                 // focused row or button
    bool footDirty_;
    int  badgeAt_;                // screen index of a tick to paint again
    u8  *marks_;                  // one byte per provider index
    int  marksN_, marked_, scan_;
    char set_[32];                // the date or folder of a whole-set task
    int  jobs_, jobAt_, jobSplit_;   // files to change; next entry of jobsOf(); files of its first entry
    int *jobItems_;
    int  jobDone_, jobFailed_, jobTask_;
    MediaJob job_;
    bool slide_;
    int  slideSec_;
    bool slideRepeat_;
    long slideAt_;
    bool movie_;                  // the movie player is above this screen
    long panoAt_;
    Media *media_;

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
    int page() const { return sel_ / (layout_.cols * layout_.rows); }

    void moveSel(int d, int n) { int v = sel_ + d; if (v < 0) v = 0; if (v >= n) v = n - 1; sel_ = v; }
    void wrapSel(int d, int n) { sel_ = ((sel_ + d) % n + n) % n; }
    void flash(App &app, const char *s) { strncpy(flash_, s, sizeof flash_ - 1); flash_[sizeof flash_ - 1] = 0; flashUntil_ = app.nowMs() + FLASH_MS; footDirty_ = true; if (gridCount_ == 0) gridCount_ = -1; }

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
        if (!m->canEdit()) { toStock(app, m, n, 109, 0, stockView(m, n)); return; }
        MediaEntry e;
        if (m->describe(pidx(n), &e) && e.prot) { flash(app, "보호된 이미지는 삭제할 수 없습니다"); return; }
        clearMarks();
        if (!mark(m, pidx(n))) return;
        askConfirm(app, GALLERY_DELETE);
    }

    // ---- tasks of the Playback menu ----
    bool ticking() const { return task_ == GALLERY_DELETE || task_ == GALLERY_PROTECT || task_ == GALLERY_PRINT; }
    bool wholeSet() const { return task_ == GALLERY_DELETE_SET || task_ == GALLERY_PROTECT_SET || task_ == GALLERY_UNPROTECT_SET; }
    bool byFolder() const {                                               // AVCHD has no folders to choose from
        const int view = media_ ? media_->pref(PREF_VIEW_MODE) : -1;
        return view == VIEW_STILLS || view == VIEW_MP4;
    }
    const char *taskTitle() const {
        switch (task_) {
            case GALLERY_DELETE: return "삭제";
            case GALLERY_PROTECT: return "보호";
            case GALLERY_PRINT: return "인쇄 지정";
            case GALLERY_DELETE_SET: return "전체 삭제";
            case GALLERY_PROTECT_SET: return "전체 보호";
            case GALLERY_UNPROTECT_SET: return "전체 보호 취소";
            case GALLERY_ROTATE: return "회전";
        }
        return 0;
    }
    const char *taskHint() const {
        if (ticking()) return "OK 선택   T 크게   MENU 실행   재생 취소";
        if (wholeSet()) return byFolder() ? "대상 폴더의 이미지에서 OK   재생 취소" : "대상 날짜의 이미지에서 OK   재생 취소";
        if (task_ == GALLERY_ROTATE) return "OK 회전   좌우 이동   재생 나가기";
        return 0;
    }

    // First frame with a card: the page size, and the state the task begins in.
    void start(App &app, Media *m) {
        started_ = true;
        if (m->pref(PREF_INDEX_COUNT) == 30) layout_ = kGrid30;
        const int view = m->pref(PREF_VIEW_MODE);
        const bool stills = task_ == GALLERY_PRINT || task_ == GALLERY_PRINT_CLEAR || task_ == GALLERY_PRINT_SETTING || task_ == GALLERY_ROTATE || task_ == GALLERY_ENLARGE;
        if (stills && view != VIEW_STILLS) m->show(VIEW_STILLS);
        const int n = m->count();
        if (n == 0) { if (task_ != GALLERY_PRINT_SETTING) return; }
        switch (task_) {
            case GALLERY_ROTATE: grid_ = false; break;
            case GALLERY_ENLARGE: grid_ = false; zoomStep(+1); task_ = GALLERY_BROWSE; break;
            case GALLERY_SLIDE: {
                const int sec = m->pref(PREF_SLIDE_SECONDS);
                for (int i = 0; i < 5; ++i) if (kSlideSeconds[i] == sec) slideSec_ = sec;
                slideRepeat_ = m->pref(PREF_SLIDE_REPEAT) == 1;
                boxRow_ = 2;
                openBox(BOX_SLIDE);
                break;
            }
            case GALLERY_PRINT_SETTING: boxRow_ = m->pref(PREF_PRINT_DATE) == 1 ? 0 : 1; openBox(BOX_PRINT_DATE); break;
            case GALLERY_PRINT_CLEAR: beginScan(); break;
        }
        (void)app;
    }

    // Keys that mean something else in a task. true = used.
    bool taskAction(Action a, App &app, Media *m, int n) {
        MediaEntry e;
        if (zoomLvl_ > 0) return false;
        if (ticking()) {
            if (a == ACT_CONFIRM) {
                if (!m->describe(pidx(n), &e)) return true;
                if (task_ == GALLERY_DELETE && e.prot) flash(app, "보호된 이미지는 삭제할 수 없습니다");
                else if (task_ == GALLERY_PRINT && (e.movie || e.raw)) flash(app, "이 파일은 인쇄 지정할 수 없습니다");
                else { mark(m, pidx(n)); badgeAt_ = sel_; headDirty_ = true; }
                return true;
            }
            if (a == ACT_MENU) {
                if (!marked_) flash(app, "OK로 이미지를 선택하세요");
                else askConfirm(app, task_);
                return true;
            }
            if (a == ACT_DELETE) return true;
        } else if (wholeSet() && a == ACT_CONFIRM) {
            beginScan();
            return true;
        } else if (task_ == GALLERY_ROTATE && a == ACT_CONFIRM) {
            if (!m->describe(pidx(n), &e)) return true;
            if (e.movie || e.raw || e.prot) flash(app, e.prot ? "보호된 이미지는 회전할 수 없습니다" : "이 파일은 회전할 수 없습니다");
            else {
                clearMarks();
                mark(m, pidx(n));
                startJobs(app, m, GALLERY_ROTATE);
            }
            return true;
        }
        return false;
    }

    // ---- ticks. A mark means "change this file": the tick shows its state after the change. ----
    void clearMarks() { free(marks_); marks_ = 0; marksN_ = marked_ = 0; }
    bool mark(Media *m, int pi) {
        const int n = m->count();
        if (marks_ && marksN_ != n) clearMarks();
        if (!marks_) { marks_ = (u8 *)calloc(n, 1); marksN_ = marks_ ? n : 0; }
        if (pi < 0 || pi >= marksN_) return false;
        marks_[pi] ^= 1;
        marked_ += marks_[pi] ? 1 : -1;
        return true;
    }
    bool ticked(Media *m, int pi) const {
        MediaEntry e;
        const bool changed = pi < marksN_ && marks_[pi];
        if (task_ == GALLERY_DELETE || !m->describe(pi, &e)) return changed;
        return changed != (task_ == GALLERY_PRINT ? e.print : e.prot);
    }
    void tick(Canvas &c, const Gfx &g, Media *m, int n, int si) {
        if (!ticking()) return;
        const int x = (si % layout_.cols) * layout_.w + 8;
        const int y = GRID_Y + si % (layout_.cols * layout_.rows) / layout_.cols * layout_.h + 8;
        const bool on = ticked(m, n - 1 - si);
        c.fillRect(x, y, 22, 26, on ? sonyOrange() : kCard);
        c.rectOutline(x, y, 22, 26, kWhite);
        if (on) for (int i = 0; i < 13; ++i) c.fillRect(x + 4 + i, y + (i < 5 ? 12 + i : 20 - i), 2, 4, kWhite);
        (void)g;
    }

    // ---- one date or one folder ----
    void beginScan() { clearMarks(); scan_ = 0; openBox(BOX_SCAN); }
    void scanSet(App &app, Media *m, int n) {
        MediaEntry want, e;
        const int task = task_;
        const bool folder = byFolder();
        if (task != GALLERY_PRINT_CLEAR && !m->info(pidx(n), &want)) { closeBox(); return; }
        for (const long until = app.nowMs() + 60; scan_ < n && app.nowMs() < until; ++scan_) {
            if (task == GALLERY_PRINT_CLEAR) { if (m->describe(scan_, &e) && e.print) mark(m, scan_); continue; }
            if (!(folder ? m->describe(scan_, &e) : m->info(scan_, &e))) continue;
            const bool in = folder ? !strcmp(e.folder, want.folder) && e.movie == want.movie
                                   : e.year == want.year && e.mon == want.mon && e.day == want.day;
            if (in && e.prot == (task == GALLERY_UNPROTECT_SET)) mark(m, scan_);
            beat();
        }
        if (scan_ < n) return;
        if (marked_) {
            if (folder) snprintf(set_, sizeof set_, "폴더 %s", want.folder);
            else snprintf(set_, sizeof set_, "%04d-%02d-%02d", want.year, want.mon, want.day);
            if (task == GALLERY_PRINT_CLEAR) set_[0] = 0;
            askConfirm(app, task);
        } else {
            closeBox();
            flash(app, task == GALLERY_PRINT_CLEAR ? "인쇄 지정된 이미지가 없습니다" : "해당하는 이미지가 없습니다");
            if (task == GALLERY_PRINT_CLEAR) task_ = GALLERY_BROWSE;
        }
    }

    // ---- boxes ----
    enum Box { BOX_NONE, BOX_CONFIRM, BOX_SCAN, BOX_WORK, BOX_SLIDE, BOX_PRINT_DATE };
    void openBox(int box) { box_ = box; boxDirty_ = true; infoOn_ = false; }
    void closeBox() { box_ = BOX_NONE; gridCount_ = drawnPi_ = -1; }

    void askConfirm(App &app, int task) {
        jobTask_ = task;
        const bool removes = task == GALLERY_DELETE || task == GALLERY_DELETE_SET;
        const int item = removes ? menuItemIndex("delete-confirm") : -1;   // which button has the focus first
        boxRow_ = !removes || (item >= 0 && app.model().readOption(item) == 0) ? 0 : 1;
        openBox(BOX_CONFIRM);
    }

    void boxAction(Action a, App &app, Media *m, int n) {
        const bool back = a == ACT_BACK || a == ACT_MENU || a == ACT_PLAYBACK;
        const bool next = a == ACT_NAV_DOWN || a == ACT_DIAL_MAIN_CW, prev = a == ACT_NAV_UP || a == ACT_DIAL_MAIN_CCW;
        const bool side = a == ACT_NAV_LEFT || a == ACT_NAV_RIGHT;
        boxDirty_ = true;
        switch (box_) {
            case BOX_CONFIRM:
                if (next || prev || side) boxRow_ ^= 1;
                else if (a == ACT_CONFIRM && boxRow_ == 0) startJobs(app, m, jobTask_);
                else if (a == ACT_CONFIRM || back) {
                    closeBox();
                    if (!ticking()) clearMarks();
                    if (task_ == GALLERY_PRINT_CLEAR) task_ = GALLERY_BROWSE;
                }
                break;
            case BOX_SCAN:
                if (back) { closeBox(); clearMarks(); if (task_ == GALLERY_PRINT_CLEAR) task_ = GALLERY_BROWSE; }
                break;
            case BOX_PRINT_DATE:
                if (next || prev) boxRow_ ^= 1;
                else if (a == ACT_CONFIRM) {
                    m->setPref(PREF_PRINT_DATE, boxRow_ == 0);
                    // An existing order takes the new setting when it is written again.
                    MediaEntry e;
                    int i = 0;
                    while (i < n && !(m->describe(i, &e) && e.print)) ++i;
                    if (i == n) { app.popScreen(); break; }
                    clearMarks();
                    mark(m, i);
                    startJobs(app, m, GALLERY_PRINT_SETTING);
                }
                else if (back) app.popScreen();
                break;
            case BOX_SLIDE:
                if (next) boxRow_ = (boxRow_ + 1) % 3;
                else if (prev) boxRow_ = (boxRow_ + 2) % 3;
                else if (back) app.popScreen();
                else if (boxRow_ == 0 && (side || a == ACT_CONFIRM)) {
                    int i = 0;
                    while (i < 4 && kSlideSeconds[i] != slideSec_) ++i;
                    slideSec_ = kSlideSeconds[(i + (a == ACT_NAV_LEFT ? 4 : 1)) % 5];
                } else if (boxRow_ == 1 && (side || a == ACT_CONFIRM)) slideRepeat_ = !slideRepeat_;
                else if (a == ACT_CONFIRM) {
                    m->setPref(PREF_SLIDE_SECONDS, slideSec_);
                    m->setPref(PREF_SLIDE_REPEAT, slideRepeat_);
                    closeBox();
                    grid_ = false;
                    sel_ = n > 0 ? n - 1 : 0;                              // oldest first
                    slide_ = n > 0;
                    slideAt_ = app.nowMs() + slideSec_ * 1000L;
                }
                break;
        }
    }

    // ---- slide show ----
    void slideNext(App &app, Media *m, int n) {
        if (sel_ > 0) --sel_;
        else if (slideRepeat_) sel_ = n - 1;
        else { stopSlide(); flash(app, "슬라이드 쇼가 끝났습니다"); return; }
        slideAt_ = app.nowMs() + slideSec_ * 1000L;
        (void)m;
    }
    void stopSlide() { slide_ = false; task_ = GALLERY_BROWSE; drawnPi_ = -1; }
    void slideAction(Action a, App &app, int n) {
        if (a == ACT_NAV_LEFT || a == ACT_NAV_RIGHT) {
            sel_ = ((sel_ + (a == ACT_NAV_LEFT ? 1 : -1)) % n + n) % n;
            slideAt_ = app.nowMs() + slideSec_ * 1000L;
        } else if (a == ACT_CONFIRM || a == ACT_BACK) stopSlide();
        else if (a == ACT_MENU || a == ACT_PLAYBACK) app.popScreen();
    }

    // ---- movie and panorama ----
    void playMovie(App &app, Media *m, int n) {
        m->cancelPreview(true);
        dropAll();                                                         // the player gets the memory of the images
        Screen *player = createMovieScreen(app, pidx(n));
        if (!player) { slide_ = false; flash(app, "동영상을 재생할 수 없습니다"); return; }
        movie_ = true;
        infoOn_ = false;
        app.pushScreen(player);
    }
    void startPanorama(App &app) {
        if (!zoomImg_.px || previewPending_) return;
        infoOn_ = false;
        zoomLvl_ = PANO;
        zcx_ = 0;
        panoAt_ = app.nowMs() + 500;
    }

    // ---- file changes ----
    // Protect and print ticks can go both ways, so one apply is up to two jobs of the camera.
    static int jobsOf(int task, int out[2]) {
        out[1] = 0;
        switch (task) {
            case GALLERY_DELETE: case GALLERY_DELETE_SET: out[0] = EDIT_DELETE; break;
            case GALLERY_PROTECT: out[0] = EDIT_PROTECT; out[1] = EDIT_UNPROTECT; break;
            case GALLERY_PROTECT_SET: out[0] = EDIT_PROTECT; break;
            case GALLERY_UNPROTECT_SET: out[0] = EDIT_UNPROTECT; break;
            case GALLERY_PRINT: out[0] = EDIT_PRINT; out[1] = EDIT_UNPRINT; break;
            case GALLERY_PRINT_CLEAR: out[0] = EDIT_UNPRINT; break;
            case GALLERY_PRINT_SETTING: out[0] = EDIT_PRINT; break;
            case GALLERY_ROTATE: out[0] = EDIT_ROTATE; break;
            default: return 0;
        }
        return out[1] ? 2 : 1;
    }
    void startJobs(App &app, Media *m, int task) {
        jobTask_ = task;
        jobs_ = marked_;
        jobAt_ = jobDone_ = jobFailed_ = 0;
        m->describe(pidx(m->count()), &awayFile_);                         // selected again afterwards
        m->cancelPreview(true);
        dropAll();
        free(jobItems_);
        jobItems_ = (int *)malloc((marked_ > 0 ? marked_ : 1) * sizeof *jobItems_);
        openBox(BOX_WORK);
        // The first job takes the files without the property, the second those that have it. Sorted now: the
        // state read later already shows the first job.
        int edits[2];
        const bool two = jobsOf(task, edits) == 2;
        jobSplit_ = 0;
        for (int pass = 0, k = 0; pass < 2 && jobItems_; ++pass)
            for (int i = 0; i < marksN_; ++i) {
                MediaEntry e;
                if (!marks_[i]) continue;
                const bool has = two && m->describe(i, &e) && (task == GALLERY_PRINT ? e.print : e.prot);
                if (has != (pass == 1)) continue;
                jobItems_[k++] = i;
                if (!has) jobSplit_ = k;
            }
        if (!jobItems_ || !nextJob(m)) finishJobs(app, m);
    }
    bool nextJob(Media *m) {
        int edits[2];
        const int n = jobsOf(jobTask_, edits);
        while (jobAt_ < n) {
            const int at = jobAt_++;
            const int *items = jobItems_ + (at ? jobSplit_ : 0), count = at ? jobs_ - jobSplit_ : jobSplit_;
            if (!count) continue;
            if (m->editBegin(edits[at], items, count)) return true;
            jobFailed_ += count;
        }
        return false;
    }
    void runJob(App &app, Media *m) {
        MediaJob now;
        m->editStatus(&now);
        if (now.done != job_.done || now.total != job_.total) boxDirty_ = true;
        job_ = now;
        if (now.state == MediaJob::RUN) return;
        jobDone_ += now.total;
        jobFailed_ += now.failed;
        m->editEnd();
        if (!nextJob(m)) finishJobs(app, m);
    }
    void finishJobs(App &app, Media *m) {
        const int task = jobTask_, good = jobs_ - jobFailed_;
        free(jobItems_);
        jobItems_ = 0;
        memset(&job_, 0, sizeof job_);
        clearMarks();
        const bool stills = task == GALLERY_ROTATE || task == GALLERY_PRINT || task == GALLERY_PRINT_CLEAR || task == GALLERY_PRINT_SETTING;
        if (stills) m->show(VIEW_STILLS);
        else m->refresh();
        const int n = m->count(), i = m->find(awayFile_);
        if (i >= 0) sel_ = n - 1 - i;
        else if (sel_ >= n) sel_ = n > 0 ? n - 1 : 0;
        if (n == 0) grid_ = true;
        closeBox();
        const char *what = task == GALLERY_DELETE || task == GALLERY_DELETE_SET ? "삭제했습니다"
                         : task == GALLERY_UNPROTECT_SET ? "보호를 취소했습니다"
                         : task == GALLERY_PROTECT || task == GALLERY_PROTECT_SET ? "보호 설정을 바꿨습니다"
                         : task == GALLERY_ROTATE ? 0 : "인쇄 지정을 바꿨습니다";
        char msg[sizeof flash_];
        if (jobFailed_) snprintf(msg, sizeof msg, "%d개 중 %d개를 처리하지 못했습니다", jobs_, jobFailed_);
        else if (what) snprintf(msg, sizeof msg, "%d개 %s", good, what);
        if (jobFailed_ || what) flash(app, msg);
        logf("gallery: task %d finished, %d of %d, %d item(s) now", task, good, jobs_, n);
        if (task_ != GALLERY_ROTATE) task_ = GALLERY_BROWSE;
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
        const int CELL_W = layout_.w, CELL_H = layout_.h;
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
        const int COLS = layout_.cols, PER_PAGE = COLS * layout_.rows, CELL_W = layout_.w, CELL_H = layout_.h;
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
                const bool noPicture = !im && !ready && (gridThumbs_ & bit);
                if (!im && !focusChanged && !noPicture && !(full && isSel)) continue;
                const int x = (k % COLS) * CELL_W + 2, y = GRID_Y + (k / COLS) * CELL_H + 2;
                const int w = CELL_W - 4, h = CELL_H - 4;
                if (im) {
                    blitCover(c, x, y, w, h, *im);
                    MediaEntry e;
                    if (m->describe(n - 1 - si, &e)) {
                        if (e.movie) playTriangle(c, x + 18, y + h - 20, 12, kWhite);
                        const char *tag = e.prot && e.print ? "잠김 인쇄" : e.prot ? "잠김" : e.print ? "인쇄" : 0;
                        if (tag) g.text(c, GF_UI_19, x + w - g.textWidth(GF_UI_19, tag) - 4, y + h - 6, tag, kFrame, true);
                    }
                }
                if (im || noPicture) tick(c, g, m, n, si);
                if (isSel && (im || !noPicture || focusChanged)) {
                    rim(c, x, y, true);
                    frame(c, x - 2, y - 2, w + 4, h + 4, 3, kFrame);
                }
                beat();
            }
        }
        if (badgeAt_ >= first && badgeAt_ < first + PER_PAGE) tick(c, g, m, n, badgeAt_);
        badgeAt_ = -1;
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
            const bool pano = zoomLvl_ == PANO, tall = height > width;
            float zf = pano ? 1 : kZoomFac[zoomLvl_];
            int sw = (int)(width / zf), sh = (int)(height / zf);
            if (pano && tall) { if (sh > width * 480 / 853) sh = width * 480 / 853; }
            else if (pano && sw > height * 853 / 480) sw = height * 853 / 480;
            if (sw < 1) sw = 1;
            if (sh < 1) sh = 1;
            int sx = (int)(zcx_ * width) - sw / 2, sy = (int)(zcy_ * height) - sh / 2;
            if (pano) {                                           // zcx_ is the way along the long side
                sx = tall ? 0 : (int)(zcx_ * (width - sw));
                sy = tall ? (int)((1 - zcx_) * (height - sh)) : 0;
            }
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
            if (im) blit(c, *im, view, view.area, temporary, !temporary && !slide_);
            else if (!movie && !previewPending_) message(c, g, "미리보기 없음");
        }
        if (movie) {
            c.fillRect(PANEL_W / 2 - 34, PANEL_H / 2 - 34, 68, 68, rgba(0, 0, 0, 120));
            playTriangle(c, PANEL_W / 2 - 2, PANEL_H / 2, 24, kWhite);
        }
        if (temporary && !slide_) {
            const Color shade = rgba(0, 0, 0, kBarOpacity);
            c.fillRect(0, 0, PANEL_W, TOP_H, shade);
            c.fillRect(0, FOOT_Y, PANEL_W, PANEL_H - FOOT_Y, shade);
        }
        if (!slide_) drawBarText(c, g, m, n, header, footer, clippedBars ? &view.area : 0);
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
        snprintf(out, outN, "%d-%04d    %d / %d%s%s%s", e.folderNo, e.fileNo % 10000, sel_ + 1, n, extra,
                 e.prot ? "   [잠김]" : "", e.print ? "   [인쇄]" : "");
    }

    void drawBarText(Canvas &c, const Gfx &g, Media *m, int n, bool header, bool footer, const Rect *image = 0) {
        if (!header && !footer) return;
        MediaEntry e;
        bool ok = m->describe(pidx(n), &e);
        if (header && ok) {
            char line[96];
            if (const char *name = taskTitle()) {
                if (ticking()) snprintf(line, sizeof line, "%s    %d / %d    선택 %d%s", name, sel_ + 1, n, marked_,
                                        grid_ ? "" : ticked(m, pidx(n)) ? "    [✓]" : "    [ ]");
                else snprintf(line, sizeof line, "%s    %d-%04d    %d / %d", name, e.folderNo, e.fileNo % 10000, sel_ + 1, n);
            } else if (e.movie && !e.durationSec) snprintf(line, sizeof line, "%s    %d / %d", e.name, sel_ + 1, n);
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
        if (const char *t = zoomLvl_ > 0 ? 0 : taskHint()) h = t;
        if (flash_[0]) { drawFoot(c, g, flash_, kFrame); return; }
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

    void drawFoot(Canvas &c, const Gfx &g, const char *s, Color col) {
        c.fillRect(0, FOOT_Y, PANEL_W, PANEL_H - FOOT_Y, kCard);
        g.text(c, GF_UI_20, 10, PANEL_H - 9, s, col, false);
    }

    void row(Canvas &c, const Gfx &g, int y, bool focus, const char *name, const char *value) {
        c.fillRect(BOX_X + 16, y, BOX_W - 32, 40, focus ? sonyOrange() : kBtn);
        g.text(c, GF_UI_24, BOX_X + 30, y + 29, name, kWhite, false);
        if (value) g.text(c, GF_UI_24, BOX_X + BOX_W - 30 - g.textWidth(GF_UI_24, value), y + 29, value, kWhite, false);
    }

    void drawBox(Canvas &c, const Gfx &g, Media *m, int n) {
        const int h = 210, y = (PANEL_H - h) / 2;
        c.fillRect(BOX_X, y, BOX_W, h, kCard);
        c.rectOutline(BOX_X, y, BOX_W, h, kCardLn);
        const bool removes = jobTask_ == GALLERY_DELETE || jobTask_ == GALLERY_DELETE_SET;
        const char *title = 0;
        char line[96] = "", b[32];
        switch (box_) {
            case BOX_CONFIRM: {
                const char *verb = jobTask_ == GALLERY_UNPROTECT_SET ? "보호를 취소할까요?" : jobTask_ == GALLERY_PROTECT_SET ? "보호할까요?"
                                 : jobTask_ == GALLERY_PRINT_CLEAR ? "인쇄 지정을 해제할까요?" : removes ? "삭제할까요?" : "적용할까요?";
                title = removes ? "삭제" : jobTask_ == GALLERY_PRINT || jobTask_ == GALLERY_PRINT_CLEAR ? "인쇄 지정" : "보호";
                MediaEntry e;
                if (jobTask_ == GALLERY_DELETE && task_ == GALLERY_BROWSE && m->describe(pidx(n), &e)) snprintf(line, sizeof line, "%s", e.name);
                else snprintf(line, sizeof line, "%s%s이미지 %d개", wholeSet() ? set_ : "", wholeSet() ? "   " : "", marked_);
                g.text(c, GF_UI_20, BOX_X + 20, y + 76, line, kDim, false);
                g.text(c, GF_UI_24, BOX_X + 20, y + 112, verb, kWhite, false);
                const char *yes = removes ? "삭제" : "실행";
                for (int i = 0; i < 2; ++i) {
                    const int bw = (BOX_W - 48) / 2, bx = BOX_X + 16 + i * (bw + 16);
                    const char *s = i ? "취소" : yes;
                    c.fillRect(bx, y + h - 56, bw, 40, boxRow_ == i ? sonyOrange() : kBtn);
                    g.text(c, GF_UI_24, bx + (bw - g.textWidth(GF_UI_24, s)) / 2, y + h - 27, s, kWhite, false);
                }
                break;
            }
            case BOX_SCAN:
                title = "이미지 확인 중...";
                break;
            case BOX_WORK:
                title = removes ? "삭제 중..." : jobTask_ == GALLERY_ROTATE ? "회전 중..." : "적용 중...";
                if (job_.total > 1) {
                    const int w = BOX_W - 40;
                    snprintf(line, sizeof line, "%d / %d", jobDone_ + job_.done, jobs_);
                    g.text(c, GF_UI_24, BOX_X + 20, y + 90, line, kWhite, false);
                    c.fillRect(BOX_X + 20, y + 112, w, 12, kBtn);
                    c.fillRect(BOX_X + 20, y + 112, w * (jobDone_ + job_.done) / (jobs_ > 0 ? jobs_ : 1), 12, kFrame);
                }
                g.text(c, GF_UI_20, BOX_X + 20, y + h - 24, "전원을 끄거나 카드를 빼지 마세요", kDim, false);
                break;
            case BOX_SLIDE:
                title = "슬라이드 쇼";
                snprintf(b, sizeof b, "%d초", slideSec_);
                row(c, g, y + 54, boxRow_ == 0, "간격", b);
                row(c, g, y + 102, boxRow_ == 1, "반복", slideRepeat_ ? "켬" : "끔");
                row(c, g, y + 150, boxRow_ == 2, "시작", 0);
                break;
            case BOX_PRINT_DATE:
                title = "날짜 인쇄";
                row(c, g, y + 70, boxRow_ == 0, "켬", 0);
                row(c, g, y + 118, boxRow_ == 1, "끔", 0);
                break;
        }
        if (title) g.text(c, GF_UI_26, BOX_X + 20, y + 38, title, kWhite, false);
    }
};

} // namespace

Screen *createPlaybackScreen(int task) { return new PlaybackScreen(task); }

} // namespace uicore
