// Movie player. The camera decodes onto the video plane; this screen is the transparent plane above it with our
// own controls (docs/RE/playback/0014). OK = play / pause, left / right = fast reverse / forward (one frame while
// paused), up / down = volume, MENU / PLAY = stop.
#include "uicore/screen.h"
#include "uicore/app.h"
#include "uicore/camera_model.h"
#include "uicore/canvas.h"
#include "uicore/gfx.h"
#include "uicore/menu_gen.h"
#include "uicore/platform.h"
#include <stdio.h>
#include <string.h>

namespace uicore {
namespace {

const Color kWhite = { 255, 255, 255, 255 };
const Color kDim   = { 0xbf, 0xc2, 0xc6, 255 };
const Color kBar   = { 0, 0, 0, 150 };
const Color kTrack = { 0x55, 0x58, 0x5c, 255 };
enum { BAR_Y = PANEL_H - 84, OSD_MS = 3000 };

class MovieScreen : public Screen {
public:
    MovieScreen(Media *media, const char *name) : media_(media), volume_(-1), volumeItem_(menuItemIndex("volume")), osdUntil_(0), volumeUntil_(0),
                                             dirty_(true), leave_(0), lastFrame_(0) {
        snprintf(name_, sizeof name_, "%s", name);
        memset(&st_, 0, sizeof st_);
        st_.state = MovieStatus::OPENING;
        memset(&drawn_, 0, sizeof drawn_);
    }
    ~MovieScreen() { media_->movieClose(); }
    const char *title() const { return "MOVIE"; }
    Context context() const { return CTX_PLAYBACK; }
    bool wantsFrame() const { return true; }

    void update(App &app) {
        media_->movieStatus(&st_);
        const long now = app.nowMs();
        if (st_.state == MovieStatus::ENDED) { close(app); return; }
        if (st_.state == MovieStatus::FAIL) {
            if (!leave_) { media_->movieClose(); leave_ = now + 2500; }
            else if (now >= leave_) { close(app); return; }
        }
        if (st_.state != MovieStatus::PLAY) osdUntil_ = now + OSD_MS;
    }

    void onAction(Action a, int value, App &app) {
        if (!value) return;
        if (a == ACT_MENU || a == ACT_PLAYBACK || a == ACT_BACK) { close(app); return; }
        osdUntil_ = app.nowMs() + OSD_MS;
        dirty_ = true;
        const int s = st_.state;
        if (a == ACT_NAV_UP || a == ACT_NAV_DOWN) { volume(app, a == ACT_NAV_UP ? +1 : -1); return; }
        if (s == MovieStatus::OPENING || s == MovieStatus::FAIL) return;
        const bool ahead = a == ACT_NAV_RIGHT || a == ACT_DIAL_MAIN_CW, behind = a == ACT_NAV_LEFT || a == ACT_DIAL_MAIN_CCW;
        if (a == ACT_CONFIRM) media_->movieCommand(s == MovieStatus::PLAY ? MOVIE_PAUSE : MOVIE_PLAY);
        else if (ahead) media_->movieCommand(s == MovieStatus::PAUSE ? MOVIE_NEXT_FRAME : MOVIE_FAST);
        else if (behind) media_->movieCommand(s == MovieStatus::PAUSE ? MOVIE_PREV_FRAME : MOVIE_REVERSE);
    }

