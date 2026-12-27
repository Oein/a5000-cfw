// M2 core: the main MENU as a cascade / miller 3-column list (user decision: no tiles).
//   [category rail] | [group list with number badges] | [item list: label ... value]
// The three columns are always visible and the hierarchy stacks to the right, exactly like Track A's
// MainMenu (the golden: test/golden/menu__cascade__*.png, 853x480 app pixels). Layout is done in the
// 853-wide LOGICAL space and squeezed X*0.75 to the 640x480 panel (LX()); fonts are pre-squeezed.
//   - Inventory: kMenuCats/kMenuGroups/kMenuItems (menu_gen.cpp, generated from tools/a5000_menu.py):
//     every stock ILCE-5000 menu item, with the stock option set (docs/RE/menu/0012).
//   - Navigation (abstract actions only): UP/DOWN move inside the focused column, RIGHT/CONFIRM go
//     deeper (CONFIRM on an item opens its value picker), LEFT goes back a column, BACK = LEFT (closes
//     at the rail), MENU closes. Item scrolling flows across groups/categories and skips disabled rows.
//   - Value picker (ENUM/BOOL/RANGE/PREF): UP/DOWN select, CONFIRM commits, LEFT/BACK/MENU cancels.
//   - Values: every ENUM row shows the engine's current value (CameraModel::readOption) and greys rows /
//     options exactly where the stock menu does (CameraModel::itemAvail). A commit is the stock Element's
//     setValue (CameraModel::applySetting); the row then shows what the engine read back.
//   - Hand-off rows (MT_ACTION): the stock item's own screen runs (stock execProc / openView); our menu
//     steps back and resumes, re-read, when the stock screen closes.
// No platform headers: only uicore canvas/gfx/model.
#include "uicore/screen.h"
#include "uicore/app.h"
#include "uicore/canvas.h"
#include "uicore/camera_model.h"
#include "uicore/gfx.h"
#include "uicore/menu_gen.h"
#include "uicore/left_rail.h"
#include "uicore/log.h"
#include "../widgets/text_input.h"
#include "wifi.h"
#include "nfc.h"
#include "menu_actions.h"
#include "menu_picker_labels.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace uicore {
namespace {

// ---- Track A MainMenu palette ----
const Color kBg       = { 0, 0, 0, 255 };
const Color kSel      = { 0xD3, 0x41, 0x00, 255 };   // focused-column selection (Sony active #D34100)
const Color kSelDim   = { 0x4a, 0x4a, 0x4a, 255 };   // selection in a non-focused column (neutral grey)
const Color kAccent   = { 0xff, 0x9a, 0x2e, 255 };
const Color kDim      = { 0xb9, 0xbc, 0xc0, 255 };
const Color kDisabled = { 0x5a, 0x5d, 0x62, 255 };
const Color kRule     = { 0x3a, 0x3d, 0x42, 255 };
const Color kWhite    = { 255, 255, 255, 255 };
const Color kMoreCol  = { 0x8a, 0x8d, 0x92, 255 };
const Color kCardBg   = { 0x20, 0x22, 0x26, 255 };
const Color kCardLine = { 0x44, 0x47, 0x4c, 255 };

// ---- logical (853x480) geometry measured from the golden ----
enum {
    TOP_RULE_Y = 50, BOT_RULE_Y = 443, BODY_TOP = 52, BODY_H = 391,   // content y 52..442
    ROW_PITCH = 51, ROW_TOP = 59, MORE_H = 20, VIS = 6,
    RAIL_W_FOCUS = 57, RAIL_COL_FOCUS = 65, RAIL_BIG = 102,
    COL_B_W = 333
};

// ------------------------------------------------------------------ helpers
inline Color shade(unsigned argb, int num, int den) {          // 0xRRGGBB scaled
    Color c = { (u8)(((argb >> 16) & 0xff) * num / den), (u8)(((argb >> 8) & 0xff) * num / den),
                (u8)((argb & 0xff) * num / den), 255 };
    return c;
}
inline Color rgbOf(unsigned argb) { return shade(argb, 1, 1); }

inline void fillL(Canvas &c, int x0, int y0, int x1, int y1, Color col) {   // logical x, x1 exclusive
    int p0 = LX(x0), p1 = LX(x1);
    if (p1 > p0 && y1 > y0) c.fillRect(p0, y0, p1 - p0, y1 - y0, col);
}

// UTF-8 aware truncation: keep whole characters so the text fits maxPx physical pixels.
void fitText(const Gfx &g, int font, const char *s, int maxPx, char *out, int outN) {
    int n = (int)strlen(s);
    if (n >= outN) n = outN - 1;
    memcpy(out, s, n); out[n] = 0;
    while (n > 0 && g.textWidth(font, out) > maxPx) {
        n--;
        while (n > 0 && (out[n] & 0xC0) == 0x80) n--;   // back to a character boundary
        out[n] = 0;
    }
}

// ------------------------------------------------------------------ vector shapes (rail icons, chevrons)
enum ShapeKind { SH_DISC, SH_RING, SH_RRECT, SH_RRECT_STROKE, SH_ARC, SH_POLY, SH_LINE };
struct Shape {
    int kind;
    float a, b, c, d, e, f, g;     // params, per kind (see inShape)
    const float *pts; int npts;    // SH_POLY: x,y pairs
};

float sdRR(float px, float py, float x0, float y0, float x1, float y1, float r) {
    float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f, hx = (x1 - x0) * 0.5f - r, hy = (y1 - y0) * 0.5f - r;
    float qx = fabsf(px - cx) - hx, qy = fabsf(py - cy) - hy;
    float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0, m = qx > qy ? qx : qy;
    return sqrtf(ox * ox + oy * oy) + (m < 0 ? m : 0) - r;
}

float segDist(float px, float py, float x0, float y0, float x1, float y1) {
    float dx = x1 - x0, dy = y1 - y0, l2 = dx * dx + dy * dy;
    float t = l2 > 0 ? ((px - x0) * dx + (py - y0) * dy) / l2 : 0;
    if (t < 0) t = 0; else if (t > 1) t = 1;
    float qx = x0 + t * dx - px, qy = y0 + t * dy - py;
    return sqrtf(qx * qx + qy * qy);
}

bool inShape(const Shape &s, float x, float y) {
    switch (s.kind) {
        case SH_DISC: { float dx = x - s.a, dy = y - s.b; return dx * dx + dy * dy <= s.c * s.c; }
        case SH_RING: { float dx = x - s.a, dy = y - s.b, d = sqrtf(dx * dx + dy * dy); return fabsf(d - s.c) <= s.d * 0.5f; }
        case SH_RRECT: return sdRR(x, y, s.a, s.b, s.c, s.d, s.e) <= 0;
        case SH_RRECT_STROKE: return fabsf(sdRR(x, y, s.a, s.b, s.c, s.d, s.e)) <= s.f * 0.5f;
        case SH_LINE: return segDist(x, y, s.a, s.b, s.c, s.d) <= s.e * 0.5f;
        case SH_ARC: {   // a,b centre; c radius; d stroke; e start deg (y down, clockwise); f sweep deg; round caps
            float dx = x - s.a, dy = y - s.b, d = sqrtf(dx * dx + dy * dy);
            float hw = s.d * 0.5f;
            float a0 = s.e * 3.14159265f / 180.0f, a1 = (s.e + s.f) * 3.14159265f / 180.0f;
            if (fabsf(d - s.c) <= hw) {
                float ang = atan2f(dy, dx) * 180.0f / 3.14159265f - s.e;
                while (ang < 0) ang += 360.0f;
                while (ang >= 360.0f) ang -= 360.0f;
                if (ang <= s.f) return true;
            }
            float ex0 = s.a + cosf(a0) * s.c, ey0 = s.b + sinf(a0) * s.c;
            float ex1 = s.a + cosf(a1) * s.c, ey1 = s.b + sinf(a1) * s.c;
            return (x - ex0) * (x - ex0) + (y - ey0) * (y - ey0) <= hw * hw ||
                   (x - ex1) * (x - ex1) + (y - ey1) * (y - ey1) <= hw * hw;
        }
        case SH_POLY: {
            bool in = false;
            int n = s.npts;
            for (int i = 0, j = n - 1; i < n; j = i++) {
                float xi = s.pts[i * 2], yi = s.pts[i * 2 + 1], xj = s.pts[j * 2], yj = s.pts[j * 2 + 1];
                if (((yi > y) != (yj > y)) && (x < (xj - xi) * (y - yi) / (yj - yi) + xi)) in = !in;
            }
            return in;
        }
    }
    return false;
}

// Rasterise a union of shapes (logical coordinates, origin = (ox,oy)), optionally rotated by rotDeg about
// (cx,cy), supersampled 4x4, white at `alpha` over what is already on the canvas.
void rasterShapes(Canvas &c, const Shape *sh, int n, int x0, int y0, int x1, int y1,
                  float rotDeg, float rcx, float rcy, int alpha, Color col) {
    float cs = cosf(rotDeg * 3.14159265f / 180.0f), sn = sinf(rotDeg * 3.14159265f / 180.0f);
    int px0 = LX(x0), px1 = LX(x1);
    // Single-sample point test. 4x4 supersampling (16 point-in-shape tests + softfp
    // math per pixel, x7 icons, every frame) was ~hundreds of ms on the a5000's single
    // slow CPU -- fine on the dev host where this was tuned, far too slow here. One
    // sample is aliased but ~16x cheaper; the icons stay legible.
    for (int py = y0; py < y1; py++) {
        if ((py & 3) == 0) beat();              // liveness inside a large icon (input/0004 s8)
        for (int px = px0; px < px1; px++) {
            float lx = (px + 0.5f) * 4.0f / 3.0f;
            float ly = py + 0.5f;
            if (rotDeg != 0) {                  // inverse of the shape rotation
                float dx = lx - rcx, dy = ly - rcy;
                lx = rcx + dx * cs - dy * sn; ly = rcy + dx * sn + dy * cs;
            }
            for (int k = 0; k < n; k++) if (inShape(sh[k], lx, ly)) {
                c.setPixel(px, py, rgba(col.r, col.g, col.b, (u8)alpha));
                break;
            }
        }
    }
}

// Category icons = Track A MenuIcons (white, drawn; every icon fills +-U around the cell centre).
void drawCatIcon(Canvas &c, int kind, int cx0, int cy0, int cw, int ch, int alpha) {
    float cx = cx0 + cw * 0.5f, cy = cy0 + ch * 0.5f;
    float U = 0.2156f * ch;                     // Track A: 0.44 * (0.75*s - 2*0.13*s) squeezed back by the LCD stretch
    float sw = U * 0.18f; if (sw < 1.6f) sw = 1.6f;
    Shape sh[12]; int n = 0;
    float poly[24];
    float rot = 0;
    memset(sh, 0, sizeof sh);
    switch (kind) {
        case MI_CAMERA: {
            sh[n].kind = SH_RRECT_STROKE; sh[n].a = cx - U; sh[n].b = cy - U * 0.55f; sh[n].c = cx + U; sh[n].d = cy + U * 0.78f; sh[n].e = U * 0.2f; sh[n].f = sw; n++;
            sh[n].kind = SH_RRECT; sh[n].a = cx - U * 0.42f; sh[n].b = cy - U * 0.82f; sh[n].c = cx - U * 0.02f; sh[n].d = cy - U * 0.5f; sh[n].e = 0; n++;
            sh[n].kind = SH_RING; sh[n].a = cx; sh[n].b = cy + U * 0.14f; sh[n].c = U * 0.42f; sh[n].d = sw; n++;
            sh[n].kind = SH_DISC; sh[n].a = cx; sh[n].b = cy + U * 0.14f; sh[n].c = U * 0.15f; n++;
            break;
        }
        case MI_GEAR: {
            for (int i = 0; i < 8; i++) {
                float a = 3.14159265f * 2 * i / 8;
                sh[n].kind = SH_DISC; sh[n].a = cx + cosf(a) * U; sh[n].b = cy + sinf(a) * U; sh[n].c = sw; n++;
            }
            sh[n].kind = SH_RING; sh[n].a = cx; sh[n].b = cy; sh[n].c = U * 0.62f; sh[n].d = sw; n++;
            sh[n].kind = SH_DISC; sh[n].a = cx; sh[n].b = cy; sh[n].c = U * 0.24f; n++;
            break;
        }
        case MI_WIFI: {
            float by = cy + U * 0.72f;
            for (int i = 1; i <= 3; i++) {
                sh[n].kind = SH_ARC; sh[n].a = cx; sh[n].b = by; sh[n].c = U * (i / 3.0f); sh[n].d = sw; sh[n].e = 225; sh[n].f = 90; n++;
            }
            sh[n].kind = SH_DISC; sh[n].a = cx; sh[n].b = by; sh[n].c = sw * 0.9f; n++;
            break;
        }
        case MI_GRID: {
            float cell = U * 0.78f, gap = U * 0.28f;
            float x0 = cx - gap / 2 - cell, y0 = cy - gap / 2 - cell;
            for (int ix = 0; ix < 2; ix++) for (int iy = 0; iy < 2; iy++) {
                float x = x0 + ix * (cell + gap), y = y0 + iy * (cell + gap);
                sh[n].kind = SH_RRECT; sh[n].a = x; sh[n].b = y; sh[n].c = x + cell; sh[n].d = y + cell; sh[n].e = cell * 0.22f; n++;
            }
            break;
        }
        case MI_PLAY: {
            poly[0] = cx - U * 0.6f; poly[1] = cy - U; poly[2] = cx - U * 0.6f; poly[3] = cy + U; poly[4] = cx + U * 0.92f; poly[5] = cy;
            sh[n].kind = SH_POLY; sh[n].pts = poly; sh[n].npts = 3; n++;
            break;
        }
        case MI_STAR: {
            for (int i = 0; i < 10; i++) {
                float a = -3.14159265f / 2 + 3.14159265f * i / 5;
                float rr = (i % 2 == 0) ? U : U * 0.42f;
                poly[i * 2] = cx + cosf(a) * rr; poly[i * 2 + 1] = cy + sinf(a) * rr;
            }
            sh[n].kind = SH_POLY; sh[n].pts = poly; sh[n].npts = 10; n++;
            break;
        }
        case MI_WRENCH: {   // shapes in the un-rotated frame; rasterShapes undoes the -42 deg canvas rotation
            float hw = U * 0.34f;
            sh[n].kind = SH_RRECT; sh[n].a = cx - hw; sh[n].b = cy - U * 0.15f; sh[n].c = cx + hw; sh[n].d = cy + U; sh[n].e = hw; n++;
            sh[n].kind = SH_ARC; sh[n].a = cx; sh[n].b = cy - U * 0.38f; sh[n].c = U * 0.62f; sh[n].d = sw * 1.25f; sh[n].e = 110; sh[n].f = 300; n++;
            rot = 42.0f;   // screen -> shape = rotate by +42
            break;
        }
    }
    int r = (int)(U + sw + 2);
    rasterShapes(c, sh, n, (int)(cx - r - 2), (int)(cy - r - 2), (int)(cx + r + 3), (int)(cy + r + 3), rot, cx, cy, alpha, kWhite);
}

void drawChevron(Canvas &c, float cx, float cy, float h, float w, Color col) {   // thin "›"
    Shape sh[2]; memset(sh, 0, sizeof sh);
    sh[0].kind = SH_LINE; sh[0].a = cx - w * 0.5f; sh[0].b = cy - h * 0.5f; sh[0].c = cx + w * 0.5f; sh[0].d = cy; sh[0].e = 1.7f;
    sh[1].kind = SH_LINE; sh[1].a = cx + w * 0.5f; sh[1].b = cy; sh[1].c = cx - w * 0.5f; sh[1].d = cy + h * 0.5f; sh[1].e = 1.7f;
    rasterShapes(c, sh, 2, (int)(cx - w - 2), (int)(cy - h), (int)(cx + w + 3), (int)(cy + h), 0, 0, 0, col.a, col);
}

// ------------------------------------------------------------------ menu value model
// Hand-off description of an MT_ACTION row (menu_actions.h): the stock item's own screen.
bool handoffOf(const MenuItem &it, MenuActionDesc *d) {
    static char argBuf[MENU_ITEMS][8];
    memset(d, 0, sizeof *d);
    if (it.type != MT_ACTION) return false;
    d->kind = MAK_OPEN_VIEW; d->title = it.label;
    switch (it.route) {
        case MR_STOCK_ITEM: {
            int i = (int)(&it - kMenuItems);
            snprintf(argBuf[i], sizeof argBuf[i], "%d", it.group);
            d->sysAction = SYS_STOCK_ITEM; d->arg = argBuf[i]; d->group = it.group;
            if (it.group == 184) { d->sysAction = SYS_FOCUS_VIEW; d->arg = "magnifier"; }
            return true;
        }
        case MR_VIEW: d->sysAction = SYS_OPEN_VIEW; d->arg = it.arg; d->group = -1; return true;
        case MR_APP:  d->kind = MAK_APP_LAUNCH; d->sysAction = SYS_LAUNCH_APP; d->arg = 0; d->group = -1; return true;
    }
    return false;
}

// Track A valueLabel fallback: pretty(raw)
void prettyOf(const char *raw, char *out, int n) {
    int i = 0;
    for (; raw[i] && i < n - 1; i++) out[i] = (raw[i] == '-' || raw[i] == '_') ? ' ' : raw[i];
    out[i] = 0;
    if (out[0] >= 'a' && out[0] <= 'z') out[0] = (char)(out[0] - 'a' + 'A');
}

class MenuScreen : public Screen {
public:
    explicit MenuScreen(bool atShootMode) : focus_(atShootMode ? 2 : 0), cat_(0), group_(0), item_(0), modal_(false), folderScope_(false), valSel_(0), n_(0), synced_(false), handoff_(false), lastFrame_(0),
                   pFocus_(-1), pCat_(-1), pGroup_(-1), pItem_(-1), pStartI_(-1), pPickerSel_(-1), dirty_(true), pending_(), applyUnconfirmed_(false),
                   actModal_(AMK_NONE), confirmSel_(0), cardSess_(0), cardSync_(false), offRefused_(false) {
        for (int i = 0; i < MENU_ITEMS; i++) {
            strncpy(val_[i], kMenuItems[i].def, sizeof val_[i] - 1); val_[i][sizeof val_[i] - 1] = 0;
            avail_[i] = AV_UNKNOWN;
        }
        toast_[0] = 0; memset(&actDesc_, 0, sizeof actDesc_);
        prepGen_ = 0; rowMode_ = -1; app_ = 0; memset(fresh_, 0, sizeof fresh_);
        memset(verifyOnOpen_, 0, sizeof verifyOnOpen_);
        for (int g = 0; atShootMode && g < nGroups(0); g++)
            for (int i = 0; i < nItems(0, g); i++) if (isShootMode(itemIdx(0, g, i))) { group_ = g; item_ = i; }
    }
    static bool isShootMode(int idx) { return !strcmp(kMenuItems[idx].key, "shoot-mode"); }
    const char *title() const { return "MENU"; }
    Context context() const { return CTX_MENU; }

