// Access point settings, WPS push and device name (menu S61, S62, S63; docs/RE/menu/0020).
// The work is done by uicore::Wireless; this screen only shows and edits.
#include "wifi.h"
#include "uicore/screen.h"
#include "uicore/app.h"
#include "uicore/camera_model.h"
#include "uicore/canvas.h"
#include "uicore/gfx.h"
#include "uicore/log.h"
#include "uicore/wireless.h"
#include "../widgets/text_input.h"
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

enum { G_WPS = 162, G_NAME = 163, G_AP = 164 };
enum Page { P_START, P_LIST, P_SAVED, P_MANUAL, P_FORM, P_DELETE, P_NAME, P_BUSY, P_MESSAGE, P_CLOSE };
enum Job { J_CONNECT, J_REMOVE, J_WPS };
enum Id { R_AP = 0, R_RESCAN = 100, R_MANUAL, R_SAVED, R_NEW, R_PIN, R_PUSH, R_SSID, R_SECURITY, R_KEY, R_AUTO_IP, R_IP, R_MASK,
          R_GATEWAY, R_PRIORITY, R_CONNECT, R_DELETE, R_CANCEL, R_DELETE_YES, R_NAME };
enum { TOP = 64, PITCH = 52, HEIGHT = 48, VISIBLE = 7, MAX_AP = 32, MAX_ROWS = MAX_AP + 8 };

const char *securityName(int s) {
    switch (s) { case APS_OPEN: return "없음"; case APS_WEP: return "WEP"; case APS_WPA: return "WPA/WPA2"; default: return "지원하지 않음"; }
}
const char *resultText(int r) {
    switch (r) {
        case Wireless::WRONG_KEY:       return "비밀번호가 올바르지 않습니다";
        case Wireless::WRONG_KEY_OR_IP: return "비밀번호나 IP 주소 설정이 올바르지 않습니다";
        case Wireless::NOT_FOUND:       return "액세스 포인트를 찾을 수 없습니다";
        case Wireless::WRONG_IP:        return "연결할 수 없습니다. IP 주소를 확인하세요";
        case Wireless::TIMEOUT:         return "시간이 초과되었습니다";
        case Wireless::CANCELLED:       return "취소했습니다";
        default:                        return "네트워크 오류가 발생했습니다";
    }
}

class WirelessScreen : public Screen {
public:
    WirelessScreen(Wireless *w, int group) : w_(w), group_(group), page_(P_START), back_(P_LIST), formFrom_(P_LIST), nAp_(-1), nSaved_(0),
        n_(0), sel_(0), first_(0), job_(J_CONNECT), pin_(false), drawnClose_(false), dirty_(true), polled_(0), since_(0), scanAt_(0), error_(0), field_(0) {
        text_[0] = note_[0] = 0;
        if (group == G_NAME) { page_ = P_NAME; rows(); }
    }
    ~WirelessScreen() { if (group_ != G_NAME) w_->end(); }   // also when a half press closes every screen
    const char *title() const { return "WIRELESS"; }
    bool wantsFrame() const { return dirty_ || page_ == P_START || page_ == P_BUSY; }

