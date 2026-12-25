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
// Not yet (follow-ups, see README): EXIF exposure data, async thumbnail decode on the device.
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
const Color kPlace  = { 0x1a, 0x1a, 0x1a, 255 };        // empty thumb cell (Track A 0xff1a1a1a)
const Color kFrame  = { 0xff, 0xb0, 0x00, 255 };        // selection frame (Track A 0xffffb000)
const Color kWhite  = { 255, 255, 255, 255 };
const Color kHint   = { 0xbf, 0xc2, 0xc6, 255 };        // Track A hint 0xffbfc2c6
const Color kDim    = { 0xb9, 0xbc, 0xc0, 255 };
const Color kCard   = { 0x20, 0x22, 0x26, 255 };
const Color kCardLn = { 0x44, 0x47, 0x4c, 255 };
const Color kBtn    = { 0x3a, 0x3d, 0x42, 255 };

enum {
    COLS = 4, ROWS = 3, PER_PAGE = COLS * ROWS,
    TOP_H = 34, CELL_W = PANEL_W / COLS, CELL_H = 136, GRID_Y = TOP_H, HINT_Y = GRID_Y + ROWS * CELL_H,
    CACHE = 24, THUMB_W = 192, THUMB_H = 144,          // thumbs are requested up to this (>= cell, cropped)
    LOADS_PER_FRAME = 3, FLASH_MS = 1800
};

// The panel plane holds 4 bits per colour. Spread the rounding error over a 4x4 pattern, so that smooth
// areas of a photo do not show steps. The result is one of the 16 values that the plane can show.
inline u8 dither4(int v, int x, int y) {
    static const u8 kBayer[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };
    return (u8)((v * 15 + kBayer[(y & 3) * 4 + (x & 3)] * 16 + 8) / 255 * 17);
}

// ---- bilinear scaled blit of src sub-rect (16.16 fixed) into a canvas rect (clipped) ----
void blit(Canvas &c, int dx, int dy, int dw, int dh, const MediaImage &im, int sx0, int sy0, int sw, int sh) {
    if (dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0 || !im.px) return;
    c.markDirty(dx, dy, dw, dh);   // writes c.pixels() directly below -> report dirty bbox
    long stepX = ((long)sw << 16) / dw, stepY = ((long)sh << 16) / dh;
    const int firstX = dx < 0 ? -dx : 0;
    const int endX = dw < PANEL_W - dx ? dw : PANEL_W - dx;
    if (firstX >= endX) return;
    struct Column { int left, right, weight; };
    Column columns[PANEL_W];
    for (int x = firstX; x < endX; x++) {
        long fx = ((long)sx0 << 16) + stepX * x + (stepX >> 1) - 0x8000;
        if (fx < 0) fx = 0;
        int left = (int)(fx >> 16);
        int right = left + 1;
        if (left >= im.w) left = im.w - 1;
        if (right >= im.w) right = im.w - 1;
        columns[dx + x] = Column{left * 4, right * 4, (int)((fx >> 8) & 0xff)};
    }
    u8 *dst = c.pixels();
    for (int y = 0; y < dh; y++) {
        int Y = dy + y; if (Y < 0 || Y >= PANEL_H) continue;
        if ((y & 15) == 15) beat();
        long fy = ((long)sy0 << 16) + stepY * y + (stepY >> 1) - 0x8000;
        if (fy < 0) fy = 0;
        int y0 = (int)(fy >> 16), wy = (int)((fy >> 8) & 0xff);
        int y1 = y0 + 1; if (y0 >= im.h) y0 = im.h - 1; if (y1 >= im.h) y1 = im.h - 1;
        const u8 *r0 = im.px + (size_t)y0 * im.w * 4, *r1 = im.px + (size_t)y1 * im.w * 4;
        for (int X = dx + firstX; X < dx + endX; X++) {
            const Column &col = columns[X];
            u8 *o = dst + ((size_t)Y * PANEL_W + X) * 4;
            for (int ch = 0; ch < 3; ch++) {
                int a = (r0[col.left + ch] << 8) + (r0[col.right + ch] - r0[col.left + ch]) * col.weight;
                int b = (r1[col.left + ch] << 8) + (r1[col.right + ch] - r1[col.left + ch]) * col.weight;
                o[ch] = dither4(((a << 8) + (b - a) * wy) >> 16, X, Y);
            }
            o[3] = 255;
        }
    }
}

