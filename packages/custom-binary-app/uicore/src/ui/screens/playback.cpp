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
    TOP_H = 34, CELL_W = PANEL_W / COLS, CELL_H = 136, GRID_Y = TOP_H,
    CACHE = PER_PAGE, THUMB_W = 192, THUMB_H = 144,
    CACHE_BYTES = 600 * 1024,  // eight 160x120 RGBA thumbnails or more smaller ones
    LOADS_PER_FRAME = 3, FLASH_MS = 1800
};

// The panel plane holds 4 bits per colour. Spread the rounding error over a 4x4 pattern, so that smooth
// areas of a photo do not show steps. The result is one of the 16 values that the plane can show.
struct Dither {
    u8 values[16][256];
    Dither() {
        static const u8 bayer[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };
        for (int i = 0; i < 16; ++i)
            for (int v = 0; v < 256; ++v)
                values[i][v] = (u8)((v * 15 + bayer[i] * 16 + 8) / 255 * 17);
    }
};
const Dither dither;

inline int filtered(const u8 *a, const u8 *b, int left, int right, int wx, int wy) {
    const int top = (a[left] << 8) + (a[right] - a[left]) * wx;
    const int bottom = (b[left] << 8) + (b[right] - b[left]) * wx;
    return ((top << 8) + (bottom - top) * wy) >> 16;
}