    void update(App &app) {
        const long now = app.nowMs();
        if (page_ == P_CLOSE) { if (drawnClose_) app.popScreen(); return; }
        if (page_ == P_START) {
            if (!since_) since_ = now;
            const int s = w_->state();
            if (s == Wireless::FAILED) message("Wi-Fi를 시작하지 못했습니다", P_CLOSE);
            else if (s == Wireless::READY && group_ == G_WPS) startWps(false, P_CLOSE);
            else if (s == Wireless::READY) { nSaved_ = w_->saved(saved_, MAX_AP); go(P_LIST); }
            return;
        }
        if (page_ == P_BUSY) {
            char t[40];
            const int r = w_->result(t, sizeof t);
            if (r == Wireless::RUNNING) { if (t[0]) snprintf(text_, sizeof text_, "%s", t); return; }
            finished(r, t);
            return;
        }
        if (page_ == P_LIST && now - polled_ >= 1000) {
            polled_ = now;
            const int id = n_ ? id_[sel_] : 0;
            char ssid[33] = "";
            if (id < nAp_) strcpy(ssid, ap_[id].ssid);
            const int n = w_->found(ap_, MAX_AP);
            if (nAp_ >= 0) scanAt_ = 0;
            else if (!scanAt_) scanAt_ = now;
            if (n < 0 || (!n && scanAt_ && now - scanAt_ < 10000)) return;      // the first list is empty until the scan ends
            const bool fresh = nAp_ < 0 && !sel_;
            nAp_ = n;
            rows();
            if (fresh) sel_ = 0;
            else if (!strcmp(ssid, "") || id >= R_RESCAN) select(id);              // the cursor stays on its row
            else for (int i = 0; i < nAp_; ++i) if (!strcmp(ap_[i].ssid, ssid)) sel_ = i;
        }
    }

    void onAction(Action a, int value, App &app) {
        if (!value) return;                                 // key release
        dirty_ = true;
        const bool leave = a == ACT_BACK || a == ACT_MENU || a == ACT_NAV_LEFT;
        if (page_ == P_CLOSE) return;
        if (page_ == P_START) { if (leave) go(P_CLOSE); return; }
        if (page_ == P_BUSY) { if (leave && job_ != J_REMOVE) { w_->cancel(); snprintf(note_, sizeof note_, "취소하는 중..."); } return; }
        if (page_ == P_MESSAGE) { if (leave || a == ACT_CONFIRM) go(back_); return; }
        if (a == ACT_NAV_UP && n_) sel_ = (sel_ + n_ - 1) % n_;
        else if (a == ACT_NAV_DOWN && n_) sel_ = (sel_ + 1) % n_;
        else if (leave) up();
        else if ((a == ACT_CONFIRM || a == ACT_NAV_RIGHT) && n_) choose(app);
        note_[0] = 0;
        if (error_) { snprintf(note_, sizeof note_, "%s", error_); error_ = 0; }
    }

    void draw(Canvas &c, App &app) {
        const Gfx &g = app.gfx();
        dirty_ = false;
        c.fillRect(0, 0, PANEL_W, PANEL_H, kBg);
        line(c, g, GF_UI_27, 24, 38, heading(), kWhite);
        c.fillRect(LX(24), 52, LX(829) - LX(24), 2, kSel);
        switch (page_) {
            case P_START: line(c, g, GF_UI_26, 48, 200, "Wi-Fi 시작 중...", kDim); return;
            case P_CLOSE: line(c, g, GF_UI_26, 48, 200, "Wi-Fi 종료 중...", kDim); drawnClose_ = true; return;
            case P_MESSAGE:
                line(c, g, GF_UI_26, 48, 200, text_, kAccent);
                line(c, g, GF_UI_20, 48, 244, note_, kDim);
                return;
            case P_BUSY: busy(c, g); return;
            case P_DELETE: {
                char s[80];
                fitText(g, GF_UI_26, form_.ssid, LX(780) - LX(48), s, sizeof s);
                line(c, g, GF_UI_26, 48, 110, s, kWhite);
                line(c, g, GF_UI_24, 48, 150, "이 액세스 포인트의 연결 정보를 삭제할까요?", kDim);
                break;
            }
            case P_LIST:
                if (nAp_ < 0) line(c, g, GF_UI_20, 560, 38, "검색 중...", kAccent);
                else if (!nAp_) line(c, g, GF_UI_20, 480, 38, "검색된 액세스 포인트 없음", kAccent);
                break;
            case P_SAVED: if (nSaved_ <= 0) line(c, g, GF_UI_26, 48, 200, "등록된 액세스 포인트가 없습니다", kDim); break;
            default: break;
        }
        const int top = page_ == P_DELETE ? 200 : TOP;
        if (sel_ < first_) first_ = sel_;
        if (sel_ >= first_ + VISIBLE) first_ = sel_ - VISIBLE + 1;
        for (int i = first_; i < n_ && i < first_ + VISIBLE; ++i) row(c, g, i, top + (i - first_) * PITCH);
        if (n_ > VISIBLE) {
            const int h = VISIBLE * PITCH;
            c.fillRect(LX(836), TOP, 3, h, kCard);
            c.fillRect(LX(836), TOP + h * first_ / n_, 3, h * VISIBLE / n_, kDim);
        }
        line(c, g, GF_UI_20, 24, 462, note_, kAccent);
    }

private:
    static void line(Canvas &c, const Gfx &g, int font, int x, int y, const char *s, Color col) { g.text(c, font, LX(x), y, s, col, false); }