    // ---------------------------------------------------------- model queries
    const MenuGroup &grp(int cat, int g) const { return kMenuGroups[kMenuCats[cat].firstGroup + g]; }
    int itemIdx(int cat, int g, int i) const { return grp(cat, g).first + i; }
    int nGroups(int cat) const { return kMenuCats[cat].nGroups; }
    int nItems(int cat, int g) const { return grp(cat, g).count; }
    int curItem() const { return itemIdx(cat_, group_, item_); }

    // Rows are read from the camera model lazily (input/0004): opening the menu only starts the stock
    // menu's preparation and marks every row stale; a row's stock availability and live value are read
    // the first time it is drawn or tested (disabled / valueText / openable), so an open or a re-sync
    // costs the rows on screen, not all MENU_ITEMS through CVPDM (measured 7.5-15 s on the emulator
    // under load for the full pass, the worker -- and our input heartbeat -- stalled for all of it).
    void syncFromModel(App &app) {
        app_ = &app;
        if (!app.model().online()) return;
        app.model().menuOpened();       // the stock menu's own preparation first (availability as in stock)
        prepGen_ = app.model().menuPrepGen();
        memset(fresh_, 0, sizeof fresh_);
    }
    void refreshModelRows(App &app) {
        if (!app.model().online()) return;
        // The engine finishes a mode change seconds after the stock mode screen closes, and the mode
        // decides which rows are greyed and the aspect and quality shown: re-read the rows as each arrives.
        const CameraState &s = app.model().state();
        int mode = 0, quality = 0; s.get(SET_EXPOSURE_MODE, &mode); s.get(SET_STORAGE_FMT, &quality);
        mode = (mode * 8 + s.modeMark * 2 + s.superiorAuto) * 256 + (s.aspectRaw & 15) * 16 + (quality & 15);
        int generation = app.model().menuPrepGen();
        if (generation == prepGen_ && mode == rowMode_) return;
        prepGen_ = generation;
        rowMode_ = mode;
        memset(fresh_, 0, sizeof fresh_);
        dirty_ = true;
    }
    void ensure(int i, bool verify = false) const {
        if (i < 0 || i >= MENU_ITEMS || (fresh_[i] && !verify) || !app_ || !app_->model().online()) return;
        fresh_[i] = 1;
        avail_[i] = app_->model().itemAvail(i, -1);
        const MenuItem &it = kMenuItems[i];
        const bool playbackSetting = it.group == 110 || it.group == 111;   // the other playback rows are jobs
        if ((it.type == MT_ENUM && (it.route != MR_PB || playbackSetting)) || (it.type == MT_ACTION && it.nOpts > 0)) {
            const CameraModel &model = app_->model();
            const int verified = verify ? model.readOptionForConfirmation(i) : -1;
            cacheOption(i, verified >= 0 ? verified : model.readOption(i));
            if (verify && verified + 1 == verifyOnOpen_[i]) verifyOnOpen_[i] = 0;
        }
        beat();                         // keep the input heartbeat fresh between rows (input/0004)
    }
    bool cacheOption(int item, int option) const {
        char raw[24] = "", label[48];
        if (option >= 0 && option < optCount(item)) optAt(item, option, raw, label);
        else if (kMenuItems[item].group < 0) return false;
        if (!strcmp(val_[item], raw)) return false;
        strncpy(val_[item], raw, sizeof val_[item] - 1);
        val_[item][sizeof val_[item] - 1] = 0;
        return true;
    }
    // A row the user cannot open here: the stock menu greys or hides it in the current state.
    bool disabled(int idx) const {
        ensure(idx);
        const MenuItem &it = kMenuItems[idx];
        if (it.flags & MF_DISABLED) return true;
        return avail_[idx] == AV_GREYED || avail_[idx] == AV_HIDDEN;
    }

