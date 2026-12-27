// Send to a smartphone, save on a computer, show on a TV (menu S56, S57, S58; docs/RE/menu/0020).
// The work is done by uicore::MediaLink; this screen follows it.
#include "wifi.h"
#include "uicore/screen.h"
#include "uicore/app.h"
#include "uicore/camera_model.h"
#include "uicore/canvas.h"
#include "uicore/gfx.h"
#include "uicore/media_link.h"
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

enum { G_PHONE = 173, G_PC = 174, G_TV = 175 };
enum { TOP = 64, PITCH = 52, HEIGHT = 48, VISIBLE = 7, MAX_DEVICES = 16 };
enum Page { P_CHOOSE, P_RUN, P_CLOSE };

const struct { int kind; const char *name; } kPhone[] = {
    { MediaLink::PHONE_IMAGE, "이 이미지" }, { MediaLink::PHONE_DATE, "이 날짜의 모든 이미지" }, { MediaLink::PHONE_BROWSE, "스마트폰에서 선택" } };

const char *errorText(int e) {
    switch (e) {
        case MediaLink::ERR_NO_AP:         return "연결할 액세스 포인트를 찾을 수 없습니다";
        case MediaLink::ERR_NO_DEVICE:     return "장치를 찾을 수 없습니다";
        case MediaLink::ERR_AUTH:          return "인증하지 못했습니다. 액세스 포인트 설정을 확인하세요";
        case MediaLink::ERR_UNSUPPORTED:   return "이 장치는 이미지를 표시할 수 없습니다";
        case MediaLink::ERR_PIN:           return "이 스마트폰은 PIN 입력이 필요해 연결할 수 없습니다";
        case MediaLink::ERR_NO_COMPUTER:   return "저장할 컴퓨터가 설정되어 있지 않습니다";
        case MediaLink::ERR_COMPUTER_AWAY: return "저장할 컴퓨터에 연결할 수 없습니다";
        case MediaLink::ERR_DISCONNECTED:  return "네트워크 연결이 끊어졌습니다";
        case MediaLink::ERR_CANCELLED:     return "취소했습니다";
        case MediaLink::ERR_NO_CARD:       return "메모리 카드가 없습니다";
        case MediaLink::ERR_AIRPLANE:      return "비행기 모드가 켜져 있습니다";
        case MediaLink::ERR_NO_IMAGE:      return "보낼 이미지가 없습니다";
        default:                           return "네트워크 오류가 발생했습니다";
    }
}

class LinkScreen : public Screen {
public:
    LinkScreen(MediaLink *l, int group) : l_(l), group_(group), page_(P_CHOOSE), n_(0), sel_(0), first_(0), drawnClose_(false), dirty_(true), polled_(0) {
        memset(&s_, 0, sizeof s_);
        if (group == G_PHONE) n_ = 3;
        else start(group == G_PC ? MediaLink::COMPUTER : MediaLink::TV);
    }
    ~LinkScreen() { l_->end(); }
    const char *title() const { return "LINK"; }
    bool wantsFrame() const { return dirty_ || page_ != P_CHOOSE; }

    void update(App &app) {
        if (page_ == P_CLOSE) { if (drawnClose_) app.popScreen(); return; }
        if (page_ != P_RUN || !ok_) return;
        const int before = s_.state;
        l_->status(&s_);
        if (s_.state != before) { sel_ = first_ = n_ = 0; dirty_ = true; }
        if (s_.state == MediaLink::DEVICES && app.nowMs() - polled_ >= 1000) {
            polled_ = app.nowMs();
            const int handle = n_ ? dev_[sel_].handle : 0;
            const int n = l_->devices(dev_, MAX_DEVICES);
            if (n >= 0) n_ = n;
            sel_ = 0;
            for (int i = 0; i < n_; ++i) if (dev_[i].handle == handle) sel_ = i;
        }
    }

    void onAction(Action a, int value, App &app) {
        if (!value || page_ == P_CLOSE) return;
        dirty_ = true;
        const bool ok = a == ACT_CONFIRM, leave = a == ACT_BACK || a == ACT_MENU;
        if (page_ == P_RUN && s_.state == MediaLink::ASK_PHONE && (ok || leave)) { l_->answer(ok); return; }
        if (a == ACT_NAV_UP && n_) sel_ = (sel_ + n_ - 1) % n_;
        else if (a == ACT_NAV_DOWN && n_) sel_ = (sel_ + 1) % n_;
        else if (leave || a == ACT_NAV_LEFT) { if (page_ == P_CHOOSE) app.popScreen(); else page_ = P_CLOSE; }
        else if (page_ == P_CHOOSE && (ok || a == ACT_NAV_RIGHT)) start(kPhone[sel_].kind);
        else if (page_ == P_RUN && ok) {
            if (s_.state == MediaLink::DEVICES && n_) l_->choose(dev_[sel_].handle);
            else if (s_.state == MediaLink::FAILED && canRetry()) l_->search();
            else if (s_.state == MediaLink::FAILED || s_.state == MediaLink::DONE) page_ = P_CLOSE;
        }
    }