    const char *heading() const {
        if (group_ == G_WPS) return "WPS 푸시";
        if (group_ == G_NAME) return "장치 이름 편집";
        switch (page_) {
            case P_SAVED: return "등록된 액세스 포인트";
            case P_MANUAL: return "수동 등록";
            case P_DELETE: return "액세스 포인트 삭제";
            default: return "액세스 포인트 설정";
        }
    }

    void busy(Canvas &c, const Gfx &g) const {
        const bool pin = job_ == J_WPS && pin_;
        const char *what = job_ == J_CONNECT ? "연결하고 등록하는 중..." : job_ == J_REMOVE ? "삭제하는 중..." :
                           pin ? "공유기에 이 PIN을 입력하세요" : "2분 안에 공유기의 WPS 버튼을 누르세요";
        line(c, g, GF_UI_26, 48, 170, what, kWhite);
        if (pin) {                                          // textBig() holds four of these digits
            const char *p = text_[0] ? text_ : "--------";
            const char half[2][5] = { { p[0], p[1], p[2], p[3], 0 }, { p[4], p[5], p[6], p[7], 0 } };
            g.textBig(c, GF_OSD_40, PANEL_W / 2 - 90, 250, half[0], kAccent, 2, 2, false);
            g.textBig(c, GF_OSD_40, PANEL_W / 2 + 90, 250, half[1], kAccent, 2, 2, false);
        }
        else if (job_ != J_WPS) line(c, g, GF_UI_24, 48, 210, text_, kDim);
        if (job_ != J_REMOVE) line(c, g, GF_UI_20, 48, 350, note_[0] ? note_ : "MENU 취소", kDim);
    }

    const AccessPoint &apAt(int i) const { return page_ == P_SAVED ? saved_[i] : ap_[i]; }