    void valueText(int idx, char *out, int n) const {
        ensure(idx);
        const MenuItem &it = kMenuItems[idx];
        if (it.type == MT_ACTION) {
            const char *now = isShootMode(idx) && app_ ? shootModeLabel(app_->model().state()) : 0;
            for (int i = 0; i < it.nOpts && !now; i++) if (val_[idx][0] && !strcmp(it.opts[i].raw, val_[idx])) now = it.opts[i].label;
            snprintf(out, n, "%s", now ? now : "\xe2\x96\xb6");   // else: stock screen hand-off
            return;
        }
        if (it.type == MT_INFO) { snprintf(out, n, "%s", it.def[0] ? it.def : "--"); return; }
        if (it.type == MT_TODO) { snprintf(out, n, "\xe2\x80\x94"); return; }
        if (it.type == MT_EXP) {
            if (!(it.flags & MF_EXP_ON)) { snprintf(out, n, "\xec\x8b\xa4\xed\x97\x98(\xeb\xb9\x84\xed\x99\x9c\xec\x84\xb1)"); return; }   // "실험(비활성)"
            snprintf(out, n, "\xe2\x80\x94"); return;
        }
        const char *raw = val_[idx];
        if (!raw[0]) { snprintf(out, n, it.route == MR_PB ? "\xe2\x96\xb6" : "\xe2\x80\x94"); return; }   // PB list: no value -> hand-off mark
        for (int i = 0; i < it.nOpts; i++) if (!strcmp(it.opts[i].raw, raw)) { snprintf(out, n, "%s", it.opts[i].label); return; }
        if (it.type == MT_RANGE) { snprintf(out, n, "%s", raw); return; }
        prettyOf(raw, out, n);
    }

    // Picker option i of item idx. RANGE options are generated (rmin..rmax).
    int optCount(int idx) const {
        const MenuItem &it = kMenuItems[idx];
        if (it.type == MT_RANGE) return it.rmax >= it.rmin ? it.rmax - it.rmin + 1 : 0;
        return it.nOpts;
    }
    void optAt(int idx, int i, char (&raw)[24], char (&label)[48]) const {
        const MenuItem &it = kMenuItems[idx];
        if (it.type == MT_RANGE) { snprintf(raw, sizeof raw, "%d", it.rmin + i); snprintf(label, sizeof label, "%d", it.rmin + i); return; }
        snprintf(raw, sizeof raw, "%s", it.opts[i].raw);
        const char *text = it.opts[i].label;
        if (folderScope_ && it.route == MR_PB) {
            if ((it.group == 109 || it.group == 116) && i == 1) text = "이 폴더의 전체";
            if (it.group == 116 && i == 2) text = "이 폴더의 전체 취소";
        }
        snprintf(label, sizeof label, "%s", text);
    }
    bool openable(int idx) const {
        const MenuItem &it = kMenuItems[idx];
        if (disabled(idx)) return false;
        if (it.type == MT_INFO || it.type == MT_ACTION || it.type == MT_TODO) return false;
        if (it.type == MT_EXP && !(it.flags & MF_EXP_ON)) return false;   // gated: no modal, no apply
        return optCount(idx) > 0;
    }