    void draw(Canvas &c, App &app) {
        const Gfx &g = app.gfx();
        dirty_ = false;
        c.fillRect(0, 0, PANEL_W, PANEL_H, kBg);
        line(c, g, GF_UI_27, 24, 38, group_ == G_PHONE ? "스마트폰으로 보내기" : group_ == G_PC ? "컴퓨터로 보내기" : "TV에서 보기", kWhite);
        c.fillRect(LX(24), 52, LX(829) - LX(24), 2, kSel);
        if (page_ == P_CLOSE) { line(c, g, GF_UI_26, 48, 200, "Wi-Fi 종료 중...", kDim); drawnClose_ = true; return; }
        if (page_ == P_CHOOSE) {
            for (int i = 0; i < n_; ++i) row(c, g, i, kPhone[i].name, "");
            return;
        }
        char t[96];
        const char *foot = "MENU 취소";
        switch (s_.state) {
            case MediaLink::STARTING: big(c, g, "Wi-Fi 시작 중..."); break;
            case MediaLink::SEARCHING: big(c, g, group_ == G_TV ? "TV를 찾는 중..." : "컴퓨터를 찾는 중..."); break;
            case MediaLink::CONNECTING: big(c, g, "연결 중..."); detail(c, g, s_.name); break;
            case MediaLink::DEVICES:
                if (!n_) big(c, g, "TV를 찾는 중...");
                if (sel_ < first_) first_ = sel_;
                if (sel_ >= first_ + VISIBLE) first_ = sel_ - VISIBLE + 1;
                for (int i = first_; i < n_ && i < first_ + VISIBLE; ++i) row(c, g, i, dev_[i].name, dev_[i].last ? "최근 연결" : "");
                break;
            case MediaLink::WAIT_PHONE:
                line(c, g, GF_UI_26, 48, 110, "스마트폰의 Wi-Fi에서 이 네트워크에 연결하세요", kWhite);
                line(c, g, GF_UI_20, 48, 170, "SSID", kDim);
                line(c, g, GF_UI_27, 48, 204, s_.ssid, kAccent);
                line(c, g, GF_UI_20, 48, 260, "비밀번호", kDim);
                line(c, g, GF_UI_27, 48, 294, s_.key, kAccent);
                line(c, g, GF_UI_20, 48, 350, "연결한 뒤 PlayMemories Mobile을 실행하세요", kDim);
                break;
            case MediaLink::ASK_PHONE:
                big(c, g, "이 스마트폰을 연결할까요?");
                detail(c, g, s_.name);
                foot = "● 연결  MENU 거절";
                break;
            case MediaLink::SENDING: big(c, g, group_ == G_PC ? "컴퓨터에 저장하는 중..." : "보내는 중..."); detail(c, g, s_.name); break;
            case MediaLink::CONNECTED:
                big(c, g, group_ == G_PHONE ? "스마트폰이 연결되었습니다" : "TV에 연결했습니다");
                detail(c, g, s_.name);
                if (group_ == G_PHONE) line(c, g, GF_UI_24, 48, 300, "PlayMemories Mobile을 실행하세요", kDim);
                else line(c, g, GF_UI_24, 48, 300, "이미지 보내기는 아직 지원하지 않습니다", kAccent);
                foot = "MENU 연결 끊기";
                break;
            case MediaLink::DONE: big(c, g, group_ == G_PC ? "저장했습니다" : "완료했습니다"); foot = "● 확인"; break;
            default:
                snprintf(t, sizeof t, "%s", errorText(s_.error));
                line(c, g, GF_UI_26, 48, 200, t, kAccent);
                if (s_.error == MediaLink::ERR_NO_COMPUTER) detail(c, g, "카메라를 USB로 컴퓨터에 연결해 먼저 설정하세요");
                foot = canRetry() ? "● 다시 검색  MENU 닫기" : "● 닫기";
                break;
        }
        line(c, g, GF_UI_20, 48, 440, foot, kDim);
    }

private:
    static void line(Canvas &c, const Gfx &g, int font, int x, int y, const char *s, Color col) { g.text(c, font, LX(x), y, s, col, false); }
    static void big(Canvas &c, const Gfx &g, const char *s) { line(c, g, GF_UI_26, 48, 200, s, kWhite); }
    static void detail(Canvas &c, const Gfx &g, const char *s) {
        char t[80];
        fitText(g, GF_UI_24, s, LX(780) - LX(48), t, sizeof t);
        line(c, g, GF_UI_24, 48, 244, t, kDim);
    }
    void row(Canvas &c, const Gfx &g, int i, const char *name, const char *value) const {
        const int y = TOP + (i - first_) * PITCH;
        const bool on = i == sel_;
        c.fillRect(LX(24), y, LX(829) - LX(24), HEIGHT, on ? kSel : kCard);
        char s[80];
        fitText(g, GF_UI_26, name, LX(600) - LX(48), s, sizeof s);
        line(c, g, GF_UI_26, 48, y + 33, s, on ? kWhite : kDim);
        g.text(c, GF_UI_20, LX(805) - g.textWidth(GF_UI_20, value), y + 32, value, on ? kWhite : kDim, false);
    }
    bool canRetry() const { return group_ == G_TV && s_.error != MediaLink::ERR_NO_CARD && s_.error != MediaLink::ERR_AIRPLANE; }
    void start(int kind) {
        ok_ = l_->begin(kind);
        page_ = P_RUN;
        n_ = sel_ = first_ = 0;
        s_.state = ok_ ? MediaLink::STARTING : MediaLink::FAILED;
        s_.error = MediaLink::ERR_UNKNOWN;
    }

    MediaLink *l_;
    const int group_;
    int page_;
    LinkDevice dev_[MAX_DEVICES];
    int n_, sel_, first_;
    bool ok_, drawnClose_, dirty_;
    long polled_;
    MediaLink::Status s_;
};

} // namespace

bool wirelessKnown(int group) { return (group >= 162 && group <= 164) || (group >= G_PHONE && group <= G_TV) || (group >= 211 && group <= 213); }

Screen *createLinkScreen(App &app, int group) {
    if (group != G_PHONE && group != G_PC && group != G_TV) return 0;
    MediaLink *l = app.camera() ? app.camera()->mediaLink() : 0;
    return l ? new LinkScreen(l, group) : 0;
}

} // namespace uicore