    void row(Canvas &c, const Gfx &g, int i, int y) const {
        const bool on = i == sel_;
        const int id = id_[i];
        c.fillRect(LX(24), y, LX(829) - LX(24), HEIGHT, on ? kSel : kCard);
        const Color text = on ? kWhite : kDim;
        char s[80];
        if (id < R_RESCAN) {
            const AccessPoint &ap = apAt(id);
            const bool known = ap.saved || page_ == P_SAVED;
            if (known) checkIcon(c, LX(40), y + 18, on ? kWhite : kAccent);
            fitText(g, GF_UI_26, ap.ssid[0] ? ap.ssid : "(이름 없음)", LX(560) - LX(76), s, sizeof s);
            line(c, g, GF_UI_26, 76, y + 33, s, kWhite);
            const char *kind = ap.priority && known ? "우선 연결" : securityName(ap.security);
            g.text(c, GF_UI_20, LX(740) - g.textWidth(GF_UI_20, kind), y + 32, kind, text, false);
            if (ap.security != APS_OPEN) lockIcon(c, LX(752), y + 15, text);
            if (page_ == P_LIST) bars(c, LX(784), y + 34, ap.signal, false);
            return;
        }
        const char *value = "";
        const char *name = "";
        switch (id) {
            case R_RESCAN:   name = "다시 검색"; break;
            case R_MANUAL:   name = "수동 등록"; break;
            case R_SAVED:    name = "등록된 액세스 포인트"; snprintf(s, sizeof s, "%d", nSaved_ < 0 ? 0 : nSaved_); value = s; break;
            case R_NEW:      name = "SSID 직접 입력"; break;
            case R_PUSH:     name = "WPS 푸시"; break;
            case R_PIN:      name = "WPS PIN"; break;
            case R_SSID:     name = "SSID"; value = form_.ssid[0] ? form_.ssid : "입력"; break;
            case R_SECURITY: name = "보안"; value = securityName(form_.security); break;
            case R_KEY:      name = "비밀번호"; value = form_.key[0] ? "********" : "입력"; break;
            case R_AUTO_IP:  name = "IP 주소 설정"; value = form_.autoIp ? "자동" : "수동"; break;
            case R_IP:       name = "IP 주소"; value = form_.ip[0] ? form_.ip : "입력"; break;
            case R_MASK:     name = "서브넷 마스크"; value = form_.mask[0] ? form_.mask : "입력"; break;
            case R_GATEWAY:  name = "기본 게이트웨이"; value = form_.gateway[0] ? form_.gateway : "입력"; break;
            case R_PRIORITY: name = "우선 연결"; value = form_.priority ? "켬" : "끔"; break;
            case R_CONNECT:  name = "연결하고 등록"; break;
            case R_DELETE:   name = "삭제"; break;
            case R_CANCEL:   name = "취소"; break;
            case R_DELETE_YES: name = "삭제"; break;
            case R_NAME:     name = "장치 이름"; value = name_[0] ? name_ : "--"; break;
        }
        line(c, g, GF_UI_26, 48, y + 33, name, id == R_CONNECT && !on ? kAccent : text);
        char v[80];
        fitText(g, GF_UI_26, value, LX(805) - LX(320), v, sizeof v);
        g.text(c, GF_UI_26, LX(805) - g.textWidth(GF_UI_26, v), y + 33, v, kWhite, false);
    }

    void rows() {
        dirty_ = true;
        n_ = 0;
        switch (page_) {
            case P_LIST:
                for (int i = 0; i < nAp_; ++i) id_[n_++] = i;
                id_[n_++] = R_RESCAN; id_[n_++] = R_MANUAL; id_[n_++] = R_SAVED;
                break;
            case P_SAVED: for (int i = 0; i < nSaved_; ++i) id_[n_++] = i; break;
            case P_MANUAL: id_[n_++] = R_NEW; id_[n_++] = R_PUSH; id_[n_++] = R_PIN; break;
            case P_FORM:
                id_[n_++] = R_SSID; id_[n_++] = R_SECURITY;
                if (form_.security != APS_OPEN) id_[n_++] = R_KEY;
                id_[n_++] = R_AUTO_IP;
                if (!form_.autoIp) { id_[n_++] = R_IP; id_[n_++] = R_MASK; id_[n_++] = R_GATEWAY; }
                id_[n_++] = R_PRIORITY; id_[n_++] = R_CONNECT;
                if (form_.saved) id_[n_++] = R_DELETE;
                break;
            case P_DELETE: id_[n_++] = R_CANCEL; id_[n_++] = R_DELETE_YES; break;
            case P_NAME: id_[n_++] = R_NAME; if (!w_->deviceName(name_, sizeof name_)) name_[0] = 0; break;
            default: break;
        }
        if (sel_ >= n_) sel_ = n_ ? n_ - 1 : 0;
    }
    void select(int id) { for (int i = 0; i < n_; ++i) if (id_[i] == id) sel_ = i; }