    bool allowsRemoteAction(Action a) const {
        if (a == ACT_BACK || a == ACT_MENU || a == ACT_NAV_LEFT) return true;
        if (actModal_ != AMK_NONE) return false;
        if (a == ACT_NAV_UP || a == ACT_NAV_DOWN) return true;
        // Enter navigation columns only. The item column can launch native
        // actions or open a picker whose confirmation would save a setting.
        return (a == ACT_CONFIRM || a == ACT_NAV_RIGHT) && !modal_ && focus_ < 2;
    }

    // ---------------------------------------------------------- input
    void onAction(Action a, int value, App &app) {
        if (!synced_) { syncFromModel(app); synced_ = true; }
        if (!app.pickerActionAllowed()) return;
        refreshModelRows(app);
        if (a == ACT_DIAL_MAIN_CW || a == ACT_DIAL_SUB_CW) a = ACT_NAV_DOWN;
        if (a == ACT_DIAL_MAIN_CCW || a == ACT_DIAL_SUB_CCW) a = ACT_NAV_UP;
        if (actModal_ != AMK_NONE) { actModalAction(a, app); return; }
        if (modal_) { pickerAction(a, app); return; }
        switch (a) {
            case ACT_NAV_UP:    move(-1); break;
            case ACT_NAV_DOWN:  move(+1); break;
            case ACT_NAV_RIGHT:
            case ACT_CONFIRM:   deeper(app); break;
            case ACT_NAV_LEFT:  if (focus_ > 0) focus_--; break;
            case ACT_BACK:      if (focus_ > 0) focus_--; else app.popScreen(); break;
            case ACT_MENU:      app.popScreen(); break;
            default: break;
        }
    }

    void clampSel() {
        if (group_ >= nGroups(cat_)) group_ = 0;
        if (item_ >= nItems(cat_, group_)) item_ = 0;
    }

    void move(int d, int guard = 0) {
        if (focus_ == 0) {
            cat_ = (cat_ + d + MENU_CATS) % MENU_CATS; group_ = 0; item_ = 0;
        } else if (focus_ == 1) {
            int n = nGroups(cat_); group_ = (group_ + d + n) % n; item_ = 0;
        } else {
            // items flow across group and category boundaries (one big scroll, Sony style)
            int next = item_ + d;
            if (next >= nItems(cat_, group_)) {
                if (group_ < nGroups(cat_) - 1) { group_++; item_ = 0; }
                else { cat_ = (cat_ + 1) % MENU_CATS; group_ = 0; item_ = 0; }
            } else if (next < 0) {
                if (group_ > 0) { group_--; item_ = nItems(cat_, group_) - 1; }
                else { cat_ = (cat_ - 1 + MENU_CATS) % MENU_CATS; group_ = nGroups(cat_) - 1; item_ = nItems(cat_, group_) - 1; }
            } else item_ = next;
            if (disabled(curItem()) && guard < 512) move(d, guard + 1);   // skip rows the stock menu greys
        }
    }

    void deeper(App &app) {
        if (focus_ < 2) {
            focus_++;
            if (focus_ == 2 && disabled(curItem())) move(1);
            return;
        }
        int idx = curItem();
        const MenuItem &it = kMenuItems[idx];
        // The deferred write may become visible after this row was cached or its chooser closed.
        if (verifyOnOpen_[idx]) {
            ensure(idx, true);
            dirty_ = true;
        }
        if (disabled(idx)) return;
        if (isShootMode(idx)) { app.openModeGrid(); return; }
        if (Screen *picker = createShootingSettingPicker(app, idx)) {
            dirty_ = true;
            synced_ = false;
            app.pushScreen(picker);
            return;
        }
        // Format waits for the end of a card session (startAction asks for it or refuses).
        const int session = app.model().state().cardSession;
        if (it.type == MT_ACTION && !(it.group == 145 && session != CARD_NONE && session != CARD_DETACHED)) {
            Screen *operation = createEditorScreen(app, it.group);
            if (operation || (operation = createOperationScreen(app, it.group))) {
                synced_ = false;
                app.pushScreen(operation);
                return;
            }
            if (operationKnown(it.group)) {               // never fall back to the Sony screen
                actDesc_ = MenuActionDesc();
                actDesc_.title = it.label;
                snprintf(toast_, sizeof toast_, "%s", "지금은 사용할 수 없습니다");
                actModal_ = AMK_TOAST;
                dirty_ = true;
                return;
            }
        }
        if (it.group == 154 && app.camera()) {
            int major, minor;
            if (app.camera()->firmwareVersion(major, minor)) {
                actDesc_ = MenuActionDesc();
                actDesc_.title = it.label;
                snprintf(toast_, sizeof toast_, "ILCE-5000   Ver. %d.%02d", major, minor);
                actModal_ = AMK_TOAST;
                dirty_ = true;
                return;
            }
        }
        if (it.group == 113 || it.group == 114 || it.group == 115) {
            openGallery(app, it.group == 113 ? GALLERY_SLIDE : it.group == 114 ? GALLERY_ROTATE : GALLERY_ENLARGE);
            return;
        }
        if (it.group == 217) {       // the camera sends 4K stills to a 4K HDMI display only
            actDesc_ = MenuActionDesc();
            actDesc_.title = it.label;
            snprintf(toast_, sizeof toast_, "4K 지원 TV를 HDMI로 연결한 뒤 사용하세요");
            actModal_ = AMK_TOAST;
            dirty_ = true;
            return;
        }
        { MenuActionDesc d; if (handoffOf(it, &d)) { startAction(app, d); return; } }
        if (!openable(idx)) return;
        folderScope_ = false;
        if (it.route == MR_PB && (it.group == 109 || it.group == 116)) {
            int viewItem = menuItemIndex("view-mode");
            int option = app.model().readOption(viewItem);
            if (option >= 0 && option < kMenuItems[viewItem].nOpts) {
                int code = kMenuItems[viewItem].opts[option].eng;
                folderScope_ = code == 9 || code == 10;  // stock still and MP4 folder views
            }
        }
        n_ = optCount(idx);
        valSel_ = 0;
        char raw[24], lab[48];
        for (int i = 0; i < n_ && i < MAX_OPTS; i++) {
            optAv_[i] = app.model().itemAvail(idx, i);
            beat();
        }
        for (int i = 0; i < n_; i++) { optAt(idx, i, raw, lab); if (!strcmp(raw, val_[idx])) { valSel_ = i; break; } }
        if (it.route == MR_PB) {
            int option = app.model().readOption(idx);
            if (option >= 0 && option < n_) valSel_ = option;
        }
        if (optHidden(valSel_)) {
            int first = 0;
            while (first < n_ && optHidden(first)) ++first;
            if (first == n_) return;
            valSel_ = first;
        }
        applyUnconfirmed_ = false;
        modal_ = n_ > 0;
    }

    struct PickerRows {
        const MenuScreen *screen;
        int item;
        bool localized;
        char title[48];
        mutable char raw[24], label[48];
    };

    static LeftRailRow pickerRow(const void *context, int, int row) {
        const PickerRows &rows = *static_cast<const PickerRows *>(context);
        const MenuScreen &menu = *rows.screen;
        menu.optAt(rows.item, row, rows.raw, rows.label);
        const char *label = rows.localized ? rows.label : menuPickerEnglish(rows.label);
        if (!label) {
            snprintf(rows.label, sizeof rows.label, "Option %d", row + 1);
            label = rows.label;
        }
        LeftRailRow item = { label, -1, !menu.optOff(row),
                             !strcmp(rows.raw, menu.val_[rows.item]), !menu.optHidden(row), false };
        return item;
    }

    LeftRail pickerRail(PickerRows &rows, bool localized) const {
        rows.screen = this;
        rows.item = curItem();
        LeftRail rail = LeftRail();
        rows.localized = localized;
        const MenuItem &item = kMenuItems[rows.item];
        if (!localized) prettyOf(item.key, rows.title, sizeof rows.title);
        rail.title = localized ? item.label : rows.title;
        rail.footer = localized ? "▲▼ 선택  ● 확정  MENU 뒤로" : "Up/Dn  OK  MENU Back";
        if (pending_.option >= 0) {
            rail.status = localized ? "설정 확인 중" : "Checking setting";
            rail.footer = localized ? "◀ / MENU 뒤로" : "Left / MENU Back";
        } else if (applyUnconfirmed_)
            rail.status = localized ? "설정 결과 확인 실패" : "Setting unconfirmed";
        rail.columns[0].count = n_;
        rail.columns[0].selected = valSel_;
        rail.columns[0].enabled = true;
        rail.columnCount = 1;
        rail.skipDisabled = true;
        rail.rowAt = pickerRow;
        rail.context = &rows;
        return rail;
    }

