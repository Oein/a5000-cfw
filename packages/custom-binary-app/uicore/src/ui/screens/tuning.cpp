// Settings whose options carry values of their own: Monitor Brightness, White Balance, Creative Style and
// Picture Effect (docs/RE/settings/0007). The left column picks the option, the right column its values;
// a change shows on the live view at once and MENU puts the entry state back, like the stock pickers.
#include "uicore/screen.h"
#include "uicore/app.h"
#include "uicore/apply.h"
#include "uicore/camera_model.h"
#include "uicore/canvas.h"
#include "uicore/gfx.h"
#include "uicore/left_rail.h"
#include "uicore/menu_gen.h"
#include <stdio.h>
#include <string.h>

namespace uicore {
namespace {

enum { G_WB = 23, G_STYLE = 25, G_EFFECT = 26, G_BRIGHTNESS = 120 };
enum { AXES = CameraControl::TUNE_AXES, MAX_ROWS = 48, MAX_TRIED = 16, WB_CUSTOM = 13 };

struct Axis { const char *label, *plain; int lo, hi, step; char minus, plus; };

const Axis *axisOf(int group, int axis) {
    static const Axis wb[] = { { "블루 ◀▶ 앰버", "Blue / Amber", -7, 7, 1, 'B', 'A' },
                               { "마젠타 ◀▶ 그린", "Magenta / Green", -7, 7, 1, 'M', 'G' },
                               { "색 온도", "Temperature", 2500, 9900, 100, 0, 0 } };
    static const Axis style[] = { { "대비", "Contrast", -3, 3, 1, '-', '+' }, { "채도", "Saturation", -3, 3, 1, '-', '+' },
                                  { "선명도", "Sharpness", -3, 3, 1, '-', '+' } };
    static const Axis level = { "밝기", "Level", -2, 2, 1, '-', '+' };
    return group == G_WB ? &wb[axis] : group == G_STYLE ? &style[axis] : &level;
}

const char *effectVariant(int raw) {
    switch (raw) {
        case 2: return "표준"; case 3: return "차갑게"; case 4: return "따뜻하게"; case 5: return "녹색"; case 6: return "마젠타";
        case 9: return "흑백"; case 10: return "컬러";
        case 14: return "빨강"; case 15: return "녹색"; case 16: return "파랑"; case 17: return "노랑";
        case 20: case 24: case 38: return "낮음"; case 21: case 25: case 39: return "중간"; case 22: case 26: case 40: return "높음";
        case 29: return "자동"; case 30: return "위"; case 31: return "가운데 (가로)"; case 32: return "아래";
        case 33: return "오른쪽"; case 34: return "가운데 (세로)"; case 35: return "왼쪽";
    }
    return "";
}

class TuningScreen : public Screen {
public:
    TuningScreen(App &app, int item) : item_(item), entry_(-1), column_(0), axis_(0), touched_(false), measured_(false), status_(0), triedCount_(0) {
        read(app);
    }
    void read(App &app) {
        CameraModel &m = app.model();
        const MenuItem &row = kMenuItems[item_];
        count_ = row.nOpts < MAX_ROWS ? row.nOpts : (int)MAX_ROWS;
        for (int i = 0; i < count_; ++i) avail_[i] = (signed char)m.itemAvail(item_, i);
        const int whole = m.itemAvail(item_, -1);
        greyed_ = whole == AV_GREYED || whole == AV_HIDDEN;
        entry_ = m.readOption(item_);
        option_ = entry_ >= 0 ? entry_ : 0;
        load(app);
        memcpy(entryValues_, values_, sizeof entryValues_);
        if (greyed_) status_ = "이 상태에서는 바꿀 수 없습니다";
    }
    const char *title() const { return "TUNING"; }
    void update(App &app) {
        if (!measured_) return;
        measured_ = false;                                   // back from the measurement: show what the camera holds now
        triedCount_ = 0;
        app.model().refresh();
        read(app);
    }
    Context context() const { return CTX_MENU; }

