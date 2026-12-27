// Information, confirmation, progress and result of a camera function that stock runs in a screen of its own
// (docs/RE/menu/0018). The platform does the work (CameraControl::opBegin ...), this screen shows it.
#include "uicore/screen.h"
#include "uicore/app.h"
#include "uicore/camera_model.h"
#include "uicore/canvas.h"
#include "uicore/gfx.h"
#include "uicore/log.h"
#include "uicore/menu_gen.h"
#include <stdio.h>
#include <string.h>

namespace uicore {
namespace {

const Color kBg     = { 0, 0, 0, 255 };
const Color kCard   = { 0x20, 0x22, 0x26, 255 };
const Color kSel    = { 0xD3, 0x41, 0x00, 255 };
const Color kAccent = { 0xff, 0x9a, 0x2e, 255 };
const Color kDim    = { 0xb9, 0xbc, 0xc0, 255 };
const Color kWhite  = { 255, 255, 255, 255 };

struct OpText {
    int op;
    const char *title, *ask, *note, *run, *done, *fail;
};

const OpText *textOf(int op) {
    static const OpText t[] = {
        { 145, "포맷", "메모리 카드를 포맷할까요?", "모든 사진과 동영상이 삭제됩니다", "포맷 중...", "포맷했습니다", "포맷하지 못했습니다" },
        { 152, "이미지 DB 복구", "이미지 데이터베이스를 확인하고 복구할까요?", "복구 중에는 전원을 끄지 마세요", "이미지 데이터베이스 복구 중...",
          "복구가 완료되었습니다", "복구하지 못했습니다" },
        { OP_REPAIR_AUTO, "이미지 DB 복구", "이미지 데이터베이스 파일에 오류가 있습니다. 복구할까요?", "복구하지 않으면 일부 사진이 재생되지 않을 수 있습니다",
          "이미지 데이터베이스 복구 중...", "복구가 완료되었습니다", "복구하지 못했습니다" },
        { 153, "미디어 정보 표시", 0, 0, 0, 0, "미디어 정보를 읽지 못했습니다" },
        { 154, "버전", 0, 0, 0, 0, "버전을 읽지 못했습니다" },
        { 148, "REC 폴더 선택", 0, 0, "폴더 설정 중...", "저장 폴더를 바꿨습니다", "폴더를 선택하지 못했습니다" },
        { 150, "새 폴더", "새 폴더를 만들까요?", "이후 촬영한 사진은 새 폴더에 저장됩니다", "폴더 만드는 중...", "새 폴더를 만들었습니다", "새 폴더를 만들지 못했습니다" },
        { OP_RESET_CAMERA, "카메라 설정 리셋", "촬영 설정을 초기값으로 되돌릴까요?", "촬영 모드와 촬영 관련 설정이 초기화됩니다", "초기화 중...", "초기화했습니다", "초기화하지 못했습니다" },
        { OP_RESET_ALL, "초기화", "모든 설정을 초기값으로 되돌릴까요?", "날짜 형식, 네트워크, 등록한 얼굴도 초기화되고 카메라가 다시 시작됩니다", "초기화 중... 전원을 끄지 마세요",
          "초기화했습니다", "초기화하지 못했습니다" },
        { OP_CUSTOM_WB, "커스텀 화이트 밸런스", "흰 물체를 가운데 원에 맞추고 ●를 누르세요", 0, "측정 중...", "커스텀 화이트 밸런스를 저장했습니다", "측정하지 못했습니다. 밝기를 바꿔 다시 시도하세요" },
        { 161, "MAC 주소 표시", 0, 0, 0, 0, "MAC 주소를 읽지 못했습니다" },
        { 165, "SSID/PW 재설정", "스마트폰 연결용 SSID와 비밀번호를 새로 만들까요?", "등록한 스마트폰은 다시 연결해야 합니다", "재설정 중...",
          "재설정했습니다", "재설정하지 못했습니다" },
        { 166, "네트워크 설정 리셋", "모든 네트워크 설정을 초기화할까요?", "저장된 액세스 포인트가 삭제됩니다", "초기화 중...", "초기화했습니다", "초기화하지 못했습니다" },
    };
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; ++i) if (t[i].op == op) return &t[i];
    return 0;
}

class OperationScreen : public Screen {
public:
    OperationScreen(App &app, const OpText &text) : text_(text), camera_(app.camera()), sel_(0), shown_(-1), leave_(0) {
        firmware_[0] = 0;
        int major, minor;
        if (text.op == 154 && app.camera()->firmwareVersion(major, minor)) snprintf(firmware_, sizeof firmware_, "%d.%02d", major, minor);
        app.camera()->opStatus(&st_);
    }
    ~OperationScreen() { camera_->opEnd(); }                 // however the screen is closed
    const char *title() const { return "OPERATION"; }
    bool busy() const { return st_.state == OpStatus::RUN; }
    bool wantsFrame() const { return st_.state == OpStatus::PREP || st_.state == OpStatus::RUN || st_.state == OpStatus::PICK || st_.state != shown_; }