    void pickerAction(Action a, App &app) {
        if (pending_.option >= 0 && a != ACT_MENU && a != ACT_BACK && a != ACT_NAV_LEFT) return;
        PickerRows rows;
        LeftRail rail = pickerRail(rows, true);
        LeftRailResult result = handleLeftRail(a, rail, LEFT_RAIL_BACK_ON_LEFT);
        valSel_ = rail.columns[0].selected;
        if (result == LEFT_RAIL_CONFIRM) commit(app);
        else if (result == LEFT_RAIL_CANCEL) {
            pending_.option = -1;
            modal_ = false;
        }
    }

    void openGallery(App &app, int task) {
        synced_ = false;
        app.pushScreen(createPlaybackScreen(task));
        if (app.media()) app.media()->refresh();
    }
    // S69-S71, S77, S78: an option of a playback row is a job of our gallery (docs/RE/playback/0014).
    void playbackOption(App &app, const MenuItem &it, int code) {
        int task = GALLERY_BROWSE;
        Media *m = app.media();
        if (!m) return;
        switch (it.group) {
            case 109: task = code == 0 ? GALLERY_DELETE : GALLERY_DELETE_SET; break;
            case 110: m->setPref(PREF_VIEW_MODE, code == 8 ? VIEW_DATE : code - 9); break;
            case 111: m->setPref(PREF_INDEX_COUNT, code == 18 ? 30 : 12); break;
            case 116: task = code == 2 ? GALLERY_PROTECT : code == 4 ? GALLERY_PROTECT_SET : GALLERY_UNPROTECT_SET; break;
            case 117: task = code == 5 ? GALLERY_PRINT : code == 6 ? GALLERY_PRINT_CLEAR : GALLERY_PRINT_SETTING; break;
        }
        logf("menu: %s code %d -> gallery task %d", it.key, code, task);
        openGallery(app, task);
    }

    // A hidden option takes no space. A greyed option remains visible but cannot be selected.
    bool optHidden(int i) const { return i >= 0 && i < MAX_OPTS && optAv_[i] == AV_HIDDEN; }
    bool optOff(int i) const { return optHidden(i) || (i >= 0 && i < MAX_OPTS && optAv_[i] == AV_GREYED); }

    void commit(App &app) {
        int idx = curItem();
        char raw[24], lab[48];
        {
            const MenuItem &mi = kMenuItems[idx];
            int eng = (mi.type == MT_ENUM && valSel_ < mi.nOpts) ? mi.opts[valSel_].eng : -1;
            const int cardSession = app.model().state().cardSession;
            if (mi.group == 138 && (eng == 0 || eng == 1) && cardSession == CARD_UP) {
                MenuActionDesc d = { MAK_USB_STORAGE, SYS_USB_STORAGE, eng == 0 ? "auto" : "msc",
                                     mi.label, "카드 세션을 종료하고 USB로 연결합니다.", mi.group };
                modal_ = false;
                startAction(app, d);
                return;
            }
            if (const char *no = menuCardBlock(mi.group, eng, cardSession)) {
                snprintf(toast_, sizeof toast_, "%s", no);
                actDesc_.title = mi.label; actModal_ = AMK_TOAST; modal_ = false; dirty_ = true;
                logf("menu: %s = %d refused: card session (%s)", mi.key, eng, no);
                return;
            }
        }
        if (kMenuItems[idx].route == MR_PB) {
            modal_ = false;
            playbackOption(app, kMenuItems[idx], kMenuItems[idx].opts[valSel_].eng);
            return;
        }
        optAt(idx, valSel_, raw, lab);
        // Every picker commit goes through the generic apply path (conversion table). Catalog-backed
        // items still reach setSetting() via the default executor; the rest use the platform's routes.
        // RANGE: the number; enumerated: the option index.
        int val = (kMenuItems[idx].type == MT_RANGE) ? kMenuItems[idx].rmin + valSel_ : valSel_;
        int r = app.model().applySetting(idx, val);
        logf("menu: apply result %d", r);
        if (r == APPLY_PENDING && kMenuItems[idx].type == MT_ENUM && kMenuItems[idx].route == MR_GROUP) {
            const long now = app.nowMs();
            pending_.option = valSel_;
            pending_.generation = app.model().menuPrepGen();
            pending_.nextRead = now + 200;
            pending_.deadline = now + 5000;
            verifyOnOpen_[idx] = valSel_ + 1;
            applyUnconfirmed_ = false;
            dirty_ = true;
            logf("menu: checking %s = %s", kMenuItems[idx].key, raw);
            return;
        }
        logf("menu: set %s = %s", kMenuItems[idx].key, raw);
        verifyOnOpen_[idx] = 0;
        strncpy(val_[idx], raw, sizeof val_[idx] - 1); val_[idx][sizeof val_[idx] - 1] = 0;
        // Show what the camera actually holds now (a refused or partial apply must not leave the
        // picked label on screen). Items the platform cannot read keep the picked label.
        if (kMenuItems[idx].type != MT_RANGE) {
            int o = app.model().readOption(idx);
            if (o >= 0 && o < optCount(idx)) {
                optAt(idx, o, raw, lab);
                strncpy(val_[idx], raw, sizeof val_[idx] - 1); val_[idx][sizeof val_[idx] - 1] = 0;
            }
        }
        modal_ = false;
        synced_ = false;        // a change can move other rows (stock interlocks) -> re-read everything
        dirty_ = true;          // the item's value text changed -> force a full redraw
        // Lock-on AF On continues with the target; On (Shooting Start) waits for the shutter.
        if (r == APPLY_OK && kMenuItems[idx].group == 29 && kMenuItems[idx].opts[val].eng == 1)
            if (Screen *aim = createLockOnScreen(app)) app.pushScreen(aim);
    }

    void update(App &app) {
        if (pending_.option < 0) return;
        CameraModel &model = app.model();
        const int item = curItem();
        const long now = app.nowMs();
        // Let the next idle heartbeat take the final sample, but never resume an old verification
        // after a long worker stall or another screen covered this menu.
        if (now > pending_.deadline + 500 || !model.online() || app.stockScreenOpen() ||
            model.menuPrepGen() != pending_.generation) {
            pending_.option = -1;
            applyUnconfirmed_ = true;
            dirty_ = true;
            return;
        }
        if (now < pending_.nextRead && now < pending_.deadline) return;
        pending_.nextRead = now + 250;
        const int current = model.readOptionForConfirmation(item);
        beat();
        dirty_ |= cacheOption(item, current);
        if (current == pending_.option && model.itemAvail(item, -1) == AV_OK &&
            model.itemAvail(item, current) == AV_OK) {
            logf("menu: confirmed %s option %d", kMenuItems[item].key, current);
            pending_.option = -1;
            verifyOnOpen_[item] = 0;
            modal_ = false;
            synced_ = false;
            dirty_ = true;
        } else if (now >= pending_.deadline) {
            logf("menu: %s option %d unconfirmed, current %d", kMenuItems[item].key, pending_.option, current);
            pending_.option = -1;
            applyUnconfirmed_ = true;
            dirty_ = true;
        }
    }

    // ---------------------------------------------------------- app-launch / action items
    // deeper() lands here for a menu_actions row. Safe actions (app launch / openView / model
    // toggle) run at once; destructive ones (format/reset/db-recover/delete) open a confirm modal
    // and run only when BOTH the user confirms AND menuActionGateEnabled() (CLAUDE.md s1 brick-0).
    bool startAction(App &app, const MenuActionDesc &d) {
        actDesc_ = d;
        const int cardSession = app.model().state().cardSession;
        if (d.group == 145 && cardSession == CARD_UP) {
            actDesc_.kind = MAK_END_CARD_SESSION;
            actDesc_.sysAction = SYS_END_CARD_SESSION;
            actDesc_.arg = 0;
            actDesc_.confirm = "카드 세션을 종료합니다.";
            confirmSel_ = 0;
            actModal_ = AMK_CONFIRM;
            dirty_ = true;
            return true;
        }
        if (d.kind == MAK_USB_STORAGE) {
            confirmSel_ = 0;
            actModal_ = AMK_CONFIRM;
            dirty_ = true;
            return true;
        }
        if (const char *no = menuActionCardBlock(d, cardSession)) {
            snprintf(toast_, sizeof toast_, "%s", no);
            logf("menu-action: %s refused: card session (%s)", d.arg ? d.arg : "?", no);
            actModal_ = AMK_TOAST;
            dirty_ = true;
            return true;
        }
        if (d.kind == MAK_DESTRUCTIVE) {
            if (!menuActionGateEnabled()) {
                // Inert, exactly like Track A's EXPERIMENTAL_ENABLED: no run, explain the gate.
                snprintf(toast_, sizeof toast_,
                         "\xec\x8b\xa4\xed\x97\x98 \xeb\xaa\xa8\xeb\x93\x9c \xeb\xb9\x84\xed\x99\x9c\xec\x84\xb1 \xe2\x80\x94 \xeb\xb3\xb4\xed\x98\xb8\xeb\x90\x9c \xeb\x8f\x99\xec\x9e\x91");  // "실험 모드 비활성 — 보호된 동작"
                actModal_ = AMK_TOAST;
            } else {
                confirmSel_ = 0;                 // default on 취소 (cancel)
                actModal_ = AMK_CONFIRM;
            }
            dirty_ = true;
            return true;
        }
        // stock-screen hand-off: dispatch now. The stock screen takes the panel and the keys; when it
        // closes our menu resumes here and re-reads every value (the stock screen may change anything).
        int r = runMenuAction(app, actDesc_, toast_, sizeof toast_);
        if (r == SA_DONE && (d.kind == MAK_OPEN_VIEW || d.kind == MAK_APP_LAUNCH)) {
            handoff_ = true; synced_ = false; dirty_ = true;
            return true;
        }
        actModal_ = AMK_TOAST;
        dirty_ = true;
        return true;
    }