    void go(int page) {
        page_ = page;
        sel_ = first_ = 0;
        note_[0] = 0;
        error_ = 0;
        rows();
    }
    void up() {
        switch (page_) {
            case P_LIST: case P_NAME: go(P_CLOSE); break;
            case P_SAVED: go(P_LIST); select(R_SAVED); break;
            case P_MANUAL: go(P_LIST); select(R_MANUAL); break;
            case P_FORM: go(formFrom_); break;
            case P_DELETE: go(P_FORM); select(R_DELETE); break;
        }
    }
    void message(const char *t, int back) {
        snprintf(text_, sizeof text_, "%s", t);
        back_ = back;
        go(P_MESSAGE);
    }
    void openForm(const AccessPoint &ap, bool stored) {
        form_ = ap;
        form_.saved |= stored;
        formFrom_ = page_;
        go(P_FORM);
        select(!form_.ssid[0] ? R_SSID : form_.security != APS_OPEN && !form_.key[0] ? R_KEY : R_CONNECT);
    }
    void busyPage(int job, const char *t) {
        job_ = job;
        go(P_BUSY);
        snprintf(text_, sizeof text_, "%s", t);
    }
    void startWps(bool pin, int back) {
        pin_ = pin;
        back_ = back;
        if (w_->savedFull()) { message("등록할 수 있는 수를 넘었습니다", back); snprintf(note_, sizeof note_, "등록된 액세스 포인트를 삭제한 뒤 다시 하세요"); }
        else if (w_->startWps(pin)) busyPage(J_WPS, "");
        else message("WPS를 시작하지 못했습니다", back);
    }
    void finished(int r, const char *name) {
        nSaved_ = w_->saved(saved_, MAX_AP);
        nAp_ = -1;
        scanAt_ = 0;
        const int back = job_ == J_WPS ? back_ : r == Wireless::OK ? (int)P_LIST : (int)P_FORM;
        if (r != Wireless::OK) {
            message(resultText(r), back);
            // The camera's network service reports a refused WPA password like this too.
            if (r == Wireless::NOT_FOUND && job_ == J_CONNECT && form_.security == APS_WPA) snprintf(note_, sizeof note_, "비밀번호도 확인하세요");
            return;
        }
        message(job_ == J_REMOVE ? "삭제했습니다" : "등록했습니다", back);
        if (job_ == J_WPS) snprintf(note_, sizeof note_, "%s", name);
        else snprintf(note_, sizeof note_, "%s", form_.ssid);
    }

    void choose(App &app) {
        const int id = id_[sel_];
        error_ = 0;
        if (id < R_RESCAN) {
            const AccessPoint ap = apAt(id);
            if (ap.security == APS_UNSUPPORTED) error_ = "지원하지 않는 보안 방식입니다";
            else openForm(ap, page_ == P_SAVED);
            return;
        }
        switch (id) {
            case R_RESCAN: nAp_ = -1; scanAt_ = 0; w_->scan(); rows(); sel_ = first_ = 0; break;
            case R_MANUAL: go(P_MANUAL); break;
            case R_SAVED: nSaved_ = w_->saved(saved_, MAX_AP); go(P_SAVED); break;
            case R_NEW: { AccessPoint fresh; fresh.security = APS_WPA; openForm(fresh, false); break; }
            case R_PUSH: startWps(false, P_LIST); break;
            case R_PIN: startWps(true, P_LIST); break;
            case R_SSID:
                if (form_.handle) error_ = "검색된 액세스 포인트의 SSID는 바꿀 수 없습니다";
                else edit(app, "SSID", form_.ssid, 1, 32, TV_SSID, TG_ALL, false);
                break;
            case R_SECURITY:
                if (form_.handle) error_ = "검색된 액세스 포인트의 보안은 바꿀 수 없습니다";
                else { form_.security = form_.security == APS_WPA ? APS_OPEN : form_.security + 1; form_.key[0] = 0; rows(); }
                break;
            case R_KEY:
                if (form_.security == APS_WEP) edit(app, "비밀번호", form_.key, 5, 26, TV_WEP_KEY, TG_ALL, true);
                else edit(app, "비밀번호", form_.key, 8, 64, TV_WIFI_PSK, TG_ALL, true);
                break;
            case R_AUTO_IP: form_.autoIp = !form_.autoIp; rows(); select(R_AUTO_IP); break;
            case R_IP: address(app, "IP 주소", form_.ip); break;
            case R_MASK: address(app, "서브넷 마스크", form_.mask); break;
            case R_GATEWAY: address(app, "기본 게이트웨이", form_.gateway); break;
            case R_PRIORITY: form_.priority = !form_.priority; break;
            case R_CONNECT: connect(); break;
            case R_DELETE: go(P_DELETE); break;
            case R_CANCEL: up(); break;
            case R_DELETE_YES: if (w_->removeAp(form_.handle)) busyPage(J_REMOVE, form_.ssid); else message(resultText(Wireless::ERROR), P_FORM); break;
            case R_NAME: edit(app, "장치 이름", name_, 1, 20, TV_NAME, TG_ALL, false); break;
        }
    }

