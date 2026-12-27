// Application list, introduction and the one-touch assignment (menu S67, S68, S59; docs/RE/menu/0020).
#include "wifi.h"
#include "uicore/screen.h"
#include "uicore/app.h"
#include "uicore/app_catalog.h"
#include "uicore/camera_model.h"
#include "uicore/canvas.h"
#include "uicore/gfx.h"
#include <stdio.h>
#include <string.h>

namespace uicore {
using namespace wifi_draw;
namespace {

const Color kBg     = { 0, 0, 0, 255 };
const Color kCard   = { 0x20, 0x22, 0x26, 255 };
const Color kSel    = { 0xD3, 0x41, 0x00, 255 };
const Color kAccent = { 0xff, 0x9a, 0x2e, 255 };
const Color kDim    = { 0xb9, 0xbc, 0xc0, 255 };
const Color kWhite  = { 255, 255, 255, 255 };

enum { G_LIST = 211, G_INTRO = 212, G_ONE_TOUCH = 213 };
enum { TOP = 64, PITCH = 52, HEIGHT = 48, VISIBLE = 6, MAX_APPS = 48 };

class AppsScreen : public Screen {
public:
    AppsScreen(AppCatalog *apps, int group) : apps_(apps), group_(group), n_(0), sel_(0), first_(0), dirty_(true) {
        note_[0] = choice_[0] = 0;
        if (group == G_INTRO) return;
        n_ = apps_->list(app_, MAX_APPS);
        if (group == G_ONE_TOUCH) {
            apps_->oneTouch(choice_, sizeof choice_);
            for (int i = 0; i < n_; ++i) if (!strcmp(app_[i].package, choice_)) sel_ = i;
            if (!apps_->canLaunch()) say("지금은 터치해도 시작되지 않습니다 (Android 미실행)");
        }
    }
    const char *title() const { return "APPS"; }
    bool wantsFrame() const { return dirty_; }

    void onAction(Action a, int value, App &app) {
        if (!value) return;
        dirty_ = true;
        if (a == ACT_BACK || a == ACT_MENU || a == ACT_NAV_LEFT) { app.popScreen(); return; }
        if (n_ <= 0) { if (a == ACT_CONFIRM) app.popScreen(); return; }
        if (a == ACT_NAV_UP) { sel_ = (sel_ + n_ - 1) % n_; note_[0] = 0; }
        else if (a == ACT_NAV_DOWN) { sel_ = (sel_ + 1) % n_; note_[0] = 0; }
        else if (a == ACT_CONFIRM || a == ACT_NAV_RIGHT) {
            const AppEntry &e = app_[sel_];
            if (group_ == G_ONE_TOUCH) {
                const bool ok = apps_->setOneTouch(e.package);
                if (ok) strcpy(choice_, e.package);
                say(ok ? "원터치로 시작할 앱을 저장했습니다" : "저장하지 못했습니다");
            } else if (!apps_->canLaunch()) say("Android가 실행되고 있지 않아 시작할 수 없습니다");
            else say(apps_->launch(e.package) ? "시작하는 중..." : "이 앱은 시작할 수 없습니다");
        }
    }

    void draw(Canvas &c, App &app) {
        const Gfx &g = app.gfx();
        dirty_ = false;
        c.fillRect(0, 0, PANEL_W, PANEL_H, kBg);
        line(c, g, GF_UI_27, 24, 38, group_ == G_LIST ? "애플리케이션 목록" : group_ == G_INTRO ? "소개" : "원터치(NFC)", kWhite);
        c.fillRect(LX(24), 52, LX(829) - LX(24), 2, kSel);
        if (group_ == G_INTRO) {
            static const char *const text[] = { "카메라에 앱을 추가해 기능을 늘릴 수 있습니다.", "",
                "내장 앱: 스마트 리모컨", "스마트폰에서 화면을 보며 촬영합니다.", "",
                "설치된 앱은 애플리케이션 목록에서 볼 수 있습니다.", "앱을 시작하려면 Android가 실행되고 있어야 합니다." };
            for (unsigned i = 0; i < sizeof text / sizeof text[0]; ++i)
                line(c, g, GF_UI_24, 48, 104 + (int)i * 38, text[i], i == 2 ? kAccent : i == 0 ? kWhite : kDim);
            return;
        }
        if (n_ < 0) line(c, g, GF_UI_26, 48, 200, "앱 저장 영역을 읽지 못했습니다", kAccent);
        if (n_ == 0) line(c, g, GF_UI_26, 48, 200, "설치된 앱이 없습니다", kDim);
        if (sel_ < first_) first_ = sel_;
        if (sel_ >= first_ + VISIBLE) first_ = sel_ - VISIBLE + 1;
        for (int i = first_; i < n_ && i < first_ + VISIBLE; ++i) {
            const int y = TOP + (i - first_) * PITCH;
            const bool on = i == sel_;
            c.fillRect(LX(24), y, LX(829) - LX(24), HEIGHT, on ? kSel : kCard);
            if (group_ == G_ONE_TOUCH && !strcmp(app_[i].package, choice_)) checkIcon(c, LX(40), y + 18, on ? kWhite : kAccent);
            char s[80];
            fitText(g, GF_UI_26, app_[i].name, LX(680) - LX(76), s, sizeof s);
            line(c, g, GF_UI_26, 76, y + 33, s, on ? kWhite : kDim);
            const char *kind = app_[i].builtIn ? "내장" : "";
            g.text(c, GF_UI_20, LX(805) - g.textWidth(GF_UI_20, kind), y + 32, kind, on ? kWhite : kDim, false);
        }
        line(c, g, GF_UI_20, 24, 440, note_, kAccent);
    }

private:
    static void line(Canvas &c, const Gfx &g, int font, int x, int y, const char *s, Color col) { g.text(c, font, LX(x), y, s, col, false); }
    void say(const char *s) { snprintf(note_, sizeof note_, "%s", s); }

    AppCatalog *apps_;
    const int group_;
    AppEntry app_[MAX_APPS];
    int n_, sel_, first_;
    bool dirty_;
    char note_[96], choice_[72];
};

} // namespace

Screen *createAppsScreen(App &app, int group) {
    if (group != G_LIST && group != G_INTRO && group != G_ONE_TOUCH) return 0;
    AppCatalog *apps = app.camera() ? app.camera()->appCatalog() : 0;
    return apps || group == G_INTRO ? new AppsScreen(apps, group) : 0;
}

} // namespace uicore