    void actModalAction(Action a, App &app) {
        if (actModal_ == AMK_TOAST) {            // any key dismisses the toast
            if (a == ACT_CONFIRM || a == ACT_BACK || a == ACT_NAV_LEFT || a == ACT_MENU ||
                a == ACT_NAV_UP || a == ACT_NAV_DOWN || a == ACT_NAV_RIGHT) { actModal_ = AMK_NONE; dirty_ = true; }
            return;
        }
        // AMK_CONFIRM: a two-choice (취소 / 실행) gate for a destructive action
        switch (a) {
            case ACT_NAV_UP: case ACT_NAV_DOWN: confirmSel_ ^= 1; dirty_ = true; break;
            case ACT_CONFIRM:
                if (confirmSel_ == 1) {
                    int r = runMenuAction(app, actDesc_, toast_, sizeof toast_);
                    if (actDesc_.kind == MAK_END_CARD_SESSION && r == SA_DONE)
                        snprintf(toast_, sizeof toast_, "%s", "종료 후 포맷을 다시 선택하세요.");
                    if (actDesc_.kind == MAK_USB_STORAGE && r == SA_DONE)
                        snprintf(toast_, sizeof toast_, "%s", "USB 케이블을 연결하세요.");
                    actModal_ = AMK_TOAST;
                } else {
                    actModal_ = AMK_NONE;
                }
                dirty_ = true;
                break;
            case ACT_NAV_LEFT: case ACT_BACK: case ACT_MENU: actModal_ = AMK_NONE; dirty_ = true; break;
            default: break;
        }
    }

    // ---------------------------------------------------------- drawing
    struct Cols { int railW, vr1, bx0, bx1, vr2, cx0; };

    void textL(Canvas &c, const Gfx &g, int font, int lx, int baseline, const char *s, Color col) const {
        g.text(c, font, LX(lx), baseline, s, col, false);
    }
    int widthL(const Gfx &g, int font, const char *s) const { return g.textWidth(font, s) * 4 / 3; }

    static int clampStart(int sel, int n, int vis) {
        int s = sel - vis / 2;
        if (s > n - vis) s = n - vis;
        if (s < 0) s = 0;
        return s;
    }

    void draw(Canvas &c, App &app) {
        const Gfx &g = app.gfx();
        refreshModelRows(app);
        {   // card-session notice in the hint row (settings/0006 s9): a change of state repaints
            const CameraState &cs = app.model().state();
            if (cs.cardSession != cardSess_ || cs.settingsSyncPending != cardSync_ ||
                cs.mechanicalOffRefused != offRefused_) dirty_ = true;
            cardSess_ = cs.cardSession; cardSync_ = cs.settingsSyncPending;
            offRefused_ = cs.mechanicalOffRefused;
        }
        if (handoff_) {
            handoff_ = false;
            dirty_ = true;
        }
        // Another screen, such as a camera message, was painted since our last frame.
        if (app.frame() != lastFrame_ && app.frame() != lastFrame_ + 1) dirty_ = true;
        lastFrame_ = app.frame();
        if (!synced_) { syncFromModel(app); synced_ = true; dirty_ = true; }
        clampSel();
        int startI, endI, nI;
        Cols k = computeCols(g, startI, endI, nI);

        // Dirty-region: the rail icons / column dim / static text only change on a LAYER
        // move (focus / category / group / scroll). A plain selection move inside the
        // focused item column repaints just the two affected rows + the "N / M" readout,
        // instead of the whole ~500ms software redraw. present() then blits only those
        // rows. (Full software redraw is far too slow on the a5000's single CPU; this is
        // the a5000-side answer to "only update what changed" until a GPU/Rigel path.)
        int pickerSel = modal_ ? valSel_ : -1;
        bool layoutSame = !dirty_ && actModal_ == AMK_NONE && focus_ == pFocus_ && cat_ == pCat_
                          && group_ == pGroup_ && startI == pStartI_;
        if (layoutSame && item_ == pItem_ && pickerSel == pPickerSel_) return;

        if (layoutSame && !modal_ && pPickerSel_ < 0 && focus_ == 2) {
            itemRow(c, g, k, startI, pItem_);             // old row loses the highlight
            itemRow(c, g, k, startI, item_);              // new row gains it
            redrawHeaderPos(c, g);
        } else if (layoutSame && modal_ && pPickerSel_ >= 0 && item_ == pItem_) {
            drawPicker(c, g);
        } else {
            c.clear(kBg);
            drawHeader(c, g);
            drawBody(c, g, k, startI, endI, nI);
            c.fillRect(0, TOP_RULE_Y, PANEL_W, 2, kRule);
            c.fillRect(0, BOT_RULE_Y, PANEL_W, 2, kRule);
            drawHint(c, g);
            if (modal_) {
                c.fillRect(0, 0, PANEL_W, PANEL_H, rgba(0, 0, 0, 0xaa));
                drawPicker(c, g);
            }
            if (actModal_ != AMK_NONE) drawActModal(c, g);
        }
        pFocus_ = focus_; pCat_ = cat_; pGroup_ = group_; pItem_ = item_; pStartI_ = startI;
        pPickerSel_ = pickerSel;
        dirty_ = false;
    }

    // Column geometry + the visible item window -- the exact computation drawBody used to
    // inline, shared so the dirty-region fast path lands on the same rows.
    Cols computeCols(const Gfx &g, int &startI, int &endI, int &nI) const {
        Cols k;
        if (focus_ == 0) { k.railW = RAIL_BIG; k.vr1 = 132; k.bx0 = 134; k.bx1 = 467; k.vr2 = 467; k.cx0 = 469; }
        else             { k.railW = RAIL_COL_FOCUS; k.vr1 = 66; k.bx0 = 68; k.bx1 = 68 + COL_B_W; k.vr2 = k.bx1; k.cx0 = k.vr2 + 2; }
        nI = nItems(cat_, group_);
        startI = clampStart(item_, nI, VIS); endI = startI + VIS < nI ? startI + VIS : nI;
        if (focus_ == 2) {
            int maxVal = 0; char vb[64];
            for (int i = startI; i < endI; i++) {
                valueText(itemIdx(cat_, group_, i), vb, sizeof vb);
                int w = widthL(g, GF_UI_26, vb); if (w > maxVal) maxVal = w;
            }
            int availBC = LOGICAL_W - k.railW - 5;
            int target = availBC - (maxVal + 41 + 145);
            if (target < 145) target = 145;
            if (target > COL_B_W) target = COL_B_W;
            k.bx1 = k.bx0 + target; k.vr2 = k.bx1; k.cx0 = k.vr2 + 2;
        }
        return k;
    }