    void draw(Canvas &c, App &app) {
        const long now = app.nowMs();
        const bool osd = now < osdUntil_, vol = now < volumeUntil_;
        const bool consecutive = app.frame() == lastFrame_ || app.frame() == lastFrame_ + 1;
        lastFrame_ = app.frame();
        if (!dirty_ && consecutive && drawn_.osd == osd && drawn_.vol == vol && drawn_.state == st_.state &&
            (!osd || (drawn_.sec == st_.posSec && drawn_.x == barX()))) return;
        dirty_ = false;
        drawn_.osd = osd; drawn_.vol = vol; drawn_.state = st_.state; drawn_.sec = st_.posSec; drawn_.x = barX();
        const Gfx &g = app.gfx();
        const bool blank = st_.state == MovieStatus::OPENING || st_.state == MovieStatus::FAIL;
        c.clear(blank ? rgba(0, 0, 0, 255) : rgba(0, 0, 0, 0));
        if (blank) {
            const char *s = st_.state == MovieStatus::FAIL ? "이 동영상을 재생할 수 없습니다" : "동영상 여는 중...";
            g.text(c, GF_UI_26, (PANEL_W - g.textWidth(GF_UI_26, s)) / 2, 250, s, kWhite, false);
        }
        if (vol && volume_ >= 0) {
            char b[32];
            snprintf(b, sizeof b, "음량 %d", volume_);
            c.fillRect(PANEL_W - 140, 44, 130, 38, kBar);
            g.text(c, GF_UI_24, PANEL_W - 128, 72, b, kWhite, true);
        }
        if (!osd) return;
        c.fillRect(0, 0, PANEL_W, 34, kBar);
        g.text(c, GF_UI_20, 10, 25, name_, kWhite, true);
        if (blank) return;
        const char *mark = st_.state == MovieStatus::PLAY ? "재생" : st_.state == MovieStatus::PAUSE ? "일시정지"
                         : st_.state == MovieStatus::FAST ? "빨리감기" : "되감기";
        g.text(c, GF_UI_20, PANEL_W - 10 - g.textWidth(GF_UI_20, mark), 25, mark, kWhite, true);
        c.fillRect(0, BAR_Y, PANEL_W, PANEL_H - BAR_Y, kBar);
        char t[48];
        snprintf(t, sizeof t, "%d:%02d / %d:%02d", st_.posSec / 60, st_.posSec % 60, st_.totalSec / 60, st_.totalSec % 60);
        g.text(c, GF_UI_20, 10, BAR_Y + 26, t, kWhite, true);
        c.fillRect(10, BAR_Y + 36, PANEL_W - 20, 6, kTrack);
        c.fillRect(10, BAR_Y + 36, barX(), 6, sonyOrange());
        g.text(c, GF_UI_19, 10, PANEL_H - 12, st_.state == MovieStatus::PAUSE ? "OK 재생   좌우 한 장면씩   위아래 음량   재생 정지"
                                                                              : "OK 일시정지   좌우 되감기/빨리감기   위아래 음량   재생 정지", kDim, true);
    }

private:
    int barX() const {
        if (st_.total <= 0) return 0;
        const int p = st_.pos < 0 ? 0 : st_.pos > st_.total ? st_.total : st_.pos;
        return (int)((long long)(PANEL_W - 20) * p / st_.total);
    }
    // The volume row of the menu (S80): option i is level i.
    void volume(App &app, int step) {
        if (volumeItem_ < 0) return;
        const int now = app.model().readOption(volumeItem_), want = now + step;
        if (now < 0) return;
        volume_ = now;
        if (want >= 0 && want < kMenuItems[volumeItem_].nOpts) {
            app.model().applySetting(volumeItem_, want);
            volume_ = want;
        }
        volumeUntil_ = app.nowMs() + 1500;
    }
    void close(App &app) {
        media_->movieClose();
        app.popScreen();
    }

    Media *media_;
    char name_[20];
    MovieStatus st_;
    int volume_, volumeItem_;
    long osdUntil_, volumeUntil_;
    bool dirty_;
    long leave_;
    unsigned lastFrame_;
    struct { bool osd, vol; int state, sec, x; } drawn_;
};

} // namespace

Screen *createMovieScreen(App &app, int item) {
    MediaEntry e;
    if (!app.media() || !app.media()->describe(item, &e) || !app.media()->movieOpen(item)) return 0;
    return new MovieScreen(app.media(), e.name);
}

} // namespace uicore