    void connect() {
        if (!form_.ssid[0]) error_ = "SSID를 입력하세요";
        else if (form_.security != APS_OPEN && !form_.key[0]) error_ = "비밀번호를 입력하세요";
        else if (!form_.autoIp && (!validIpv4(form_.ip) || !validIpv4(form_.mask))) error_ = "IP 주소와 서브넷 마스크를 입력하세요";
        else if (!form_.autoIp && !validIpv4(form_.gateway)) error_ = "기본 게이트웨이를 입력하세요";
        else if (!form_.saved && w_->savedFull()) error_ = "등록할 수 있는 수를 넘었습니다";
        else if (w_->registerAp(form_)) busyPage(J_CONNECT, form_.ssid);
        else message(resultText(Wireless::ERROR), P_FORM);
    }

    void address(App &app, const char *title, char *field) {
        edit(app, title, field, 7, 15, TV_IPV4, TG_DIGIT | TG_SYMBOL, false);
    }
    void edit(App &app, const char *title, char *field, int minLen, int maxLen, int validator, unsigned groups, bool secret) {
        const TextField f = { "", title, field };
        TextConstraints c = TextConstraints();
        c.minLen = minLen; c.maxLen = maxLen; c.validator = validator; c.groups = groups; c.secret = secret;
        c.allowSpace = validator != TV_IPV4;
        field_ = field;
        editText(app, f, c, edited, this);
    }
    static bool edited(void *user, bool ok, const char *text, TextEditRequest *) {
        WirelessScreen *s = (WirelessScreen *)user;
        s->dirty_ = true;
        if (!ok) return false;
        if (s->field_ == s->name_) {
            const bool written = s->w_->setDeviceName(text);
            s->rows();
            snprintf(s->note_, sizeof s->note_, "%s", written ? "장치 이름을 바꿨습니다" : "장치 이름을 바꾸지 못했습니다");
            return false;
        }
        strcpy(s->field_, text);                            // maxLen of edit() fits every field
        return false;
    }

    Wireless *w_;
    const int group_;
    int page_, back_, formFrom_;
    AccessPoint ap_[MAX_AP], saved_[MAX_AP], form_;
    int nAp_, nSaved_;
    int id_[MAX_ROWS], n_, sel_, first_;
    int job_;
    bool pin_, drawnClose_;
    bool dirty_;
    long polled_, since_, scanAt_;
    char text_[96], note_[96], name_[64];
    const char *error_;
    char *field_;
};

} // namespace

Screen *createWirelessScreen(App &app, int group) {
    if (group != G_WPS && group != G_NAME && group != G_AP) return 0;
    Wireless *w = app.camera() ? app.camera()->wireless() : 0;
    if (!w || (group != G_NAME && !w->begin())) return 0;
    return new WirelessScreen(w, group);
}

} // namespace uicore