    // Paint exactly one item-column row (bg + optional highlight + value + label). The item
    // column is undimmed while focus==2 (the only time the fast path runs), so clearing to
    // kBg gives a clean row. Mirrors drawItems()'s per-row body exactly.
    void itemRow(Canvas &c, const Gfx &g, const Cols &k, int start, int i) const {
        int y = ROW_TOP + (start > 0 ? MORE_H : 0) + (i - start) * ROW_PITCH;
        fillL(c, k.cx0, y, LOGICAL_W, y + ROW_PITCH, kBg);
        int idx = itemIdx(cat_, group_, i);
        const MenuItem &it = kMenuItems[idx];
        bool sel = i == item_, dis = disabled(idx);
        if (sel && !dis) fillL(c, k.cx0, y, LOGICAL_W, y + ROW_PITCH, focus_ == 2 ? kSel : kSelDim);
        char vb[64]; valueText(idx, vb, sizeof vb);
        Color lc = dis ? kDisabled : ((sel || focus_ < 2) ? kWhite : kDim);
        Color vc = dis ? kDisabled : ((sel && focus_ == 2) ? kWhite : kDim);
        int vw = g.textWidth(GF_UI_26, vb);
        int vx = LX(LOGICAL_W - 44) - vw;
        g.text(c, GF_UI_26, vx, y + 34, vb, vc, false);
        int labelMax = vx - LX(k.cx0 + 23) - LX(14);
        char lb[96]; fitText(g, GF_UI_26, it.label, labelMax, lb, sizeof lb);
        textL(c, g, GF_UI_26, k.cx0 + 23, y + 34, lb, lc);
    }

    // Repaint just the "N / M" readout in the header (clears its box first).
    void redrawHeaderPos(Canvas &c, const Gfx &g) const {
        fillL(c, 700, 8, 828, 44, kBg);          // cover the full glyph box (y=32 is the baseline)
        int n = focus_ == 0 ? MENU_CATS : (focus_ == 1 ? nGroups(cat_) : nItems(cat_, group_));
        int s = focus_ == 0 ? cat_ : (focus_ == 1 ? group_ : item_);
        char pos[24]; snprintf(pos, sizeof pos, "%d / %d", s + 1, n);
        int w = g.textWidth(GF_UI_24, pos);
        g.text(c, GF_UI_24, LX(822) - w, 32, pos, kDim, false);
    }

    void drawHeader(Canvas &c, const Gfx &g) const {
        const MenuCat &cat = kMenuCats[cat_];
        int x = 31;
        textL(c, g, GF_UI_27, x, 34, cat.name, kAccent);
        if (focus_ >= 1) {
            x += widthL(g, GF_UI_27, cat.name);
            drawChevron(c, (float)(x + 22), 22.5f, 13, 7, kAccent);
            textL(c, g, GF_UI_27, x + 38, 34, grp(cat_, group_).name, kAccent);
        }
        int n = focus_ == 0 ? MENU_CATS : (focus_ == 1 ? nGroups(cat_) : nItems(cat_, group_));
        int s = focus_ == 0 ? cat_ : (focus_ == 1 ? group_ : item_);
        char pos[24]; snprintf(pos, sizeof pos, "%d / %d", s + 1, n);
        int w = g.textWidth(GF_UI_24, pos);
        g.text(c, GF_UI_24, LX(822) - w, 32, pos, kDim, false);
    }

    void drawHint(Canvas &c, const Gfx &g) const {
        const char *h = "\xe2\x96\xb6 \xec\x95\x88\xec\x9c\xbc\xeb\xa1\x9c   \xe2\x97\x80 \xec\x9d\xb4\xec\xa0\x84   \xe2\x97\x8f \xec\x84\xa0\xed\x83\x9d   MENU \xeb\x8b\xab\xea\xb8\xb0";
        int w = g.textWidth(GF_UI_20, h);
        g.text(c, GF_UI_20, LX(821) - w + 1, 468, h, kDim, false);
        if (offRefused_) {
            const char *notice = "전원 끄기 거부됨";
            switch (cardSess_) {
                case CARD_AWAY:     notice = "카드 없음 / 전원 끄기 거부됨"; break;
                case CARD_DETACHED:
                case CARD_LATCHED:  notice = "변경 저장 안 됨 / 전원 끄기 거부됨"; break;
                default: break;
            }
            g.text(c, GF_UI_20, LX(31), 468, notice, rgb(255, 48, 48), false);
            return;
        }
        // Card session (emuNAND): the settings live on the card for this power-on only (boot/0025).
        const char *n = 0; Color nc = kDim;
        switch (cardSess_) {
            case CARD_UP:       n = cardSync_ ? "\xec\xb9\xb4\xeb\x93\x9c \xec\x84\xa4\xec\xa0\x95 \xeb\x8f\x99\xea\xb8\xb0\xed\x99\x94 \xec\xa4\x91"          // "카드 설정 동기화 중"
                                          : "\xec\xb9\xb4\xeb\x93\x9c \xec\x84\xb8\xec\x85\x98: \xec\xa0\x84\xec\x9b\x90 \xeb\x81\x84\xeb\xa9\xb4 \xec\xa2\x85\xeb\xa3\x8c"; break;   // "카드 세션: 전원 끄면 종료"
            case CARD_AWAY:     n = "\xec\xb9\xb4\xeb\x93\x9c \xec\x97\x86\xec\x9d\x8c: \xeb\x8b\xa4\xec\x8b\x9c \xeb\x84\xa3\xec\x9c\xbc\xec\x84\xb8\xec\x9a\x94"; nc = rgb(255, 196, 0); break;       // "카드 없음: 다시 넣으세요"
            case CARD_DETACHED: case CARD_LATCHED:
                                n = "\xec\xb9\xb4\xeb\x93\x9c \xeb\xb6\x84\xeb\xa6\xac\xeb\x90\xa8: \xeb\xb3\x80\xea\xb2\xbd \xec\xa0\x80\xec\x9e\xa5 \xec\x95\x88 \xeb\x90\xa8"; nc = rgb(255, 48, 48); break;   // "카드 분리됨: 변경 저장 안 됨"
            default: break;
        }
        if (n) g.text(c, GF_UI_20, LX(31), 468, n, nc, false);
    }

    void drawBody(Canvas &c, const Gfx &g, const Cols &k, int startI, int endI, int nI) {
        drawRail(c, k);
        drawGroups(c, g, k);
        drawItems(c, g, k, startI, endI, nI);
        // dim the columns that are not focused (Track A dimView = 0x99000000)
        Color dim = rgba(0, 0, 0, 0x99);
        if (focus_ != 1) fillL(c, k.bx0, BODY_TOP, k.bx1, BOT_RULE_Y, dim);
        if (focus_ < 2)  fillL(c, k.cx0, BODY_TOP, LOGICAL_W, BOT_RULE_Y, dim);
        // vertical rules
        fillL(c, k.vr1, BODY_TOP, k.vr1 + 2, BOT_RULE_Y, kRule);
        fillL(c, k.vr2, BODY_TOP, k.vr2 + 2, BOT_RULE_Y, kRule);
    }

    void drawRail(Canvas &c, const Cols &k) const {
        float H = (float)BODY_H;
        float y = (float)BODY_TOP;
        for (int i = 0; i < MENU_CATS; i++) {
            float s = focus_ == 0 ? (i == cat_ ? H * 0.26f : (H - H * 0.26f) / (MENU_CATS - 1)) : H / MENU_CATS;
            int y0 = (int)(y + 0.5f), y1 = (int)(y + s + 0.5f);
            int w = focus_ == 0 ? (int)(s + 0.5f) : RAIL_W_FOCUS;
            bool sel = i == cat_;
            const MenuCat &cat = kMenuCats[i];
            fillL(c, 0, y0, w, y1, sel ? rgbOf(cat.color) : shade(cat.color, 58, 100));
            drawCatIcon(c, cat.icon, 0, y0, w, y1 - y0, sel ? 255 : 205);
            y += s;
        }
        (void)k;
    }

    void drawMore(Canvas &c, const Gfx &g, int x0, int x1, int top, bool up) const {
        const char *a = up ? "\xe2\x96\xb2" : "\xe2\x96\xbc";
        int w = widthL(g, GF_UI_19, a);
        textL(c, g, GF_UI_19, (x0 + x1) / 2 - w / 2, top + 16, a, kMoreCol);
    }

    void drawGroups(Canvas &c, const Gfx &g, const Cols &k) const {
        int n = nGroups(cat_);
        int start = clampStart(group_, n, VIS), end = start + VIS < n ? start + VIS : n;
        int y = ROW_TOP;
        if (start > 0) { drawMore(c, g, k.bx0, k.bx1, y, true); y += MORE_H; }
        unsigned catColor = kMenuCats[cat_].color;
        for (int i = start; i < end; i++, y += ROW_PITCH) {
            bool sel = i == group_;
            // number badge: category colour, white digit (osd bold)
            fillL(c, k.bx0 + 14, y + 9, k.bx0 + 14 + 32, y + 9 + 32, rgbOf(catColor));
            char num[8]; snprintf(num, sizeof num, "%d", i + 1);
            int nw = widthL(g, GF_OSD_19, num);
            textL(c, g, GF_OSD_19, k.bx0 + 14 + 16 - nw / 2, y + 31, num, kWhite);
            int hx = k.bx0 + 64;
            if (sel) fillL(c, hx, y, k.bx1, y + ROW_PITCH, focus_ == 1 ? kSel : kSelDim);
            Color tc = (sel || focus_ < 1) ? kWhite : kDim;
            int avail = (k.bx1 - hx - 4 - (focus_ < 2 ? 56 : 23));
            char buf[64]; fitText(g, GF_UI_26, grp(cat_, i).name, avail * 3 / 4, buf, sizeof buf);
            textL(c, g, GF_UI_26, hx + 4, y + 34, buf, tc);
            if (focus_ < 2)
                drawChevron(c, (float)(k.bx1 - 25), (float)(y + 26), 12, 6, (sel && focus_ == 1) ? kWhite : kDim);
        }
        if (end < n) drawMore(c, g, k.bx0, k.bx1, y, false);
    }

