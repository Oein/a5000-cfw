// Date/Time Setup, Area Setting and the DISP Button checklist (docs/RE/menu/0021), Shooting Tip List and
// AF Micro Adj. (menu/0022).
#include "uicore/screen.h"
#include "uicore/app.h"
#include "uicore/camera_model.h"
#include "uicore/canvas.h"
#include "uicore/gfx.h"
#include "uicore/menu_gen.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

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
    { -660, "미드웨이 제도" }, { -600, "하와이" }, { -540, "알래스카" }, { -480, "로스앤젤레스 / 시애틀" }, { -420, "덴버" },
    { -360, "시카고 / 멕시코시티" }, { -300, "뉴욕 / 토론토" }, { -240, "산티아고 / 핼리팩스" }, { -210, "세인트존스" },
    { -180, "상파울루 / 부에노스아이레스" }, { -120, "페르난두지노로냐" }, { -60, "아조레스 제도" }, { 0, "런던 / 리스본" },
    { 60, "파리 / 베를린 / 로마" }, { 120, "헬싱키 / 카이로 / 아테네" }, { 180, "모스크바 / 나이로비" }, { 210, "테헤란" },
    { 240, "아부다비 / 바쿠" }, { 270, "카불" }, { 300, "카라치 / 이슬라마바드" }, { 330, "델리 / 콜카타" }, { 360, "다카 / 알마티" },
    { 390, "양곤" }, { 420, "방콕 / 자카르타" }, { 480, "베이징 / 홍콩 / 싱가포르" }, { 540, "서울 / 도쿄" },
    { 570, "애들레이드 / 다윈" }, { 600, "시드니 / 멜버른" }, { 660, "누메아" }, { 720, "웰링턴 / 피지" } };
enum { AREAS = sizeof kAreas / sizeof kAreas[0] };