// ---- bilinear scaled blit of src sub-rect (16.16 fixed) into a canvas rect (clipped) ----
void blit(Canvas &c, int dx, int dy, int dw, int dh, const MediaImage &im, int sx0, int sy0, int sw, int sh, bool temporary = false) {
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
        u8 *o = dst + ((size_t)Y * PANEL_W + dx + firstX) * 4;
        if (temporary) {
            // A cached thumbnail shown only until the full preview arrives.
            const u8 *row = wy < 128 ? r0 : r1;
            for (int X = dx + firstX; X < dx + endX; ++X, o += 4) {
                const Column &col = columns[X];
                memcpy(o, row + (col.weight < 128 ? col.left : col.right), 4);
            }
            continue;
        }
        const u8 (*tones)[256] = &dither.values[(Y & 3) * 4];
        for (int X = dx + firstX; X < dx + endX; ++X, o += 4) {
            const Column &col = columns[X];
            const u8 *lut = tones[X & 3];
            o[0] = lut[filtered(r0, r1, col.left, col.right, col.weight, wy)];
            o[1] = lut[filtered(r0 + 1, r1 + 1, col.left, col.right, col.weight, wy)];
            o[2] = lut[filtered(r0 + 2, r1 + 2, col.left, col.right, col.weight, wy)];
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
                       flashUntil_(0), tick_(0), mediaRef_(0), previewPending_(false),
                       gridCount_(-1), gridSelection_(-1), lastFrame_(0), gridThumbs_(0), cardWasUnavailable_(false),
                       drawnPi_(-1), drawnLevel_(0), drawnX_(0), drawnY_(0), drawnInfo_(false),
                       drawnSource_(0), failedPi_(-1), triedThumb_(-1),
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
            if (redrawGrid) {
                c.clear(kBlack);
                gridThumbs_ = 0;
            }
            int loads = LOADS_PER_FRAME;
            drawGrid(c, g, m, n, &loads, redrawGrid);
            if (!previewPending_) {
                const int remaining = n - page() * PER_PAGE;
                const int cells = remaining < PER_PAGE ? remaining : PER_PAGE;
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
            if (redrawGrid || gridSelection_ != sel_) drawBars(c, g, m, n, redrawGrid);
            gridCount_ = modal_ || flashing ? -1 : n;
            gridSelection_ = sel_;
        } else {
            gridCount_ = -1;
            if (!consecutive || modal_ || flashing) drawnPi_ = -1;
            if (!drawSingle(c, g, m, n)) return;
            drawBars(c, g, m, n, true);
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
    int drawnSource_, failedPi_, triedThumb_;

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

    const MediaImage *thumb(Media *m, int pi, int *budget, bool *pending) {
        mediaRef_ = m;
        const MediaImage *cached = cachedThumb(pi);
        if (cached || *budget <= 0) return cached;
        (*budget)--;
        MediaImage im = {};
        Media::PreviewState state = m->preview(pi, THUMB_W, THUMB_H, true, &im);
        *pending = state == Media::PREVIEW_LOADING;
        if (state != Media::PREVIEW_READY) return 0;
        // Already-painted grid cells live on the canvas. Keep the current
        // selection available for instant fit, even on a full page.
        const int selected = pidx(m->count());
        int used = im.w * im.h * 4, slot = -1;
        for (int i = 0; i < CACHE; i++) {
            if (!cache_[i].img.px) slot = i;
            else used += cache_[i].img.w * cache_[i].img.h * 4;
        }
        while (slot < 0 || used > CACHE_BYTES) {
            int victim = -1;
            for (int i = 0; i < CACHE; ++i) {
                if (!cache_[i].img.px || cache_[i].key == selected + 1) continue;
                if (victim < 0 || cache_[i].use < cache_[victim].use) victim = i;
            }
            if (victim < 0) { m->release(&im); return 0; }
            used -= cache_[victim].img.w * cache_[victim].img.h * 4;
            m->release(&cache_[victim].img);
            cache_[victim].img.px = 0;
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
        if (!save) c.markDirty(x, y, w, h);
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
                if (!full && !im && !focusChanged) continue;
                const int x = (k % COLS) * CELL_W + 2, y = GRID_Y + (k / COLS) * CELL_H + 2;
                const int w = CELL_W - 4, h = CELL_H - 4;
                if (im) {
                    blitCover(c, x, y, w, h, *im);
                    MediaEntry e;
                    if (m->describe(n - 1 - si, &e)) {
                        if (e.movie) playTriangle(c, x + 18, y + h - 20, 12, kWhite);
                        if (e.prot) g.text(c, GF_UI_19, x + w - g.textWidth(GF_UI_19, "잠김") - 4, y + h - 6, "잠김", kFrame, true);
                    }
                } else if (full) c.fillRect(x, y, w, h, kPlace);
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
        const int source = zoomImg_.px ? 2 : small ? 1 : previewPending_ ? 0 : -1;
        if (!im && !previewPending_) zoomReset();
        if (drawnPi_ == pi && drawnLevel_ == zoomLvl_ && drawnSource_ == source &&
            drawnX_ == zcx_ && drawnY_ == zcy_ && drawnInfo_ == infoOn_) return false;
        drawnPi_ = pi; drawnLevel_ = zoomLvl_; drawnSource_ = source;
        drawnX_ = zcx_; drawnY_ = zcy_; drawnInfo_ = infoOn_;
        c.clear(kBlack);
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
            drawPreviewRect(c, *im, sx + (im->w - width) / 2, sy + (im->h - height) / 2,
                            sw, sh, im == small && previewPending_);
        } else if (!movie && !previewPending_) message(c, g, "미리보기 없음");
        if (movie) {
            c.fillRect(PANEL_W / 2 - 34, PANEL_H / 2 - 34, 68, 68, rgba(0, 0, 0, 120));
            playTriangle(c, PANEL_W / 2 - 2, PANEL_H / 2, 24, kWhite);
        }
        return true;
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
    void drawPreviewRect(Canvas &c, const MediaImage &im, int sx, int sy, int sw, int sh, bool temporary) {
        long a = (long)sw * 1000 / sh;                              // aspect in logical space
        int lw, lh;
        if (a >= 853L * 1000 / 480) { lw = 853; lh = (int)(853L * 1000 / a); } else { lh = 480; lw = (int)(480L * a / 1000); }
        int dw = LX(lw), dx = (PANEL_W - dw) / 2, dy = (PANEL_H - lh) / 2;
        blit(c, dx, dy, dw, lh, im, sx, sy, sw, sh, temporary);
    }

    void infoLine(char *out, int outN, const MediaEntry &e, int n) {
        char extra[24] = ""; if (e.raw) snprintf(extra, sizeof extra, "   RAW"); 
        snprintf(out, outN, "%d-%04d    %d / %d%s%s", e.folderNo, e.fileNo % 10000, sel_ + 1, n, extra, e.prot ? "   [잠김]" : "");
    }

    void drawBars(Canvas &c, const Gfx &g, Media *m, int n, bool footer) {
        MediaEntry e;
        bool ok = m->describe(pidx(n), &e);
        if (grid_) c.fillRect(0, 0, PANEL_W, TOP_H, kBlack);
        else       { c.fillRect(0, 0, PANEL_W, TOP_H, rgba(0, 0, 0, 120)); c.fillRect(0, PANEL_H - 32, PANEL_W, 32, rgba(0, 0, 0, 120)); }
        if (ok) {
            char line[64];
            if (e.movie && !e.durationSec) snprintf(line, sizeof line, "%s    %d / %d", e.name, sel_ + 1, n);
            else if (e.movie) snprintf(line, sizeof line, "%s    %d / %d   %d:%02d", e.name, sel_ + 1, n, e.durationSec / 60, e.durationSec % 60);
            else         infoLine(line, sizeof line, e, n);
            g.text(c, GF_UI_20, 10, 25, line, kWhite, !grid_);
        }
        if (!footer) return;
        const char *h = "좌우 이동   위 인덱스   OK 정보   T 확대   삭제   재생 나가기";
        if (zoomLvl_ > 0) h = "방향 이동   T 확대   W 축소   OK 원래대로   재생 나가기";
        else if (grid_) h = "방향/다이얼 선택   OK 보기   재생 나가기";
        else if (ok && e.movie) h = "OK 재생   좌우 이동   위 인덱스   삭제   재생 나가기";
        else if (ok && e.panorama) h = "OK 스크롤   좌우 이동   위 인덱스   삭제   재생 나가기";
        g.text(c, GF_UI_19, 10, PANEL_H - 10, h, kHint, !grid_);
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