    void onAction(Action a, int value, App &app) {
        if (a == ACT_SHUTTER_HALF) {
            if (value) { restore(app); app.popScreen(); }
            app.model().halfShutter(value != 0);
            return;
        }
        if (value == 0) return;
        const bool leave = a == ACT_MENU || a == ACT_BACK || a == ACT_FN || a == ACT_RETURN_TO_SHOOTING;
        if ((leave || a == ACT_CONFIRM) && !app.pickerActionAllowed()) return;
        if (leave) {
            restore(app);
            app.popScreen();
            return;
        }
        if (greyed_) return;
        status_ = 0;
        if (a == ACT_CONFIRM) { commit(app); return; }
        if (column_ == 1 && !isEffect()) {
            int step = 0;
            if (a == ACT_NAV_RIGHT || a == ACT_DIAL_MAIN_CW || a == ACT_DIAL_SUB_CW) step = 1;
            if (a == ACT_NAV_LEFT || a == ACT_DIAL_MAIN_CCW || a == ACT_DIAL_SUB_CCW) step = -1;
            if (step) { change(step, app); return; }
            // Up from the first value goes back to the options.
            if (a == ACT_NAV_UP && axis_ == 0) { column_ = 0; return; }
        }
        Rail rail(*this, true);
        const LeftRailResult r = handleLeftRail(a, rail.rail);
        if (r != LEFT_RAIL_MOVED) return;
        if (rail.rail.activeColumn != column_) {
            column_ = rail.rail.activeColumn;
            axis_ = firstAxis();
            if (column_ == 1) preview(app);
        } else if (column_ == 0) {
            option_ = rail.rail.columns[0].selected;
            load(app);
            if (isEffect() && axes_ && !off(values_[0])) option_ = values_[0];
            axis_ = firstAxis();
        } else if (isEffect()) {
            option_ = rail.rail.columns[1].selected;
            preview(app);
        } else axis_ = rail.rail.columns[1].selected;
    }

    void draw(Canvas &c, App &app) {
        c.clear(rgba(0, 0, 0, 0));                      // live view shows through
        if (app.stockScreenOpen()) return;
        Rail rail(*this, app.gfx().hasFonts());
        drawLeftRail(c, app.gfx(), rail.rail);
    }

private:
    int group() const { return kMenuItems[item_].group; }
    int raw(int option) const { return kMenuItems[item_].opts[option].eng; }
    bool isEffect() const { return group() == G_EFFECT; }
    bool customWb() const { return group() == G_WB && raw(option_) == WB_CUSTOM; }
    bool hidden(int option) const { return avail_[option] == AV_HIDDEN; }
    bool off(int option) const { return hidden(option) || avail_[option] == AV_GREYED; }
    // Effect variants share their label; the first one stands for the family.
    int family(int option) const {
        if (option < 0) return -1;
        while (isEffect() && option > 0 && !strcmp(kMenuItems[item_].opts[option].label, kMenuItems[item_].opts[option - 1].label)) --option;
        return option;
    }
    int familySize(int option) const {
        const int first = family(option);
        int last = first;
        while (last + 1 < count_ && family(last + 1) == first) ++last;
        return last - first + 1;
    }
    int valueRows() const {
        if (isEffect()) return familySize(option_) > 1 ? count_ : 0;
        return axes_ + (customWb() ? 1 : 0);
    }
    // Saturation has no meaning for the monochrome styles (shooting/0002 s2.1).
    bool axisOff(int axis) const { return group() == G_STYLE && axis == 1 && (raw(option_) == 11 || raw(option_) == 13); }
    int firstAxis() const { return group() == G_WB && raw(option_) == 11 ? 2 : 0; }

    void load(App &app) {
        memset(values_, 0, sizeof values_);
        axes_ = app.camera() ? app.camera()->readTune(item_, option_, values_) : 0;
        memcpy(stored_, values_, sizeof stored_);
    }
    void preview(App &app) {
        if (!app.camera() || off(option_)) return;
        touched_ = true;
        remember();
        if (app.camera()->applyTune(item_, option_, values_, false) != APPLY_OK) status_ = "카메라가 이 값을 받지 않았습니다";
    }
    void remember() {
        if (axes_ <= 0 || family(option_) == family(entry_)) return;
        const int option = isEffect() ? stored_[0] : option_;     // an effect goes back to its last variant
        for (int i = 0; i < triedCount_; ++i) if (family(tried_[i].option) == family(option)) return;
        if (triedCount_ == MAX_TRIED) return;
        tried_[triedCount_].option = option;
        memcpy(tried_[triedCount_++].values, stored_, sizeof stored_);
    }
    void change(int step, App &app) {
        if (axis_ >= axes_ || axisOff(axis_)) return;
        const Axis &x = *axisOf(group(), axis_);
        const int next = values_[axis_] + step * x.step;
        if (next < x.lo || next > x.hi) return;
        values_[axis_] = next;
        preview(app);
    }
    void restore(App &app) {
        if (!touched_ || entry_ < 0 || !app.camera()) return;
        touched_ = false;
        // The stored values of the option that was tried go back first, then the option in use at entry.
        for (int i = 0; i < triedCount_; ++i) app.camera()->applyTune(item_, tried_[i].option, tried_[i].values, false);
        app.camera()->applyTune(item_, entry_, entryValues_, true);
        app.model().refresh();
    }
    void commit(App &app) {
        if (off(option_) || !app.camera()) { status_ = "선택할 수 없는 항목입니다"; return; }
        if (customWb() && column_ == 1 && axis_ == axes_) {
            restore(app);
            if (Screen *measure = createOperationScreen(app, OP_CUSTOM_WB)) { measured_ = true; app.pushScreen(measure); }
            else status_ = "지금은 측정할 수 없습니다";
            return;
        }
        const int r = app.camera()->applyTune(item_, option_, values_, true);
        if (r == APPLY_OK) {
            touched_ = false;
            app.model().refresh();
            app.popScreen();
        } else status_ = r == APPLY_PENDING ? "설정 결과 확인 실패" : "카메라가 이 값을 받지 않았습니다";
    }

