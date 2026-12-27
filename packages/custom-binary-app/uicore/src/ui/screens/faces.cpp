// Face Registration: the list, the priority order, deleting and the capture of a new face (docs/RE/menu/0022).
#include "uicore/screen.h"
#include "uicore/app.h"
#include "uicore/canvas.h"
#include "uicore/gfx.h"
#include <stdio.h>
#include <string.h>
#include <new>

namespace uicore {
namespace {

const Color kBg     = { 0, 0, 0, 255 };
const Color kCard   = { 0x20, 0x22, 0x26, 255 };
const Color kSel    = { 0xD3, 0x41, 0x00, 255 };
const Color kAccent = { 0xff, 0x9a, 0x2e, 255 };
const Color kDim    = { 0xb9, 0xbc, 0xc0, 255 };
const Color kGrey   = { 0x60, 0x63, 0x68, 255 };
const Color kWhite  = { 255, 255, 255, 255 };

enum { PIC_W = 90, PIC_H = 120, CELL_W = PANEL_W / 4 };          // the panel pixels are 4:3 wide

int stepOf(Action a) {
    if (a == ACT_DIAL_MAIN_CW || a == ACT_DIAL_SUB_CW) return 1;
    if (a == ACT_DIAL_MAIN_CCW || a == ACT_DIAL_SUB_CCW) return -1;
    return 0;
}
bool backKey(Action a) { return a == ACT_BACK || a == ACT_MENU; }
void text(Canvas &c, const Gfx &g, int font, int x, int y, const char *s, Color col) { g.text(c, font, LX(x), y, s, col, false); }
void centre(Canvas &c, const Gfx &g, int font, int cx, int y, const char *s, Color col) { g.text(c, font, cx - g.textWidth(font, s) / 2, y, s, col, false); }
void head(Canvas &c, const Gfx &g, const char *title, const char *footer, const char *note) {
    c.fillRect(0, 0, PANEL_W, PANEL_H, kBg);
    text(c, g, GF_UI_27, 24, 40, title, kWhite);
    c.fillRect(LX(24), 54, LX(829) - LX(24), 2, kSel);
    text(c, g, GF_UI_20, 24, 466, footer, kDim);
    if (note) text(c, g, GF_UI_24, 48, 430, note, kAccent);
}
void row(Canvas &c, const Gfx &g, int y, bool on, bool usable, const char *name, const char *value) {
    c.fillRect(LX(48), y, LX(805) - LX(48), 50, on ? kSel : kCard);
    text(c, g, GF_UI_26, 72, y + 34, name, !usable ? kGrey : on ? kWhite : kDim);
    if (value) g.text(c, GF_UI_26, LX(781) - g.textWidth(GF_UI_26, value), y + 34, value, kWhite, false);
}
unsigned char clip(int v) { return v < 0 ? 0 : v > 255 ? 255 : (unsigned char)v; }

// ---------------------------------------------------------------------------------------------- capture
// The live view stays visible. busy(): a half press focuses here and must not close the screen.
class FaceCaptureScreen : public Screen {
public:
    explicit FaceCaptureScreen(App &app) : camera_(app.camera()), state_(FACE_OPENING), leave_(0), saving_(false) {}
    ~FaceCaptureScreen() { camera_->faceCapture(false); }
    const char *title() const { return "FACE-CAPTURE"; }
    bool busy() const { return state_ != FACE_GONE; }
    bool wantsFrame() const { return true; }