// Cover-crop an image into a physical cell (Track A CENTER_CROP, aspect judged in logical space).
void blitCover(Canvas &c, int dx, int dy, int dw, int dh, const MediaImage &im) {
    // cell logical aspect = (dw*4/3) : dh ; crop the source to that aspect
    long cellA = (long)dw * 4 * 1000 / (3L * dh), imA = (long)im.w * 1000 / im.h;
    int sx = 0, sy = 0, sw = im.w, sh = im.h;
    if (imA > cellA) { sw = (int)((long)im.h * cellA / 1000); sx = (im.w - sw) / 2; }
    else             { sh = (int)((long)im.w * 1000 / cellA); sy = (im.h - sh) / 2; }
    blit(c, dx, dy, dw, dh, im, sx, sy, sw, sh);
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
                       flashUntil_(0), curIdx_(-1), seenIdx_(-1), tick_(0), mediaRef_(0), previewPending_(false),
                       gridCount_(-1), gridSelection_(-1), gridFrame_(0), gridThumbs_(0), cardWasUnavailable_(false),
                       zoomLvl_(0), zoomPi_(-1), zcx_(0.5f), zcy_(0.5f), away_(false) {
        memset(&awayFile_, 0, sizeof awayFile_);
        memset(cache_, 0, sizeof cache_);
        // kept for the next time, and its pages are taken now: see input/0004 s5.4
        static u8 shown[PANEL_W * PANEL_H * 2];
        for (size_t i = 0; i < sizeof shown; i += 4096) { shown[i] = 1; if (i % 16384 == 0) beat(); }
        shown_ = shown; hasShown_ = false;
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
                m->cancelPreview(false);
                dropAll();
            } else m->refresh();
        }
        int n = m && !cardGone ? m->count() : 0;
        if (n > 0 && sel_ >= n) sel_ = n - 1;
        tick_++;
        const bool flashing = flash_[0] && app.nowMs() < flashUntil_;
        const bool consecutive = app.frame() == gridFrame_ || app.frame() == gridFrame_ + 1;
        const bool redrawGrid = gridCount_ != n || gridSelection_ / PER_PAGE != page() ||
                                !consecutive || modal_ || flashing;
        if (!grid_ || !n || redrawGrid) c.clear(kBlack);

        if (n == 0) { gridCount_ = -1; message(c, g, "사진이 없습니다"); return; }

        if (grid_) {
            releaseZoomSource();
            if (redrawGrid) gridThumbs_ = 0;
            int loads = LOADS_PER_FRAME;
            drawGrid(c, g, m, n, &loads, redrawGrid);
            if (!previewPending_) {
                m->cancelPreview(false);
                const int remaining = n - page() * PER_PAGE;
                const int cells = remaining < PER_PAGE ? remaining : PER_PAGE;
                previewPending_ = gridThumbs_ != ((1u << cells) - 1);
            }
            if (redrawGrid || gridSelection_ != sel_) drawBars(c, g, m, n);
            gridCount_ = modal_ || flashing ? -1 : n;
            gridSelection_ = sel_;
            gridFrame_ = app.frame();
        } else {
            gridCount_ = -1;
            drawSingle(c, g, m, n);
            drawBars(c, g, m, n);
            if (infoOn_) drawInfo(c, g, m, n);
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
    u8 *shown_; bool hasShown_;    // the drawn preview of file curIdx_, 4 bits per colour, copied back on every redraw
    int curIdx_;
    int seenIdx_;                  // file whose thumbnail is on screen while its preview is still to load
    long tick_;
    Media *mediaRef_;              // provider-owned pixels go back through release()
    bool previewPending_;
    int gridCount_, gridSelection_;
    unsigned gridFrame_, gridThumbs_;
    bool cardWasUnavailable_;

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
        hasShown_ = false; curIdx_ = seenIdx_ = -1;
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

    const MediaImage *thumb(Media *m, int pi, int *budget, bool *pending) {
        mediaRef_ = m;
        const MediaImage *cached = cachedThumb(pi);
        if (cached || *budget <= 0) return cached;
        (*budget)--;
        MediaImage im = {};
        Media::PreviewState state = m->preview(pi, THUMB_W, THUMB_H, true, &im);
        *pending = state == Media::PREVIEW_LOADING;
        if (state != Media::PREVIEW_READY) return 0;
        int victim = 0;
        for (int i = 0; i < CACHE; i++) {
            if (!cache_[i].img.px) { victim = i; break; }
            if (cache_[i].use < cache_[victim].use) victim = i;
        }
        if (cache_[victim].img.px) m->release(&cache_[victim].img);
        cache_[victim].img = im;
        cache_[victim].key = pi + 1;
        cache_[victim].use = tick_;
        return &cache_[victim].img;
    }

    // ---- drawing ----
    void message(Canvas &c, const Gfx &g, const char *s) {
        int w = g.textWidth(GF_UI_26, s);
        g.text(c, GF_UI_26, (PANEL_W - w) / 2, 240 + g.fontAscent(GF_UI_26) / 2 - 2, s, kWhite, false);
    }

    void drawGrid(Canvas &c, const Gfx &g, Media *m, int n, int *loads, bool full) {
        int first = page() * PER_PAGE;
        // cursor first: load the selected thumb before the rest of the page
        for (int pass = 0; pass < 2; pass++) {
            for (int k = 0; k < PER_PAGE; k++) {
                int si = first + k;
                if (si >= n) break;
                bool isSel = (si == sel_);
                if ((pass == 0) != isSel) continue;
                const unsigned bit = 1u << k;
                const bool ready = (gridThumbs_ & bit) != 0;
                const bool focusChanged = gridSelection_ != sel_ && (isSel || si == gridSelection_);
                if (ready && !focusChanged) continue;
                const bool tryLoad = !ready && *loads > 0;
                bool pending = false;
                const MediaImage *im = ready ? cachedThumb(n - 1 - si) :
                    thumb(m, n - 1 - si, loads, &pending);
                if (pending) {
                    *loads = 0;
                    previewPending_ = true;
                } else if (tryLoad) gridThumbs_ |= bit;
                beat();
                if (!full && !im && !focusChanged) continue;
                int x = (k % COLS) * CELL_W + 2, y = GRID_Y + (k / COLS) * CELL_H + 2, w = CELL_W - 4, h = CELL_H - 4;
                c.fillRect(x - 2, y - 2, w + 4, h + 4, kBlack);
                c.fillRect(x, y, w, h, kPlace);
                if (im) blitCover(c, x, y, w, h, *im);
                int pi = n - 1 - si;
                MediaEntry e;
                bool known = im && m->info(pi, &e);
                beat();
                if (known) {
                    if (e.movie) { playTriangle(c, x + 18, y + h - 20, 12, kWhite); }
                    if (e.prot)  g.text(c, GF_UI_19, x + w - g.textWidth(GF_UI_19, "잠김") - 4, y + h - 6, "잠김", kFrame, true);
                }
                if (isSel) frame(c, x - 2, y - 2, w + 4, h + 4, 3, kFrame);
            }
        }
    }

    // Show a panned sub-rectangle of the decoded preview.
    Media::PreviewState drawZoom(Canvas &c, Media *m, int pi) {
        if (zoomPi_ != pi || !zoomImg_.px) {
            releaseZoomSource();
            Media::PreviewState state = m->preview(pi, PREVIEW_W, PREVIEW_H, false, &zoomImg_);
            if (state != Media::PREVIEW_READY) {
                if (state == Media::PREVIEW_MISSING) zoomReset();
                return state;
            }
            zoomPi_ = pi;
        }
        float zf = kZoomFac[zoomLvl_];
        int sw = (int)(zoomImg_.w / zf), sh = (int)(zoomImg_.h / zf);
        if (sw < 1) sw = 1;
        if (sh < 1) sh = 1;
        int sx = (int)(zcx_ * zoomImg_.w) - sw / 2, sy = (int)(zcy_ * zoomImg_.h) - sh / 2;
        if (sx < 0) sx = 0;
        else if (sx > zoomImg_.w - sw) sx = zoomImg_.w - sw;
        if (sy < 0) sy = 0;
        else if (sy > zoomImg_.h - sh) sy = zoomImg_.h - sh;
        drawPreviewRect(c, zoomImg_, sx, sy, sw, sh);
        return Media::PREVIEW_READY;
    }

    void drawSingle(Canvas &c, const Gfx &g, Media *m, int n) {
        int pi = pidx(n);
        mediaRef_ = m;
        if (zoomLvl_ > 0) {
            Media::PreviewState state = drawZoom(c, m, pi);
            if (state == Media::PREVIEW_READY) return;
            if (state == Media::PREVIEW_LOADING) {
                previewPending_ = true;
                if (curIdx_ == pi && hasShown_) {
                    copyShown(c.pixels());
                    c.markDirty(0, 0, PANEL_W, PANEL_H);
                }
                return;
            }
        }
        MediaEntry e;
        bool known = m->info(pi, &e), movie = known && e.movie;
        beat();
        const MediaImage *small = 0;
        bool loading = false;
        if (curIdx_ != pi) {
            if (zoomPi_ != pi) releaseZoomSource();
            hasShown_ = false;
            curIdx_ = -1;
            const bool firstFrame = seenIdx_ != pi;
            small = cachedThumb(pi);
            seenIdx_ = pi;
            if (!firstFrame || !small) {
                MediaImage im = {};
                const bool reused = zoomPi_ == pi && zoomImg_.px;
                if (reused) im = zoomImg_;
                Media::PreviewState state = reused ? Media::PREVIEW_READY :
                    m->preview(pi, PREVIEW_W, PREVIEW_H, false, &im);
                loading = state == Media::PREVIEW_LOADING;
                if (state == Media::PREVIEW_READY) {
                    drawPreview(c, im, 0, im.h);
                    if (!reused && known && !movie && !e.panorama) {
                        zoomImg_ = im;
                        zoomPi_ = pi;
                    } else if (!reused) m->release(&im);
                    keepShown(c.pixels());
                    small = 0;
                    beat();
                }
                if (!loading) curIdx_ = pi;
            } else loading = true;
        } else if (hasShown_) {
            copyShown(c.pixels());
            beat();
            c.markDirty(0, 0, PANEL_W, PANEL_H);
        }
        previewPending_ = loading;
        if (small) {
            // the 4:3 thumbnail of a wider picture has black bars above and below
            int h = known && e.w > 0 && e.h > 0 ? (int)((long)small->w * e.h / e.w) : small->h;
            if (h > small->h || h <= 0 || !barred(*small)) h = small->h;
            drawPreview(c, *small, (small->h - h) / 2, h);
        }
        else if (!hasShown_ && !movie && !loading) message(c, g, "미리보기 없음");
        if (movie) {
            c.fillRect(PANEL_W / 2 - 34, PANEL_H / 2 - 34, 68, 68, rgba(0, 0, 0, 120));
            playTriangle(c, PANEL_W / 2 - 2, PANEL_H / 2, 24, kWhite);
        }
    }

    // dither4() only makes multiples of 17, so 4 bits per colour keep the drawn picture exactly
    void keepShown(const u8 *p) {
        for (long i = 0; i < (long)PANEL_W * PANEL_H; i++, p += 4) {
            if (i % (PANEL_W * 4) == 0) beat();
            shown_[i * 2] = (u8)(p[0] & 0xf0) | (p[1] >> 4); shown_[i * 2 + 1] = p[2] >> 4;
        }
        hasShown_ = true;
    }
    void copyShown(u8 *p) const {
        for (long i = 0; i < (long)PANEL_W * PANEL_H; i++, p += 4) {
            if (i % (PANEL_W * 4) == 0) beat();
            p[0] = (u8)((shown_[i * 2] >> 4) * 17); p[1] = (u8)((shown_[i * 2] & 15) * 17); p[2] = (u8)(shown_[i * 2 + 1] * 17); p[3] = 255;
        }
    }

    // black first and last rows
    static bool barred(const MediaImage &im) {
        for (int x = 0; x < im.w; x++)
            for (int ch = 0; ch < 3; ch++)
                if (im.px[x * 4 + ch] > 24 || im.px[((size_t)(im.h - 1) * im.w + x) * 4 + ch] > 24) return false;
        return true;
    }

    // Blit a source sub-rect (sx,sy,sw,sh) fitted into logical 853x480 (aspect of the sub-rect),
    // then squeezed x*0.75 to the panel. The zoom view passes a window; the fit view the full width.
    void drawPreviewRect(Canvas &c, const MediaImage &im, int sx, int sy, int sw, int sh) {
        long a = (long)sw * 1000 / sh;                              // aspect in logical space
        int lw, lh;
        if (a >= 853L * 1000 / 480) { lw = 853; lh = (int)(853L * 1000 / a); } else { lh = 480; lw = (int)(480L * a / 1000); }
        int dw = LX(lw), dx = (PANEL_W - dw) / 2, dy = (PANEL_H - lh) / 2;
        blit(c, dx, dy, dw, lh, im, sx, sy, sw, sh);
    }
    void drawPreview(Canvas &c, const MediaImage &im, int sy, int sh) { drawPreviewRect(c, im, 0, sy, im.w, sh); }

    void infoLine(char *out, int outN, const MediaEntry &e, int n) {
        char extra[24] = ""; if (e.raw) snprintf(extra, sizeof extra, "   RAW"); 
        snprintf(out, outN, "%d-%04d    %d / %d%s%s", e.folderNo, e.fileNo % 10000, sel_ + 1, n, extra, e.prot ? "   [잠김]" : "");
    }

    void drawBars(Canvas &c, const Gfx &g, Media *m, int n) {
        MediaEntry e;
        bool ok = m->info(pidx(n), &e);
        if (grid_) { c.fillRect(0, 0, PANEL_W, TOP_H, rgba(0, 0, 0, 255)); c.fillRect(0, HINT_Y, PANEL_W, PANEL_H - HINT_Y, rgba(0, 0, 0, 255)); }
        else       { c.fillRect(0, 0, PANEL_W, TOP_H, rgba(0, 0, 0, 120)); c.fillRect(0, PANEL_H - 32, PANEL_W, 32, rgba(0, 0, 0, 120)); }
        if (ok) {
            char line[64];
            if (e.movie && !e.durationSec) snprintf(line, sizeof line, "%s    %d / %d", e.name, sel_ + 1, n);
            else if (e.movie) snprintf(line, sizeof line, "%s    %d / %d   %d:%02d", e.name, sel_ + 1, n, e.durationSec / 60, e.durationSec % 60);
            else         infoLine(line, sizeof line, e, n);
            g.text(c, GF_UI_20, 10, 25, line, kWhite, true);
        }
        const char *h = "좌우 이동   위 인덱스   OK 정보   T 확대   삭제   재생 나가기";
        if (zoomLvl_ > 0) h = "방향 이동   T 확대   W 축소   OK 원래대로   재생 나가기";
        else if (grid_) h = "방향/다이얼 선택   OK 보기   재생 나가기";
        else if (ok && e.movie) h = "OK 재생   좌우 이동   위 인덱스   삭제   재생 나가기";
        else if (ok && e.panorama) h = "OK 스크롤   좌우 이동   위 인덱스   삭제   재생 나가기";
        g.text(c, GF_UI_19, 10, PANEL_H - 10, h, kHint, true);
    }

    void drawInfo(Canvas &c, const Gfx &g, Media *m, int n) {
        MediaEntry e;
        if (!m->info(pidx(n), &e)) return;
        char l[5][64];
        snprintf(l[0], 64, "파일  %s", e.name);
        snprintf(l[1], 64, "날짜  %04d-%02d-%02d  %02d:%02d:%02d", e.year, e.mon, e.day, e.hour, e.min, e.sec);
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