    void update(App &app) {
        app.camera()->opStatus(&st_);
        if (st_.state == OpStatus::GONE || (leave_ && app.nowMs() >= leave_)) close(app);
        else if (st_.state == OpStatus::DONE && !leave_) leave_ = app.nowMs() + 3000;
    }

    void onAction(Action a, int value, App &app) {
        if (!value) return;                                  // key release
        const bool back = a == ACT_BACK || a == ACT_MENU || a == ACT_NAV_LEFT;
        if (st_.state == OpStatus::RUN) return;              // nothing may interrupt the work
        if (st_.state == OpStatus::PICK) {
            if (a == ACT_NAV_DOWN || a == ACT_NAV_UP) app.camera()->opStep(a == ACT_NAV_DOWN ? 1 : -1);
            else if (a == ACT_CONFIRM) { app.camera()->opAnswer(true); app.camera()->opStatus(&st_); }
            else if (back) close(app);
            return;
        }
        if (st_.state == OpStatus::ASK && live()) {
            if (a == ACT_CONFIRM) { app.camera()->opAnswer(true); app.camera()->opStatus(&st_); }
            else if (back) close(app);
            return;
        }
        if (st_.state == OpStatus::ASK) {
            if (a == ACT_NAV_UP || a == ACT_NAV_DOWN) sel_ ^= 1;
            else if (a == ACT_CONFIRM && sel_ == 1) { app.camera()->opAnswer(true); app.camera()->opStatus(&st_); }
            else if (a == ACT_CONFIRM || back) { app.camera()->opAnswer(false); close(app); }
        } else if (a == ACT_CONFIRM || back) close(app);
    }