    void update(App &app) {
        state_ = camera_->faceState();
        if (state_ == FACE_GONE) { app.injectAction(ACT_RETURN_TO_SHOOTING, 1); return; }     // deletes this screen
        if (state_ == FACE_SAVED && !leave_) leave_ = app.nowMs() + 2500;
        if (leave_ && app.nowMs() >= leave_) app.popScreen();
    }
    void onAction(Action a, int value, App &app) {
        if (!value || (a != ACT_CONFIRM && !backKey(a))) return;
        if (state_ == FACE_WORKING || (saving_ && state_ == FACE_FOUND)) return;
        if (state_ == FACE_FOUND) {
            saving_ = a == ACT_CONFIRM;
            camera_->faceAnswer(saving_);
            state_ = FACE_WORKING;
        } else if (backKey(a) || state_ == FACE_SAVED || state_ == FACE_FAILED) app.popScreen();
    }
    void draw(Canvas &c, App &app) {
        const Gfx &g = app.gfx();
        // The square the camera cuts the picture from (menu/0022).
        const int x0 = 241, y0 = 109, x1 = 400, y1 = 320, t = 3;
        const Color dark = rgba(0, 0, 0, 150);
        c.clear(rgba(0, 0, 0, 0));
        c.fillRect(0, 0, PANEL_W, y0, dark);
        c.fillRect(0, y1, PANEL_W, 390 - y1, dark);
        c.fillRect(0, y0, x0, y1 - y0, dark);
        c.fillRect(x1, y0, PANEL_W - x1, y1 - y0, dark);
        const Color edge = state_ == FACE_FOUND || state_ == FACE_SAVED ? kAccent : kWhite;
        c.fillRect(x0, y0, x1 - x0, t, edge); c.fillRect(x0, y1 - t, x1 - x0, t, edge);
        c.fillRect(x0, y0, t, y1 - y0, edge); c.fillRect(x1 - t, y0, t, y1 - y0, edge);
        text(c, g, GF_UI_27, 24, 40, "새로 등록", kWhite);
        if (state_ == FACE_FRAMING)                              // where it focuses; the stock mark does not change either
            for (int k = 0; k < 4; ++k) {
                const int x = k & 1 ? 353 : 284, y = k & 2 ? 250 : 181;
                c.fillRect(k & 1 ? x - 10 : x, k & 2 ? y - 2 : y, 11, 3, kWhite);
                c.fillRect(k & 1 ? x - 2 : x, k & 2 ? y - 13 : y, 3, 14, kWhite);
            }
        c.fillRect(0, 390, PANEL_W, PANEL_H - 390, rgba(0, 0, 0, 200));
        const char *line = "준비 중...", *keys = "MENU 뒤로";
        switch (state_) {
            case FACE_FRAMING: line = "얼굴을 테두리에 맞추고 셔터를 누르세요"; keys = "셔터 촬영  MENU 뒤로"; break;
            case FACE_WORKING: line = saving_ ? "저장 중..." : "얼굴 확인 중..."; keys = ""; break;
            case FACE_FOUND:   line = "이 얼굴을 등록할까요?"; keys = "● 등록  MENU 취소"; break;
            case FACE_MISSING: line = "얼굴을 찾지 못했습니다. 다시 촬영하세요"; break;
            case FACE_SAVED:   line = "얼굴을 등록했습니다"; keys = "● 확인"; break;
            case FACE_FAILED:  line = "얼굴을 등록하지 못했습니다"; break;
            default: break;
        }
        text(c, g, GF_UI_26, 24, 428, line, state_ == FACE_MISSING || state_ == FACE_FAILED ? kAccent : kWhite);
        text(c, g, GF_UI_20, 24, 466, keys, kDim);
    }

private:
    CameraControl *camera_;
    FaceState state_;
    long leave_;
    bool saving_;
};

// ---------------------------------------------------------------------------------------------- list
class FaceScreen : public Screen {
public:
    explicit FaceScreen(App &app)
        : camera_(app.camera()), page_(OPENING), sel_(0), cell_(0), place_(0), yes_(0), pics_(0), note_(0) {
        list_.count = 0;
        memset(have_, 0, sizeof have_);
    }
    ~FaceScreen() { delete[] pics_; camera_->faceClose(); }      // also when a half press closes every screen
    const char *title() const { return "FACES"; }
    bool wantsFrame() const { return page_ == OPENING; }

    void update(App &app) {
        const FaceState s = page_ == FAILED ? FACE_FAILED : camera_->faceState();
        if (s == FACE_GONE) { app.injectAction(ACT_RETURN_TO_SHOOTING, 1); return; }          // deletes this screen
        if (page_ == OPENING) {
            if (s == FACE_READY && camera_->faceList(&list_)) page_ = MENU;
            else if (s == FACE_FAILED) page_ = FAILED;
        }
    }