int daysIn(int year, int month) {
    static const signed char d[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    return month == 2 && ((year % 4 == 0 && year % 100 != 0) || year % 400 == 0) ? 29 : d[month - 1];
}
void shiftMinutes(ClockValue &v, int minutes) {
    int t = v.hour * 60 + v.minute + minutes;
    while (t < 0) {
        t += 1440;
        if (--v.day < 1) { if (--v.month < 1) { v.month = 12; --v.year; } v.day = daysIn(v.year, v.month); }
    }
    while (t >= 1440) {
        t -= 1440;
        if (++v.day > daysIn(v.year, v.month)) { v.day = 1; if (++v.month > 12) { v.month = 1; ++v.year; } }
    }
    v.hour = t / 60; v.minute = t % 60;
}
void dateText(const ClockValue &v, char *b, int n) {
    static const char *const mon[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    if (v.format == 1) snprintf(b, n, "%s-%02d-%04d", mon[v.month - 1], v.day, v.year);
    else if (v.format == 2) snprintf(b, n, "%02d/%02d/%04d", v.month, v.day, v.year);
    else if (v.format == 3) snprintf(b, n, "%02d/%02d/%04d", v.day, v.month, v.year);
    else snprintf(b, n, "%04d-%02d-%02d", v.year, v.month, v.day);
}

class EditorScreen : public Screen {
public:
    explicit EditorScreen(const char *title) : title_(title), sel_(0), note_(0) {}
    const char *title() const { return "EDITOR"; }

protected:
    static int stepOf(Action a) {
        if (a == ACT_DIAL_MAIN_CW || a == ACT_DIAL_SUB_CW) return 1;
        if (a == ACT_DIAL_MAIN_CCW || a == ACT_DIAL_SUB_CCW) return -1;
        return 0;
    }
    static bool backKey(Action a) { return a == ACT_BACK || a == ACT_MENU; }
    void head(Canvas &c, const Gfx &g, const char *footer) const {
        c.fillRect(0, 0, PANEL_W, PANEL_H, kBg);
        text(c, g, GF_UI_27, 24, 40, title_, kWhite);
        c.fillRect(LX(24), 54, LX(829) - LX(24), 2, kSel);
        text(c, g, GF_UI_20, 24, 466, footer, kDim);
        if (note_) text(c, g, GF_UI_24, 48, 430, note_, kAccent);
    }
    static void text(Canvas &c, const Gfx &g, int font, int x, int y, const char *s, Color col) { g.text(c, font, LX(x), y, s, col, false); }
    static void row(Canvas &c, const Gfx &g, int y, bool on, const char *name, const char *value) {
        c.fillRect(LX(48), y, LX(805) - LX(48), 50, on ? kSel : kCard);
        text(c, g, GF_UI_26, 72, y + 34, name, on ? kWhite : kDim);
        if (value) g.text(c, GF_UI_26, LX(781) - g.textWidth(GF_UI_26, value), y + 34, value, kWhite, false);
    }

    const char *title_;
    int sel_;
    const char *note_;
};

// ---------------------------------------------------------------------------------------------- date
class DateScreen : public EditorScreen {
public:
    explicit DateScreen(App &app) : EditorScreen("날짜/시간 설정"), field_(-1) { ok_ = app.camera()->readClock(&v_); }

    void onAction(Action a, int value, App &app) {
        if (!value) return;
        if (!ok_) { if (backKey(a) || a == ACT_CONFIRM || a == ACT_NAV_LEFT) app.popScreen(); return; }
        note_ = 0;
        if (field_ >= 0) { edit(a, app); return; }
        if (backKey(a) || a == ACT_NAV_LEFT) { app.popScreen(); return; }
        if (a == ACT_NAV_UP || stepOf(a) < 0) sel_ = (sel_ + 2) % 3;
        else if (a == ACT_NAV_DOWN || stepOf(a) > 0) sel_ = (sel_ + 1) % 3;
        else if (a == ACT_CONFIRM || a == ACT_NAV_RIGHT) {
            ok_ = app.camera()->readClock(&v_);                // the clock runs on while the menu is up
            if (!ok_) return;
            if (sel_ == 1) { edit_ = v_; edit_.second = 0; field_ = 0; return; }
            ClockValue want = v_;
            if (sel_ == 0) { want.dst = !v_.dst; shiftMinutes(want, want.dst ? v_.dstMinutes : -v_.dstMinutes); }
            else want.format = (v_.format + 1) & 3;
            store(want, app);
        }
    }

    void draw(Canvas &c, App &app) {
        const Gfx &g = app.gfx();
        head(c, g, field_ >= 0 ? "▲▼ 값  ◀▶ 항목  ● 확정  MENU 취소" : "▲▼ 선택  ● 변경  MENU 뒤로");
        if (!ok_) { text(c, g, GF_UI_26, 48, 200, "시계를 읽지 못했습니다", kAccent); return; }
        if (field_ >= 0) { drawFields(c, g); return; }
        char b[48], d[24];
        row(c, g, 90, sel_ == 0, "서머타임", v_.dst ? "켬" : "끔");
        dateText(v_, d, sizeof d);
        snprintf(b, sizeof b, "%s  %02d:%02d", d, v_.hour, v_.minute);
        row(c, g, 148, sel_ == 1, "날짜/시간", b);
        static const char *const format[] = { "년-월-일", "월(영문)-일-년", "월/일/년", "일/월/년" };
        row(c, g, 206, sel_ == 2, "날짜 형식", format[v_.format & 3]);
    }

private:
    int *part(int i) {
        int *const parts[] = { &edit_.year, &edit_.month, &edit_.day, &edit_.hour, &edit_.minute };
        return parts[i];
    }
    void edit(Action a, App &app) {
        int d = stepOf(a);
        if (backKey(a)) { field_ = -1; return; }
        if (a == ACT_CONFIRM) { field_ = -1; store(edit_, app); return; }
        if (a == ACT_NAV_LEFT) field_ = (field_ + 4) % 5;
        else if (a == ACT_NAV_RIGHT) field_ = (field_ + 1) % 5;
        else if (a == ACT_NAV_UP) d = 1;
        else if (a == ACT_NAV_DOWN) d = -1;
        if (!d) return;
        const int lo[] = { edit_.minYear, 1, 1, 0, 0 }, hi[] = { 2037, 12, daysIn(edit_.year, edit_.month), 23, 59 };
        int &p = *part(field_);
        p += d;
        if (p > hi[field_]) p = lo[field_];
        if (p < lo[field_]) p = hi[field_];
        const int last = daysIn(edit_.year, edit_.month);
        if (edit_.day > last) edit_.day = last;
    }
    void store(const ClockValue &want, App &app) {
        const bool done = app.camera()->writeClock(want);
        ok_ = app.camera()->readClock(&v_);
        note_ = done ? 0 : "카메라가 이 값을 저장하지 않았습니다";
    }
    void drawFields(Canvas &c, const Gfx &g) {
        static const char *const unit[] = { "년", "월", "일", "시", "분" };
        int x = 90;
        for (int i = 0; i < 5; ++i) {
            char b[8];
            snprintf(b, sizeof b, i ? "%02d" : "%04d", *part(i));
            const int w = i ? 96 : 150;
            c.fillRect(LX(x), 190, LX(x + w) - LX(x), 60, field_ == i ? kSel : kCard);
            g.text(c, GF_UI_27, LX(x) + (LX(x + w) - LX(x) - g.textWidth(GF_UI_27, b)) / 2, 230, b, kWhite, false);
            text(c, g, GF_UI_20, x + w / 2 - 10, 280, unit[i], kDim);
            if (field_ == i) { text(c, g, GF_UI_20, x + w / 2 - 10, 180, "▲", kAccent); text(c, g, GF_UI_20, x + w / 2 - 10, 306, "▼", kAccent); }
            x += w + 20;
        }
    }

    ClockValue v_, edit_;
    int field_;
    bool ok_;
};

// ---------------------------------------------------------------------------------------------- area
class AreaScreen : public EditorScreen {
public:
    explicit AreaScreen(App &app) : EditorScreen("지역 설정") {
        ok_ = app.camera()->readClock(&v_);
        dst_ = v_.dst;
        for (int i = 0; ok_ && i < AREAS; ++i) if (kAreas[i].offset == v_.offset) sel_ = i;
    }
    void onAction(Action a, int value, App &app) {
        if (!value) return;
        note_ = 0;
        if (backKey(a) || !ok_) { if (backKey(a) || a == ACT_CONFIRM || a == ACT_NAV_LEFT) app.popScreen(); return; }
        const int d = a == ACT_NAV_DOWN ? 1 : a == ACT_NAV_UP ? -1 : stepOf(a);
        if (d) sel_ = (sel_ + d + AREAS) % AREAS;
        else if (a == ACT_NAV_LEFT || a == ACT_NAV_RIGHT) dst_ = !dst_;
        else if (a == ACT_CONFIRM) {
            if (!app.camera()->readClock(&v_)) return;
            if (app.camera()->writeClock(target())) app.popScreen();
            else note_ = "카메라가 이 값을 저장하지 않았습니다";
        }
    }
    void draw(Canvas &c, App &app) {
        const Gfx &g = app.gfx();
        head(c, g, "▲▼ 지역  ◀▶ 서머타임  ● 확정  MENU 취소");
        if (!ok_) { text(c, g, GF_UI_26, 48, 200, "시계를 읽지 못했습니다", kAccent); return; }
        enum { SHOWN = 5 };
        int first = sel_ - SHOWN / 2;
        if (first > AREAS - SHOWN) first = AREAS - SHOWN;
        if (first < 0) first = 0;
        for (int i = 0; i < SHOWN; ++i) {
            char b[16];
            const int o = kAreas[first + i].offset, m = o < 0 ? -o : o;
            snprintf(b, sizeof b, "GMT %c%d:%02d", o < 0 ? '-' : '+', m / 60, m % 60);
            row(c, g, 66 + i * 54, first + i == sel_, kAreas[first + i].name, b);
        }
        char b[64], d[24];
        const ClockValue t = target();
        dateText(t, d, sizeof d);
        snprintf(b, sizeof b, "%s  %02d:%02d", d, t.hour, t.minute);
        text(c, g, GF_UI_26, 48, 376, b, kWhite);
        text(c, g, GF_UI_24, 480, 376, dst_ ? "서머타임 켬" : "서머타임 끔", dst_ ? kAccent : kDim);
    }

private:
    ClockValue target() const {
        ClockValue t = v_;
        t.offset = kAreas[sel_].offset;
        t.dst = dst_;
        shiftMinutes(t, t.offset - v_.offset + ((dst_ ? 1 : 0) - (v_.dst ? 1 : 0)) * v_.dstMinutes);
        return t;
    }
    ClockValue v_;
    bool ok_, dst_;
};

// ---------------------------------------------------------------------------------------------- DISP
class DispButtonScreen : public EditorScreen {
public:
    explicit DispButtonScreen(App &app) : EditorScreen("DISP 버튼"), mask_(app.model().state().monitorDisplayMask) {}
    void onAction(Action a, int value, App &app) {
        if (!value) return;
        note_ = 0;
        if (backKey(a) || a == ACT_NAV_LEFT) { app.popScreen(); return; }
        const int d = a == ACT_NAV_DOWN ? 1 : a == ACT_NAV_UP ? -1 : stepOf(a);
        if (d) sel_ = (sel_ + d + DISP_COUNT + 1) % (DISP_COUNT + 1);
        else if (a == ACT_NAV_RIGHT || (a == ACT_CONFIRM && sel_ < DISP_COUNT)) { if (sel_ < DISP_COUNT) mask_ ^= 1u << sel_; }
        else if (a == ACT_CONFIRM) {
            if (!mask_) { note_ = "하나 이상 선택하세요"; return; }
            if (!app.camera()->setDisplayMask(mask_)) { note_ = "카메라가 이 값을 저장하지 않았습니다"; return; }
            app.model().refresh();
            app.popScreen();
        }
    }
    void draw(Canvas &c, App &app) {
        const Gfx &g = app.gfx();
        head(c, g, "▲▼ 선택  ● 표시 전환  MENU 취소");
        static const char *const name[DISP_COUNT] = { "그래픽 표시", "모든 정보 표시", "정보 표시 안 함", "히스토그램" };
        for (int i = 0; i < DISP_COUNT; ++i) row(c, g, 72 + i * 56, sel_ == i, name[i], mask_ >> i & 1 ? "표시" : "숨김");
        row(c, g, 72 + DISP_COUNT * 56 + 12, sel_ == DISP_COUNT, "확정", 0);
    }

private:
    unsigned mask_;
};

// ---------------------------------------------------------------------------------------------- reset
class ResetScreen : public EditorScreen {
public:
    ResetScreen() : EditorScreen("설정 리셋") {}
    void onAction(Action a, int value, App &app) {
        if (!value) return;
        note_ = 0;
        if (backKey(a) || a == ACT_NAV_LEFT) { app.popScreen(); return; }
        if (a == ACT_NAV_UP || a == ACT_NAV_DOWN || stepOf(a)) { sel_ ^= 1; return; }
        if (a != ACT_CONFIRM && a != ACT_NAV_RIGHT) return;
        if (Screen *s = createOperationScreen(app, sel_ ? OP_RESET_ALL : OP_RESET_CAMERA)) app.pushScreen(s);
        else note_ = "지금은 실행할 수 없습니다";
    }
    void draw(Canvas &c, App &app) {
        const Gfx &g = app.gfx();
        head(c, g, "▲▼ 선택  ● 다음  MENU 뒤로");
        row(c, g, 90, sel_ == 0, "카메라 설정 리셋", 0);
        row(c, g, 148, sel_ == 1, "초기화", 0);
    }
};

// ---------------------------------------------------------------------------------------------- tips
// The camera's own files hold the tips; nothing of them is copied into this source. viewUnified6.so
// has the tree (10-word nodes: child array, child count, id, three text ids, ...) and a rule table
// (node, condition, 1 show / 2 hide). The stock list sets conditions 5 (this model) and 6 (the list).
struct FileMap {
    const unsigned char *p; size_t n;
    FileMap() : p(0), n(0) {}
    ~FileMap() { if (p) munmap((void *)p, n); }
    bool open(const char *root, const char *path) {
        char b[256];
        snprintf(b, sizeof b, "%s%s", root, path);
        const int fd = ::open(b, O_RDONLY);
        if (fd < 0) return false;
        struct stat st;
        if (fstat(fd, &st) == 0 && st.st_size > 0) {
            void *m = mmap(0, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
            if (m != MAP_FAILED) { p = (const unsigned char *)m; n = st.st_size; }
        }
        ::close(fd);
        return p != 0;
    }
    unsigned word(size_t o) const { return o + 4 <= n ? p[o] | p[o + 1] << 8 | p[o + 2] << 16 | (unsigned)p[o + 3] << 24 : 0; }
private:
    FileMap(const FileMap &); void operator=(const FileMap &);
};

// One picture of a stock image file (docs/RE/misc/0004): a 20-byte record gives the size and the place of
// an LZ77 stream (the format /dev/ldec unpacks) of RGBA4444 texels in 8x8 Morton tiles.
class StockPicture {
public:
    StockPicture() : w(0), h(0), id_(0), px_(0) {}
    ~StockPicture() { free(px_); }
    int w, h;
    void load(const FileMap *file, int files, unsigned id) {
        if (id == id_) return;
        id_ = id; w = h = 0;
        for (int f = 0; f < files; ++f)
            for (size_t o = 0; o + 24 <= file[f].n && o < 0x40000; o += 4) {
                if (file[f].word(o) != id || file[f].word(o + 4) != 0xE0000000u) continue;
                const unsigned size = file[f].word(o + 8), pw = size & 0xFFFF, ph = size >> 16;
                const size_t at = o + 4 + file[f].word(o + 16);
                if (!pw || !ph || pw > 640 || ph > 480 || at >= file[f].n) continue;
                stride_ = (pw + 7) & ~7;
                const size_t want = stride_ * ((ph + 7) & ~7) * 2;
                unsigned char *px = (unsigned char *)realloc(px_, want);
                if (!px) return;
                px_ = px;
                if (unpack(file[f].p + at, file[f].n - at, px_, want)) { w = pw; h = ph; }
                return;
            }
    }
    void draw(Canvas &c, int x, int y) const {
        for (int j = 0; j < h; ++j)
            for (int i = 0; i < w; ++i) {
                const int a = i & 7, b = j & 7;
                const int n = (a & 1) | (b & 1) << 1 | (a & 2) << 1 | (b & 2) << 2 | (a & 4) << 2 | (b & 4) << 3;
                const unsigned char *t = px_ + (((j & ~7) * stride_ + (i & ~7) * 8) + n) * 2;
                if (t[0] & 15) c.setPixel(x + i, y + j, rgba((t[1] >> 4) * 17, (t[1] & 15) * 17, (t[0] >> 4) * 17, (t[0] & 15) * 17));
            }
    }
private:
    static bool unpack(const unsigned char *in, size_t n, unsigned char *out, size_t want) {
        static const unsigned char len[16] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 32, 64 };
        size_t i = 0, o = 0;
        while (o < want) {
            if (i + 4 > n) return false;
            if (in[i] == 0x0F) {                              // stored
                const size_t l = in[i + 2] | in[i + 3] << 8;
                i += 4;
                if (l > n - i || l > want - o) return false;
                memcpy(out + o, in + i, l);
                i += l; o += l;
                continue;
            }
            if (in[i++] != 0xF0) return false;
            for (bool end = false; !end && o < want;) {
                if (i + 17 > n) return false;
                const unsigned flags = in[i++];
                for (int b = 0; b < 8 && o < want; ++b) {
                    if (!(flags >> b & 1)) { out[o++] = in[i++]; continue; }
                    const size_t back = (in[i] & 15) << 8 | in[i + 1];
                    size_t l = len[in[i] >> 4];
                    i += 2;
                    if (!back) { end = true; break; }
                    if (back > o) return false;
                    for (; l && o < want; --l, ++o) out[o] = out[o - back];
                }
            }
        }
        return true;
    }
    StockPicture(const StockPicture &); void operator=(const StockPicture &);
    unsigned id_; int stride_;
    unsigned char *px_;
};

class TipsScreen : public EditorScreen {
public:
    explicit TipsScreen(const char *root) : EditorScreen("촬영 팁 목록"), cats_(0), tips_(0), level_(0), cat_(0) { load(root); }
    void onAction(Action a, int value, App &app) {
        if (!value) return;
        if (backKey(a) || a == ACT_NAV_LEFT) {
            if (!level_) { app.popScreen(); return; }
            if (--level_ == 0) sel_ = cat_;
            return;
        }
        const int d = a == ACT_NAV_DOWN ? 1 : a == ACT_NAV_UP ? -1 : stepOf(a);
        const int n = level_ ? catTips_[cat_] : cats_;
        if (!n) return;
        if (d) sel_ = (sel_ + d + n) % n;
        else if ((a == ACT_CONFIRM || a == ACT_NAV_RIGHT) && level_ < 2) {
            if (level_++ == 0) { cat_ = sel_; sel_ = 0; }
        }
    }
    void draw(Canvas &c, App &app) {
        const Gfx &g = app.gfx();
        head(c, g, level_ == 2 ? "▲▼ 이전/다음 팁  MENU 목록" : "▲▼ 선택  ● 보기  MENU 뒤로");
        if (!cats_) { text(c, g, GF_UI_26, 48, 200, "촬영 팁을 읽지 못했습니다", kAccent); return; }
        char b[TEXT];
        if (level_ == 2) { drawTip(c, g, tip_[first(cat_) + sel_]); return; }
        const int n = level_ ? catTips_[cat_] : cats_;
        int top = sel_ - SHOWN / 2;
        if (top > n - SHOWN) top = n - SHOWN;
        if (top < 0) top = 0;
        for (int i = 0; i < SHOWN && top + i < n; ++i) {
            char v[TEXT];
            if (!level_) {
                snprintf(v, sizeof v, "%d", catTips_[top + i]);
                get(catText_[top + i], b);
            } else {
                get(tip_[first(cat_) + top + i].t[0], b);
                get(tip_[first(cat_) + top + i].t[1], v);
            }
            row(c, g, 66 + i * 54, top + i == sel_, b, v);
        }
    }

private:
    enum { SHOWN = 7, CATS = 8, TIPS = 224, TEXT = 1024, ROOT = 0x5D364, RULES = 0x3EE10, RULE_COUNT = 3481, NODES = 1024 };
    struct Tip { unsigned t[5], picture; };                   // title, level, body, two "how to" texts

    int first(int cat) const { int n = 0; for (int i = 0; i < cat; ++i) n += catTips_[i]; return n; }
    static size_t at(unsigned a) { return a >= 0x56D70 ? a - 0x56D70 + 0x4ED70 : a; }   // the two load segments
    void load(const char *root) {
        FileMap lib;
        if (!lib.open(root, "/usr/lib/viewUnified6.so") || !str_[0].open(root, "/usr/share/app/string_korean.uxc") ||
            !str_[1].open(root, "/usr/share/app/string_korean_guide.uxc")) return;
        pic_[0].open(root, "/usr/share/app/image_Rich_Help_Guide_169.uxc");
        pic_[1].open(root, "/usr/share/app/image_cmn_169.uxc");
        unsigned char rule[NODES];
        memset(rule, 0, sizeof rule);
        for (int i = 0; i < RULE_COUNT; ++i) {
            const unsigned id = lib.word(RULES + i * 12), cond = lib.word(RULES + i * 12 + 4);
            if (id < NODES && (cond == 5 || cond == 6)) rule[id] |= lib.word(RULES + i * 12 + 8) & 3;
        }
        const size_t r = at(ROOT);
        const unsigned nc = lib.word(r + 4);
        if (nc > CATS) return;                                // another firmware
        for (unsigned i = 0; i < nc; ++i) {
            const size_t c = at(lib.word(r)) + i * 40;
            const unsigned nt = lib.word(c + 4);
            if (!shown(rule, lib.word(c + 8)) || nt > TIPS) continue;
            catText_[cats_] = lib.word(c + 12);
            catTips_[cats_] = 0;
            for (unsigned k = 0; k < nt && tips_ < TIPS; ++k) {
                const size_t t = at(lib.word(c)) + k * 40;
                const unsigned np = lib.word(t + 4);          // one page for each kind of body; one is shown
                size_t p = at(lib.word(t));
                unsigned j = 0;
                while (j < np && j < 8 && !shown(rule, lib.word(p + 8))) { ++j; p += 40; }
                if (!shown(rule, lib.word(t + 8)) || j >= np || j >= 8) continue;
                Tip &o = tip_[tips_++];
                o.t[0] = lib.word(t + 12); o.t[1] = lib.word(t + 16);
                for (int f = 0; f < 3; ++f) o.t[2 + f] = lib.word(p + 12 + f * 4);
                o.picture = (lib.word(p + 24) & 0xFFFFFF) | 0x1A000000;
                ++catTips_[cats_];
            }
            if (catTips_[cats_]) ++cats_;
        }
        for (int f = 0; f < 2; ++f)                           // text ids -> places in the string files
            for (size_t i = 0; i + 4 < str_[f].n;) {
                const unsigned id = str_[f].word(i);
                if (id >> 24 != 0x1E) { i += 4; continue; }
                const unsigned want = (id & 0xFFFFFF) | 0x02000000, place = 0x40000000u | f << 28 | (i + 4);
                for (int k = 0; k < cats_; ++k) if (catText_[k] == want) catText_[k] = place;
                for (int k = 0; k < tips_; ++k) for (int j = 0; j < 5; ++j) if (tip_[k].t[j] == want) tip_[k].t[j] = place;
                i += 4;
                while (i < str_[f].n && str_[f].p[i]) ++i;
                i = (i + 4) & ~(size_t)3;
            }
    }
    static bool shown(const unsigned char *rule, unsigned id) { return id < NODES && rule[id] == 1; }

    // The stock font draws buttons and menu tabs as private characters; write their names.
    static const char *symbol(const unsigned char *p) {
        static const struct { unsigned cp; const char *name; } k[] = {
            { 0xE4E0, "카메라 설정" }, { 0xE381, "카메라 설정" }, { 0xE480, "사용자 설정" }, { 0xE481, "Photo Creativity" },
            { 0xE47F, "사진 효과" }, { 0xEB1A, "선명" }, { 0xEB1B, "흐림" } };
        const unsigned cp = (p[0] & 15) << 12 | (p[1] & 63) << 6 | (p[2] & 63);
        for (unsigned i = 0; i < sizeof k / sizeof k[0]; ++i) if (k[i].cp == cp) return k[i].name;
        return cp >= 0xE000 && cp < 0xF900 ? "" : cp == 0x2013 ? "-" : 0;
    }
    bool get(unsigned place, char *out) const {
        size_t o = 0;
        if (place >> 30 == 1) {
            const FileMap &f = str_[place >> 28 & 1];
            for (size_t i = place & 0xFFFFFFF; i < f.n && f.p[i] && o + 24 < TEXT; ++i) {
                const char *s = (f.p[i] & 0xF0) == 0xE0 && i + 2 < f.n ? symbol(f.p + i) : 0;
                if (!s) { out[o++] = f.p[i]; continue; }
                i += 2;
                if (!*s && o && out[o - 1] == ' ' && i + 4 < f.n && f.p[i + 1] == ' ') {
                    ++i;
                    if (!memcmp(f.p + i + 1, "을", 3)) --o;    // "버튼 <그림> 을" reads "버튼을"
                }
                while (*s) out[o++] = *s++;
            }
        }
        out[o] = 0;
        return o != 0;
    }
    // Draws s in a column of `room` pixels, breaking at spaces; returns the next baseline.
    static int wrap(Canvas &c, const Gfx &g, int font, int room, int y, int step, char *s, Color col) {
        while (*s) {
            char *end = 0, *p = s, keep;
            for (;; ++p) {
                if (*p && *p != ' ' && *p != '\n') continue;
                keep = *p; *p = 0;
                const bool fits = g.textWidth(font, s) <= room;
                *p = keep;
                if (!fits && end) break;
                end = p;
                if (!fits || !keep || keep == '\n') break;
            }
            keep = *end; *end = 0;
            text(c, g, font, 48, y, s, col);
            y += step;
            s = keep ? end + 1 : end;
        }
        return y;
    }
    void drawTip(Canvas &c, const Gfx &g, const Tip &t) {
        char b[TEXT];
        get(t.t[0], b); text(c, g, GF_UI_26, 48, 92, b, kAccent);
        get(t.t[1], b); g.text(c, GF_UI_20, LX(805) - g.textWidth(GF_UI_20, b), 92, b, kDim, false);
        get(t.t[2], b);
        for (char *p = b; *p; ++p) if (*p == '\n') *p = ' ';  // stock breaks lines for its narrow column
        picture_.load(pic_, 2, t.picture);
        const int right = LX(805), room = right - LX(48) - (picture_.w ? picture_.w + 14 : 0);
        picture_.draw(c, right - picture_.w, 108);
        const bool narrow = picture_.w > 0;
        int y = wrap(c, g, narrow ? GF_UI_20 : GF_UI_24, room, 128, narrow ? 26 : 32, b, kWhite) + 6;
        for (int j = 3; j < 5; ++j) if (get(t.t[j], b)) y = wrap(c, g, GF_UI_19, room, y, 24, b, kDim);
    }

    FileMap str_[2], pic_[2];
    StockPicture picture_;
    int cats_, tips_, level_, cat_;
    unsigned catText_[CATS]; int catTips_[CATS];
    Tip tip_[TIPS];
};

// ---------------------------------------------------------------------------------------------- AF Micro Adj.
class AfAdjustScreen : public EditorScreen {
public:
    explicit AfAdjustScreen(App &app) : EditorScreen("AF 미세 조정"), camera_(app.camera()), page_(ROWS), edit_(0), yes_(0) {
        camera_->afAdjustAim(true);
        ok_ = camera_->readAfAdjust(&v_);
    }
    ~AfAdjustScreen() { camera_->afAdjustAim(false); }       // also when a half press closes every screen

    void onAction(Action a, int value, App &app) {
        if (!value) return;
        note_ = 0;
        const int d = a == ACT_NAV_DOWN ? 1 : a == ACT_NAV_UP ? -1 : stepOf(a);
        if (!ok_) { if (backKey(a) || a == ACT_CONFIRM || a == ACT_NAV_LEFT) app.popScreen(); return; }
        if (page_ == AMOUNT) {
            const int up = a == ACT_NAV_RIGHT ? 1 : a == ACT_NAV_LEFT ? -1 : a == ACT_NAV_UP || a == ACT_NAV_DOWN ? -d : d;
            if (backKey(a)) page_ = ROWS;
            else if (a == ACT_CONFIRM) { page_ = ROWS; done(camera_->setAfAdjust(true, edit_)); }
            else if (up && edit_ + up >= -20 && edit_ + up <= 20) edit_ += up;
        } else if (page_ == CLEAR) {
            if (d) yes_ ^= 1;
            else if (backKey(a) || a == ACT_NAV_LEFT) page_ = ROWS;
            else if (a == ACT_CONFIRM) {
                page_ = ROWS;
                if (yes_) { const bool sent = camera_->clearAfAdjust(); done(sent); if (sent) note_ = "저장한 값을 모두 지웠습니다"; }
            }
        } else if (backKey(a) || a == ACT_NAV_LEFT) app.popScreen();
        else if (d) sel_ = (sel_ + d + 3) % 3;
        else if (a == ACT_CONFIRM || a == ACT_NAV_RIGHT) {
            if (sel_ == 0) done(camera_->setAfAdjust(!v_.on, v_.amount));
            else if (sel_ == 2) { page_ = CLEAR; yes_ = 0; }
            else if (!v_.supported) note_ = "이 렌즈에서는 조정할 수 없습니다";
            else if (!v_.on) note_ = "먼저 설정을 켜세요";
            else if (!v_.settable) note_ = "렌즈 30개의 값이 저장되어 있습니다. 먼저 지우세요";
            else { page_ = AMOUNT; edit_ = v_.amount; }
        }
    }

    void draw(Canvas &c, App &app) {
        const Gfx &g = app.gfx();
        char b[64];
        head(c, g, page_ == AMOUNT ? "▲▼ 값  ● 확정  MENU 취소" : page_ == CLEAR ? "▲▼ 선택  ● 확정  MENU 취소" : "▲▼ 선택  ● 변경  MENU 뒤로");
        if (!ok_) { text(c, g, GF_UI_26, 48, 200, "설정을 읽지 못했습니다", kAccent); return; }
        if (page_ == CLEAR) {
            snprintf(b, sizeof b, "저장한 렌즈: %d개", v_.lenses);
            text(c, g, GF_UI_26, 48, 130, "모든 렌즈의 조정값을 지울까요?", kWhite);
            text(c, g, GF_UI_20, 48, 166, b, kDim);
            row(c, g, 220, yes_ == 0, "취소", 0);
            row(c, g, 278, yes_ == 1, "지우기", 0);
            return;
        }
        if (page_ == AMOUNT) {
            const int x = LX(100), w = LX(753) - x;
            amount(b, sizeof b, edit_);
            g.text(c, GF_UI_27, (PANEL_W - g.textWidth(GF_UI_27, b)) / 2, 190, b, kAccent, false);
            c.fillRect(x, 260, w, 2, kDim);
            for (int i = -20; i <= 20; i += 5) c.fillRect(x + (i + 20) * w / 40 - 1, i % 10 ? 254 : 248, 2, i % 10 ? 14 : 26, kDim);
            c.fillRect(x + (edit_ + 20) * w / 40 - 4, 240, 8, 42, kSel);
            text(c, g, GF_UI_20, 84, 306, "-20", kDim);
            text(c, g, GF_UI_20, 730, 306, "+20", kDim);
            text(c, g, GF_UI_20, 48, 370, "지금 끼운 렌즈에만 적용됩니다", kDim);
            return;
        }
        row(c, g, 90, sel_ == 0, "AF 조정 설정", v_.on ? "켬" : "끔");
        amount(b, sizeof b, v_.amount);
        row(c, g, 148, sel_ == 1, "크기", v_.on && v_.supported && v_.settable ? b : "--");
        row(c, g, 206, sel_ == 2, "모두 지우기", 0);
    }

private:
    static void amount(char *b, int n, int v) { snprintf(b, n, v ? "%+d" : "±0", v); }
    void done(bool stored) {
        ok_ = camera_->readAfAdjust(&v_);
        if (!stored) note_ = "카메라가 이 값을 저장하지 않았습니다";
    }
    enum Page { ROWS, AMOUNT, CLEAR };
    CameraControl *camera_;
    Page page_;
    AfAdjust v_;
    int edit_, yes_;
    bool ok_;
};

// ---------------------------------------------------------------------------------------------- Lock-on
class LockOnScreen : public Screen {
public:
    explicit LockOnScreen(App &app) : camera_(app.camera()) { camera_->lockOnAim(true); }
    ~LockOnScreen() { camera_->lockOnAim(false); }           // also when a half press closes every screen
    const char *title() const { return "LOCK-ON"; }
    void onAction(Action a, int value, App &app) {
        if (a == ACT_SHUTTER_HALF) {
            if (value) app.injectAction(ACT_RETURN_TO_SHOOTING, 1);
            return;                                          // this screen may be gone now
        }
        if (!value || !app.pickerActionAllowed()) return;
        if (a == ACT_MENU || a == ACT_BACK) app.popScreen();
        else if (a == ACT_CONFIRM && camera_->lockOnTarget()) app.injectAction(ACT_RETURN_TO_SHOOTING, 1);
    }
    void draw(Canvas &c, App &app) {
        const Gfx &g = app.gfx();
        c.clear(rgba(0, 0, 0, 0));
        const int w = LX(120), h = 90, x = (PANEL_W - w) / 2, y = (PANEL_H - h) / 2, t = 3;
        c.fillRect(x, y, w, t, kWhite); c.fillRect(x, y + h - t, w, t, kWhite);
        c.fillRect(x, y, t, h, kWhite); c.fillRect(x + w - t, y, t, h, kWhite);
        c.fillRect(0, 400, PANEL_W, PANEL_H - 400, rgba(0, 0, 0, 190));
        g.text(c, GF_UI_24, LX(24), 432, "추적할 피사체를 테두리에 맞추고 ●를 누르세요", kWhite, false);
        g.text(c, GF_UI_20, LX(24), 466, "● 추적 시작  MENU 뒤로", kDim, false);
    }

private:
    CameraControl *camera_;
};

} // namespace

Screen *createLockOnScreen(App &app) { return app.camera() ? new LockOnScreen(app) : 0; }

Screen *createEditorScreen(App &app, int group) {
    if (!app.camera()) return 0;
    if (group == 143) return new DateScreen(app);
    if (group == 144) return new AreaScreen(app);
    if (group == 52) return new DispButtonScreen(app);
    if (group == 155) return new ResetScreen();
    if (group == 156) {
        const char *root = getenv("A5K_STOCK_ROOT");          // host tests only
        return new TipsScreen(root ? root : "");
    }
    if (group == 78) return new AfAdjustScreen(app);
    if (group == 76) return createFaceScreen(app);
    return 0;
}

Screen *createActionScreen(App &app, int group) {
    Screen *screen = createEditorScreen(app, group);
    if (!screen) screen = createWirelessScreen(app, group);
    if (!screen) screen = createLinkScreen(app, group);
    if (!screen) screen = createAppsScreen(app, group);
    return screen ? screen : createOperationScreen(app, group);
}

} // namespace uicore