    void drawItems(Canvas &c, const Gfx &g, const Cols &k, int start, int end, int n) const {
        int y = ROW_TOP;
        if (start > 0) { drawMore(c, g, k.cx0, LOGICAL_W, y, true); y += MORE_H; }
        for (int i = start; i < end; i++, y += ROW_PITCH) {
            int idx = itemIdx(cat_, group_, i);
            const MenuItem &it = kMenuItems[idx];
            bool sel = i == item_, dis = disabled(idx);
            if (sel && !dis) fillL(c, k.cx0, y, LOGICAL_W, y + ROW_PITCH, focus_ == 2 ? kSel : kSelDim);
            char vb[64]; valueText(idx, vb, sizeof vb);
            Color lc = dis ? kDisabled : ((sel || focus_ < 2) ? kWhite : kDim);
            Color vc = dis ? kDisabled : ((sel && focus_ == 2) ? kWhite : kDim);
            int vw = g.textWidth(GF_UI_26, vb);
            int vx = LX(LOGICAL_W - 44) - vw;                 // value right edge: row pad 10dp + value pad 10dp
            g.text(c, GF_UI_26, vx, y + 34, vb, vc, false);
            int labelMax = vx - LX(k.cx0 + 23) - LX(14);
            char lb[96]; fitText(g, GF_UI_26, it.label, labelMax, lb, sizeof lb);
            textL(c, g, GF_UI_26, k.cx0 + 23, y + 34, lb, lc);
        }
        if (end < n) drawMore(c, g, k.cx0, LOGICAL_W, y, false);
    }

    void drawPicker(Canvas &c, const Gfx &g) const {
        PickerRows rows;
        drawLeftRail(c, g, pickerRail(rows, g.hasFonts()));
    }

    // Action confirm / toast card. CONFIRM = destructive action gate (취소 / 실행 rows, 실행 in red);
    // TOAST = one-line result (safe action done / device-seal / gate-inert). Same card chrome as the picker.
    void drawActModal(Canvas &c, const Gfx &g) const {
        c.fillRect(0, 0, PANEL_W, PANEL_H, rgba(0, 0, 0, 0xaa));          // scrim
        bool confirm = (actModal_ == AMK_CONFIRM);
        int x0 = 141, x1 = 711;
        int H = confirm ? 236 : 150;
        int top = (PANEL_H - H) / 2;
        cardRect(c, x0, top, x1, top + H);
        const char *title = actDesc_.title ? actDesc_.title : "";
        textL(c, g, GF_UI_27, x0 + 31, top + 43, title, kWhite);
        if (confirm) {
            if (actDesc_.confirm) textL(c, g, GF_UI_24, x0 + 31, top + 80, actDesc_.confirm, kDim);
            const char *warning = (actDesc_.kind == MAK_END_CARD_SESSION || actDesc_.kind == MAK_USB_STORAGE)
                ? "이후 설정 변경은 카드에 저장되지 않습니다."
                : "실험 모드에서만 실행됩니다.";
            textL(c, g, GF_UI_20, x0 + 31, top + 108, warning, kAccent);
            const char *opts[2] = { "\xec\x95\x84\xeb\x8b\x88\xec\x98\xa4(\xec\xb7\xa8\xec\x86\x8c)", "\xec\x98\x88(\xec\x8b\xa4\xed\x96\x89)" };  // "아니오(취소)" / "예(실행)"
            for (int i = 0; i < 2; i++) {
                int ry = top + 130 + i * 48;
                bool sel = (confirmSel_ == i);
                if (sel) fillL(c, x0 + 20, ry, x1 - 20, ry + 42, i == 1 ? kSel : kSelDim);
                Color rc = sel ? kWhite : (i == 1 ? kAccent : kDim);
                textL(c, g, GF_UI_26, x0 + 40, ry + 29, opts[i], rc);
            }
        } else {
            textL(c, g, GF_UI_26, x0 + 31, top + 86, toast_, kAccent);
            const char *h = "\xe2\x97\x8f \xed\x99\x95\xec\x9d\xb8";                               // "● 확인"
            int w = g.textWidth(GF_UI_20, h);
            g.text(c, GF_UI_20, LX(x1 - 20) - w, top + H - 18, h, kDim, false);
        }
    }

    void cardRect(Canvas &c, int x0, int y0, int x1, int y1) const {   // rounded card, 2px border (logical x)
        int px0 = LX(x0), px1 = LX(x1);
        const float r = 10.0f;
        // Every sample in this inset is opaque. Supersample just the border and corners.
        const int innerX0 = px0 + 10, innerX1 = px1 - 10;
        const int innerY0 = y0 + 12, innerY1 = y1 - 12;
        c.fillRect(innerX0, innerY0, innerX1 - innerX0, innerY1 - innerY0, kCardBg);
        for (int py = y0; py < y1; py++) for (int px = px0; px < px1; px++) {
            if (px == innerX0 && py >= innerY0 && py < innerY1) px = innerX1;
            int cov = 0, covIn = 0;
            for (int sy = 0; sy < 3; sy++) for (int sx = 0; sx < 3; sx++) {
                float lx = (px + (sx + 0.5f) / 3.0f) * 4.0f / 3.0f, ly = py + (sy + 0.5f) / 3.0f;
                float d = sdRR(lx, ly, (float)x0, (float)y0, (float)x1, (float)y1, r);
                if (d <= 0) { cov++; if (d <= -2.0f) covIn++; }
            }
            if (!cov) continue;
            // blend border colour by outer coverage, then fill colour by inner coverage
            c.setPixel(px, py, rgba(kCardLine.r, kCardLine.g, kCardLine.b, (u8)(cov * 255 / 9)));
            if (covIn) c.setPixel(px, py, rgba(kCardBg.r, kCardBg.g, kCardBg.b, (u8)(covIn * 255 / cov / 1)));
        }
    }

private:
    int  focus_, cat_, group_, item_;
    bool modal_, folderScope_;
    int  valSel_, n_;
    bool synced_;
    bool handoff_;                                     // a stock screen was opened from this menu
    unsigned lastFrame_;                               // the frame we last painted
    mutable char val_[MENU_ITEMS][24];
    mutable int  avail_[MENU_ITEMS];                   // stock availability of each row (ItemAvail)
    mutable unsigned char fresh_[MENU_ITEMS];          // row read since the last sync (lazy, input/0004)
    App *app_;                                         // for the lazy row reads
    int  rowMode_;                                     // shooting mode the cached rows were read in
    int  prepGen_;                                     // generation of the cached menu rows
    enum { MAX_OPTS = 48 };
    int  optAv_[MAX_OPTS];                             // availability of the open picker's options
    int  pFocus_, pCat_, pGroup_, pItem_, pStartI_;   // previous-draw state (dirty-region)
    int  pPickerSel_;                                  // previous picker selection, -1 when closed
    bool dirty_;                                       // force a full redraw next draw()
    struct PendingReadback {
        PendingReadback() : option(-1), generation(0), nextRead(0), deadline(0) {}
        int option, generation;
        long nextRead, deadline;
    } pending_;
    bool applyUnconfirmed_;
    mutable unsigned char verifyOnOpen_[MENU_ITEMS];   // requested option + 1, or zero
    // app-launch / action overlay (menu_actions)
    enum ActModalKind { AMK_NONE = 0, AMK_CONFIRM, AMK_TOAST };
    int  actModal_;
    int  confirmSel_;              // AMK_CONFIRM: 0 = cancel, 1 = run
    int  cardSess_;                                    // CameraState::cardSession at the last draw
    bool cardSync_;                                    // CameraState::settingsSyncPending at the last draw
    bool offRefused_;                                  // CameraState::mechanicalOffRefused at the last draw
    MenuActionDesc actDesc_;
    char toast_[96];
};

} // namespace

Screen *createMenuScreen(bool atShootMode) { return new MenuScreen(atShootMode); }

} // namespace uicore
