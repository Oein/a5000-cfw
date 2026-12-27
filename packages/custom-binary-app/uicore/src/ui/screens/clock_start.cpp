// Clock setup after Initialize or a lost clock (docs/RE/display/0018): home area, summer time and the date on one
// screen. The camera waits for it once, before the first picture. Leaving it keeps the camera's default date.
#include "uicore/screen.h"
#include "uicore/app.h"
#include "uicore/canvas.h"
#include "uicore/gfx.h"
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

struct Area { short offset; const char *name; };
const Area kAreas[] = {
    { -660, "미드웨이" }, { -600, "하와이" }, { -540, "알래스카" }, { -480, "로스앤젤레스" }, { -420, "덴버" }, { -360, "시카고" },
    { -300, "뉴욕" }, { -240, "산티아고" }, { -210, "세인트존스" }, { -180, "상파울루" }, { -120, "페르난두지노로냐" },
    { -60, "아조레스" }, { 0, "런던" }, { 60, "파리" }, { 120, "카이로" }, { 180, "모스크바" }, { 210, "테헤란" }, { 240, "두바이" },
    { 270, "카불" }, { 300, "카라치" }, { 330, "델리" }, { 360, "다카" }, { 390, "양곤" }, { 420, "방콕" }, { 480, "베이징" },
    { 540, "서울" }, { 570, "애들레이드" }, { 600, "시드니" }, { 660, "누메아" }, { 720, "웰링턴" },
};
enum { AREAS = sizeof kAreas / sizeof kAreas[0] };
enum Row { AREA, SUMMER, YEAR, MONTH, DAY, HOUR, MINUTE, DONE, ROWS };

int daysIn(int year, int month) {
    if (month == 2) return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0 ? 29 : 28;
    return month == 4 || month == 6 || month == 9 || month == 11 ? 30 : 31;
}
int wrap(int v, int lo, int hi) { return v < lo ? hi : v > hi ? lo : v; }

class ClockStartScreen : public Screen {
public:
    explicit ClockStartScreen(const ClockStart &v) : v_(v), area_(AREAS), sel_(AREA), failed_(false), dirty_(true) {
        for (int i = 0; i < AREAS; ++i) if (kAreas[i].offset == v.offset) area_ = i;
        if (area_ == AREAS) for (area_ = 0; area_ < AREAS - 1 && kAreas[area_].offset != 540; ) ++area_;
        if (v_.month < 1 || v_.month > 12) v_.month = 1;
        v_.day = v_.day < 1 ? 1 : v_.day > daysIn(v_.year, v_.month) ? daysIn(v_.year, v_.month) : v_.day;
    }
    const char *title() const { return "CLOCK"; }
    bool wantsFrame() const { return dirty_; }

    void onAction(Action a, int value, App &app) {
        if (!value) return;
        dirty_ = true;
        const bool cw = a == ACT_DIAL_MAIN_CW || a == ACT_DIAL_SUB_CW, ccw = a == ACT_DIAL_MAIN_CCW || a == ACT_DIAL_SUB_CCW;
        if (a == ACT_NAV_DOWN) sel_ = (sel_ + 1) % ROWS;
        else if (a == ACT_NAV_UP) sel_ = (sel_ + ROWS - 1) % ROWS;
        else if (a == ACT_NAV_RIGHT || cw) step(1);
        else if (a == ACT_NAV_LEFT || ccw) step(-1);
        else if (a == ACT_MENU || a == ACT_BACK) { app.camera()->setClockStart(0); app.popScreen(); }
        else if (a == ACT_CONFIRM) {
            if (sel_ != DONE) { ++sel_; return; }
            v_.offset = kAreas[area_].offset;
            failed_ = !app.camera()->setClockStart(&v_);
            if (!failed_) app.popScreen();
        }
    }

    void draw(Canvas &c, App &app) {
        const Gfx &g = app.gfx();
        dirty_ = false;
        c.clear(kBg);
        g.text(c, GF_UI_27, LX(24), 40, "시계 맞추기", kWhite, false);
        c.fillRect(LX(24), 54, LX(829) - LX(24), 2, kSel);
        static const char *const names[ROWS] = { "지역", "서머타임", "년", "월", "일", "시", "분", "확인" };
        const int number[ROWS] = { 0, 0, v_.year, v_.month, v_.day, v_.hour, v_.minute, 0 };
        for (int i = 0; i < ROWS; ++i) {
            const int y = 66 + i * 46;
            char b[48];
            c.fillRect(LX(48), y, LX(805) - LX(48), 42, i == sel_ ? kSel : kCard);
            g.text(c, GF_UI_24, LX(72), y + 30, names[i], i == sel_ ? kWhite : kDim, false);
            if (i == AREA) {
                const int m = kAreas[area_].offset, p = m < 0 ? -m : m;
                snprintf(b, sizeof b, "%s  GMT%c%d:%02d", kAreas[area_].name, m < 0 ? '-' : '+', p / 60, p % 60);
            } else if (i == SUMMER) snprintf(b, sizeof b, "%s", v_.summer ? "켬" : "끔");
            else if (i == DONE) b[0] = 0;
            else snprintf(b, sizeof b, i == YEAR ? "%04d" : "%02d", number[i]);
            g.text(c, GF_UI_24, LX(781) - g.textWidth(GF_UI_24, b), y + 30, b, kWhite, false);
        }
        g.text(c, GF_UI_20, LX(24), 466, failed_ ? "카메라가 시각을 저장하지 않았습니다" : "▲▼ 항목  ◀▶ 값  ● 다음  MENU 나중에", failed_ ? kAccent : kDim, false);
    }

private:
    void step(int d) {
        if (sel_ == AREA) area_ = wrap(area_ + d, 0, AREAS - 1);
        else if (sel_ == SUMMER) v_.summer = !v_.summer;
        else if (sel_ == YEAR) v_.year = wrap(v_.year + d, 2013, 2037);
        else if (sel_ == MONTH) v_.month = wrap(v_.month + d, 1, 12);
        else if (sel_ == DAY) v_.day = wrap(v_.day + d, 1, daysIn(v_.year, v_.month));
        else if (sel_ == HOUR) v_.hour = wrap(v_.hour + d, 0, 23);
        else if (sel_ == MINUTE) v_.minute = wrap(v_.minute + d, 0, 59);
        if (v_.day > daysIn(v_.year, v_.month)) v_.day = daysIn(v_.year, v_.month);
    }

    ClockStart v_;
    int area_, sel_;
    bool failed_, dirty_;
};
} // namespace

void clockStartService(App &app) {
    ClockStart v;
    if (!app.camera() || strcmp(app.topTitle(), "SHOOTING") || !app.camera()->clockStart(&v)) return;
    app.pushScreen(createComputerAppNotice());          // stock shows it after the clock, set or not
    app.pushScreen(new ClockStartScreen(v));
}

} // namespace uicore