    struct Rail {
        Rail(const TuningScreen &s, bool localized) : screen(s), ko(localized), rail() {
            const MenuItem &item = kMenuItems[s.item_];
            rail.title = ko ? item.label : item.key;
            rail.status = ko ? s.status_ : s.status_ ? "Not applied" : 0;
            rail.footer = !ko ? "OK  MENU Back" : s.column_ == 1 && !s.isEffect() ? "◀▶ 값  ● 확정  MENU 취소" : "▲▼ 선택  ▶ 세부  ● 확정  MENU 취소";
            rail.columns[0].count = s.count_;
            rail.columns[0].selected = s.family(s.option_);
            rail.columns[0].enabled = !s.greyed_;
            rail.columns[1].count = s.valueRows();
            rail.columns[1].selected = s.isEffect() ? s.option_ : s.axis_;
            rail.columns[1].enabled = !s.greyed_ && s.valueRows() > 0 && !s.off(s.option_);
            rail.columnCount = s.valueRows() > 0 ? 2 : 1;
            rail.activeColumn = rail.columnCount == 2 ? s.column_ : 0;
            rail.skipDisabled = true;
            rail.rowAt = rowAt;
            rail.context = this;
        }
        const TuningScreen &screen;
        bool ko;
        LeftRail rail;
        mutable char text[64];
    };

    static LeftRailRow rowAt(const void *context, int column, int row) {
        const Rail &r = *static_cast<const Rail *>(context);
        const TuningScreen &s = r.screen;
        LeftRailRow out = { r.text, -1, true, false, true, false };
        if (column == 0) {
            snprintf(r.text, sizeof r.text, "%s", kMenuItems[s.item_].opts[row].label);
            if (!r.ko) snprintf(r.text, sizeof r.text, "Option %d", row + 1);
            bool usable = false, shown = false;
            for (int i = row; i < row + s.familySize(row) && i < s.count_; ++i) { usable |= !s.off(i); shown |= !s.hidden(i); }
            out.enabled = usable;
            out.visible = shown && s.family(row) == row;
            out.current = s.entry_ >= 0 && s.family(s.entry_) == row;
        } else if (s.isEffect()) {
            snprintf(r.text, sizeof r.text, "%s", effectVariant(s.raw(row)));
            if (!r.ko) snprintf(r.text, sizeof r.text, "Variant %d", row + 1);
            out.enabled = !s.off(row);
            out.visible = !s.hidden(row) && s.family(row) == s.family(s.option_);
            out.current = row == s.entry_;
        } else if (row >= s.axes_) {
            snprintf(r.text, sizeof r.text, "%s", r.ko ? "새로 측정" : "Measure");
        } else {
            const Axis &x = *axisOf(s.group(), row);
            const char *name = r.ko ? x.label : x.plain;
            const int v = s.values_[row];
            out.enabled = !s.axisOff(row);
            if (!out.enabled) snprintf(r.text, sizeof r.text, "%s  –", name);
            else if (!x.plus) snprintf(r.text, sizeof r.text, "%s  %dK", name, v);
            else if (!v) snprintf(r.text, sizeof r.text, "%s  0", name);
            else snprintf(r.text, sizeof r.text, "%s  %c%d", name, v < 0 ? x.minus : x.plus, v < 0 ? -v : v);
        }
        return out;
    }

    int  item_, count_, entry_, option_, column_, axis_, axes_;
    int  values_[AXES], stored_[AXES], entryValues_[AXES];
    bool greyed_, touched_, measured_;
    const char *status_;
    int triedCount_;
    struct { int option, values[AXES]; } tried_[MAX_TRIED];   // stored values of the options previewed
    signed char avail_[MAX_ROWS];
};

} // namespace

Screen *createTuningScreen(App &app, int item) {
    if (item < 0 || item >= MENU_ITEMS) return 0;
    const int group = kMenuItems[item].group;
    if (group != G_WB && group != G_STYLE && group != G_EFFECT && group != G_BRIGHTNESS) return 0;
    return new TuningScreen(app, item);
}

} // namespace uicore