    void draw(Canvas &c, App &app) {
        const Gfx &g = app.gfx();
        shown_ = st_.state;
        if (live() && st_.state != OpStatus::DONE && st_.state != OpStatus::FAIL) { measure(c, g); return; }
        c.fillRect(0, 0, PANEL_W, PANEL_H, kBg);
        line(c, g, GF_UI_27, 24, 40, text_.title, kWhite);
        c.fillRect(LX(24), 54, LX(829) - LX(24), 2, kSel);
        char b[128];
        switch (st_.state) {
            case OpStatus::PREP: line(c, g, GF_UI_26, 48, 200, "확인 중...", kDim); break;
            case OpStatus::INFO: info(c, g); break;
            case OpStatus::PICK:
                pair(c, g, 0, "폴더", st_.text);
                snprintf(b, sizeof b, "%d / %d", st_.percent, st_.seconds);
                pair(c, g, 1, "순서", b);
                line(c, g, GF_UI_20, 24, 466, "▲▼ 폴더  ● 확정  MENU 취소", kDim);
                break;
            case OpStatus::ASK: {
                line(c, g, GF_UI_26, 48, 130, text_.ask, kWhite);
                line(c, g, GF_UI_20, 48, 166, text_.note, kDim);
                const char *rows[2] = { "취소", "실행" };
                for (int i = 0; i < 2; ++i) {
                    c.fillRect(LX(48), 220 + i * 58, LX(805) - LX(48), 50, sel_ == i ? kSel : kCard);
                    line(c, g, GF_UI_26, 72, 254 + i * 58, rows[i], sel_ == i ? kWhite : kDim);
                }
                break;
            }
            case OpStatus::RUN:
                line(c, g, GF_UI_26, 48, 180, text_.run, kWhite);
                if (st_.seconds > 0) {
                    if (st_.seconds < 60) snprintf(b, sizeof b, "예상 시간 약 %d초", st_.seconds);
                    else snprintf(b, sizeof b, "예상 시간 약 %d분", (st_.seconds + 59) / 60);
                    line(c, g, GF_UI_20, 48, 296, b, kDim);
                }
                if (st_.percent >= 0) {
                    const int w = LX(805) - LX(48), p = st_.percent > 100 ? 100 : st_.percent;
                    c.fillRect(LX(48), 214, w, 14, kCard);
                    c.fillRect(LX(48), 214, w * p / 100, 14, kAccent);
                    snprintf(b, sizeof b, "%d%%", p);
                    line(c, g, GF_UI_24, 48, 264, b, kAccent);
                }
                break;
            case OpStatus::DONE: line(c, g, GF_UI_26, 48, 200, text_.done, kAccent);
                if (text_.op == 150 || live()) line(c, g, GF_UI_26, 48, 250, st_.text, kWhite);
                break;
            default: line(c, g, GF_UI_26, 48, 200, text_.fail, kAccent); break;
        }
    }

private:
    bool live() const { return text_.op == OP_CUSTOM_WB; }   // the live view stays visible while aiming
    void measure(Canvas &c, const Gfx &g) const {
        c.clear(rgba(0, 0, 0, 0));
        const int r = 60, cx = PANEL_W / 2, cy = PANEL_H / 2;
        for (int y = -r; y <= r; ++y)
            for (int x = -r; x <= r; ++x) {
                const int d = x * x + y * y;
                if (d <= r * r && d > (r - 4) * (r - 4)) c.fillRect(cx + x * 3 / 4, cy + y, 1, 1, kAccent);
            }
        c.fillRect(0, 400, PANEL_W, PANEL_H - 400, rgba(0, 0, 0, 190));
        const bool result = st_.state == OpStatus::ASK && st_.text[0];
        line(c, g, GF_UI_24, 24, 432, st_.state == OpStatus::RUN ? text_.run : st_.state == OpStatus::PREP ? "준비 중..." : result ? st_.text : text_.ask, kWhite);
        line(c, g, GF_UI_20, 24, 466, result ? "● 저장  MENU 취소" : "● 측정  MENU 취소", kDim);
    }
    static void line(Canvas &c, const Gfx &g, int font, int x, int y, const char *s, Color col) {
        if (s) g.text(c, font, LX(x), y, s, col, false);
    }
    void pair(Canvas &c, const Gfx &g, int row, const char *name, const char *value) const {
        const int y = 90 + row * 58;
        c.fillRect(LX(48), y, LX(805) - LX(48), 50, kCard);
        line(c, g, GF_UI_24, 72, y + 33, name, kDim);
        g.text(c, GF_UI_26, LX(781) - g.textWidth(GF_UI_26, value), y + 34, value, kWhite, false);
    }
    void info(Canvas &c, const Gfx &g) const {
        char b[64];
        if (text_.op == 154) {
            pair(c, g, 0, "ILCE-5000", firmware_[0] ? firmware_ : "--");
            pair(c, g, 1, "렌즈", st_.text[0] ? st_.text : "--");
        } else if (text_.op == 161) {
            pair(c, g, 0, "MAC 주소", st_.text);
        } else if (text_.op == 153) {
            snprintf(b, sizeof b, "%d장", st_.percent > 9999 ? 9999 : st_.percent);
            pair(c, g, 0, "촬영 가능한 사진", b);
            if (st_.seconds >= 0) snprintf(b, sizeof b, "%d시간 %d분", st_.seconds / 3600, st_.seconds / 60 % 60);
            pair(c, g, 1, "녹화 가능한 시간", st_.seconds >= 0 ? b : "--");
        }
    }
    void close(App &app) { app.popScreen(); }

    const OpText &text_;
    CameraControl *camera_;
    OpStatus st_;
    int sel_, shown_;
    long leave_;
    char firmware_[16];
};

} // namespace

bool operationKnown(int op) { return textOf(op) != 0; }

Screen *createOperationScreen(App &app, int op) {
    const OpText *text = textOf(op);
    if (!text || !app.camera() || !app.camera()->opBegin(op)) return 0;
    return new OperationScreen(app, *text);
}

// The camera itself asks for a function (the image database check after a card is mounted).
void operationService(App &app) {
    static int wanted = 0;
    static long retry = 0;
    if (!app.camera()) return;
    if (int op = app.camera()->takeOpRequest()) wanted = op;
    if (!wanted || !strcmp(app.topTitle(), "OPERATION") || !strcmp(app.topTitle(), "NOTICE") || app.camera()->stockScreenOpen() || app.nowMs() < retry) return;
    retry = app.nowMs() + 1000;
    if (Screen *s = createOperationScreen(app, wanted)) {
        logf("op: opened by the camera (%d)", wanted);
        wanted = 0;
        app.pushScreen(s);
    }
}

} // namespace uicore