    void onAction(Action a, int value, App &app) {
        if (!value) return;
        const int d = a == ACT_NAV_DOWN ? 1 : a == ACT_NAV_UP ? -1 : stepOf(a);
        note_ = 0;
        switch (page_) {
            case OPENING: case FAILED:
                if (backKey(a) || a == ACT_CONFIRM || a == ACT_NAV_LEFT) app.popScreen();
                break;
            case MENU:
                if (backKey(a) || a == ACT_NAV_LEFT) app.popScreen();
                else if (d) sel_ = (sel_ + d + 4) & 3;
                else if (a == ACT_CONFIRM || a == ACT_NAV_RIGHT) choose(app);
                break;
            case PICK:
                if (backKey(a)) showMenu();
                else if (int n = gridStep(a)) cell_ = (cell_ + n + list_.count * 4) % list_.count;
                else if (a == ACT_CONFIRM && sel_ == 1) { place_ = cell_; page_ = MOVE; }
                else if (a == ACT_CONFIRM) { yes_ = 0; page_ = ASK; }
                break;
            case MOVE:
                if (backKey(a)) page_ = PICK;
                else if (int n = gridStep(a)) place_ = (place_ + n + (list_.count + 1) * 4) % (list_.count + 1);
                else if (a == ACT_CONFIRM) {
                    if (!camera_->faceEdit(CameraControl::FACE_MOVE, cell_, place_)) note_ = "순서를 바꾸지 못했습니다";
                    else cell_ = place_ > cell_ ? place_ - 1 : place_;
                    page_ = PICK;
                    reload();
                }
                break;
            case ASK:
                if (d) yes_ ^= 1;
                else if (backKey(a) || a == ACT_NAV_LEFT || (a == ACT_CONFIRM && !yes_)) { if (sel_ == 3) showMenu(); else page_ = PICK; }
                else if (a == ACT_CONFIRM) erase();
                break;
        }
    }

    void draw(Canvas &c, App &app) {
        const Gfx &g = app.gfx();
        char b[24];
        switch (page_) {
            case OPENING:
            case FAILED:
                head(c, g, "얼굴 등록", "MENU 뒤로", 0);
                text(c, g, GF_UI_26, 48, 200, page_ == FAILED ? "얼굴 등록을 열지 못했습니다" : "준비 중...", page_ == FAILED ? kAccent : kDim);
                break;
            case MENU: {
                static const char *const name[] = { "새로 등록", "순서 변경", "삭제", "모두 삭제" };
                head(c, g, "얼굴 등록", "▲▼ 선택  ● 확정  MENU 뒤로", note_);
                snprintf(b, sizeof b, "%d / %d", list_.count, (int)FACES);
                for (int i = 0; i < 4; ++i) row(c, g, 90 + i * 58, sel_ == i, usable(i), name[i], i ? 0 : b);
                break;
            }
            case PICK: grid(c, g, sel_ == 1 ? "순서 변경" : "삭제", "◀▶▲▼ 선택  ● 확정  MENU 뒤로",
                            note_ ? note_ : sel_ == 1 ? "순서를 바꿀 얼굴을 선택하세요" : "삭제할 얼굴을 선택하세요"); break;
            case MOVE: grid(c, g, "순서 변경", "◀▶▲▼ 위치  ● 확정  MENU 취소", "옮길 위치를 선택하세요"); break;
            case ASK:
                head(c, g, sel_ == 3 ? "모두 삭제" : "삭제", "▲▼ 선택  ● 확정  MENU 취소", 0);
                if (sel_ == 3) text(c, g, GF_UI_26, 48, 150, "등록한 모든 얼굴을 삭제할까요?", kWhite);
                else {
                    picture(c, g, cell_, LX(48), 76);
                    text(c, g, GF_UI_26, 200, 150, "이 얼굴을 삭제할까요?", kWhite);
                }
                row(c, g, 220, yes_ == 0, true, "취소", 0);
                row(c, g, 278, yes_ == 1, true, "삭제", 0);
                break;
        }
    }

private:
    enum Page { OPENING, FAILED, MENU, PICK, MOVE, ASK };

    bool usable(int row) const { return row == 0 ? list_.count < FACES : row == 3 || list_.count > 0; }
    // The four rows are left and right between faces, up and down between the two lines.
    static int gridStep(Action a) {
        if (a == ACT_NAV_RIGHT) return 1;
        if (a == ACT_NAV_LEFT) return -1;
        if (a == ACT_NAV_DOWN) return 4;
        if (a == ACT_NAV_UP) return -4;
        return stepOf(a);
    }
    void showMenu() { page_ = MENU; delete[] pics_; pics_ = 0; memset(have_, 0, sizeof have_); }
    void reload() {
        if (!camera_->faceList(&list_)) { page_ = FAILED; return; }
        if (cell_ >= list_.count) cell_ = list_.count ? list_.count - 1 : 0;
    }
    void choose(App &app) {
        if (!usable(sel_)) { note_ = sel_ ? "등록된 얼굴이 없습니다" : "얼굴은 8명까지 등록할 수 있습니다"; return; }
        if (sel_ == 0) {
            if (camera_->faceCapture(true)) { page_ = OPENING; app.pushScreen(new FaceCaptureScreen(app)); }
            else note_ = "지금은 촬영할 수 없습니다";
        } else if (sel_ == 3) { yes_ = 0; page_ = ASK; }
        else { cell_ = 0; loadPictures(); page_ = PICK; }
    }
    void erase() {
        const bool all = sel_ == 3;
        const bool ok = camera_->faceEdit(all ? CameraControl::FACE_DELETE_ALL : CameraControl::FACE_DELETE, cell_, 0);
        reload();
        if (page_ == FAILED) return;
        if (all || !list_.count) showMenu(); else page_ = PICK;
        note_ = !ok ? "삭제하지 못했습니다" : all ? "모든 얼굴을 삭제했습니다" : "얼굴을 삭제했습니다";
    }

    // Pictures are kept by file id, so a new order needs no second read.
    void loadPictures() {
        if (!pics_) pics_ = new (std::nothrow) u16[FACES * PIC_W * PIC_H];
        unsigned char *yuv = pics_ ? new (std::nothrow) unsigned char[FACE_SIZE * FACE_SIZE * 2] : 0;
        for (int i = 0; yuv && i < list_.count; ++i) {
            const int id = list_.id[i];
            have_[id] = camera_->facePicture(id, yuv);
            for (int y = 0; have_[id] && y < PIC_H; ++y)
                for (int x = 0; x < PIC_W; ++x) {
                    const int sx = x * FACE_SIZE / PIC_W;
                    const unsigned char *p = yuv + (y * FACE_SIZE / PIC_H) * FACE_SIZE * 2 + (sx & ~1) * 2;
                    const int l = p[sx & 1 ? 3 : 1], cb = p[0] - 128, cr = p[2] - 128;
                    const int r = clip(l + 359 * cr / 256), gr = clip(l - (88 * cb + 183 * cr) / 256), bl = clip(l + 454 * cb / 256);
                    pics_[(id * PIC_H + y) * PIC_W + x] = (u16)((r >> 3) << 11 | (gr >> 2) << 5 | bl >> 3);
                }
        }
        delete[] yuv;
    }
    void picture(Canvas &c, const Gfx &g, int place, int x, int y) const {
        const int id = list_.id[place];
        if (!pics_ || !have_[id]) {
            c.fillRect(x, y, PIC_W, PIC_H, kCard);
            centre(c, g, GF_UI_26, x + PIC_W / 2, y + PIC_H / 2 + 10, "?", kDim);
            return;
        }
        const u16 *p = pics_ + id * PIC_H * PIC_W;
        for (int j = 0; j < PIC_H; ++j)
            for (int i = 0; i < PIC_W; ++i, ++p) {
                const Color q = { (unsigned char)(*p >> 11 << 3), (unsigned char)((*p >> 5 & 63) << 2), (unsigned char)((*p & 31) << 3), 255 };
                c.setPixel(x + i, y + j, q);
            }
    }
    void grid(Canvas &c, const Gfx &g, const char *name, const char *keys, const char *note) const {
        head(c, g, name, keys, note);
        for (int i = 0; i < FACES; ++i) {
            const int cx = (i & 3) * CELL_W + CELL_W / 2, x = cx - PIC_W / 2, y = 72 + i / 4 * 164;
            const bool on = i == cell_ && i < list_.count;
            if (on) c.fillRect(x - 5, y - 5, PIC_W + 10, PIC_H + 10, page_ == MOVE ? kDim : kSel);
            if (i < list_.count) picture(c, g, i, x, y);
            else c.rectOutline(x, y, PIC_W, PIC_H, kCard);
            char b[4];
            snprintf(b, sizeof b, "%d", i + 1);
            centre(c, g, GF_UI_20, cx, y + PIC_H + 26, b, i < list_.count ? kWhite : kGrey);
        }
        if (page_ == MOVE) {                                     // the face goes in front of this place
            const bool end = place_ == list_.count && place_;    // the end stays on the line of the last face
            const int i = end ? place_ - 1 : place_, x = (i & 3) * CELL_W + (end ? CELL_W : 0);
            c.fillRect(x < 3 ? 0 : x > PANEL_W - 6 ? PANEL_W - 6 : x - 3, 66 + i / 4 * 164, 6, PIC_H + 12, kAccent);
        }
    }

    CameraControl *camera_;
    Page page_;
    int sel_, cell_, place_, yes_;
    FaceList list_;
    u16 *pics_;
    bool have_[FACES];
    const char *note_;
};

} // namespace

Screen *createFaceScreen(App &app) { return app.camera()->faceOpen() ? new FaceScreen(app) : 0; }

} // namespace uicore
