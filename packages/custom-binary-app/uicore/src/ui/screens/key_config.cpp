// Custom Key settings screen (사용자 키 설정): lists each customizable shooting key with its
// currently-assigned function; CONFIRM/RIGHT opens a function picker; choosing one updates the
// shared shooting Custom Key table (keymap_shoot) and persists it (shootKeymapSave -> conf file).
// Reached from the main menu's "custom-key" item (see menu_cascade.cpp). Pure uicore: no platform
// headers. Visual language matches the cascade menu (Sony #D34100 selection, rules, dim rows).
#include "uicore/screen.h"
#include "uicore/app.h"
#include "uicore/canvas.h"
#include "uicore/gfx.h"
#include "uicore/keymap_shoot.h"
#include "uicore/left_rail.h"
#include <stdio.h>
#include <string.h>

namespace uicore {
namespace {

const Color kBg       = { 0, 0, 0, 255 };
const Color kSel      = { 0xD3, 0x41, 0x00, 255 };   // focused selection (Sony active)
const Color kAccent   = { 0xff, 0x9a, 0x2e, 255 };
const Color kWhite    = { 255, 255, 255, 255 };
const Color kDim      = { 0xb9, 0xbc, 0xc0, 255 };
const Color kRule     = { 0x3a, 0x3d, 0x42, 255 };

// UTF-8 aware truncation to fit maxPx physical pixels (whole characters).
void fitPx(const Gfx &g, int font, const char *s, int maxPx, char *out, int outN) {
    int n = (int)strlen(s);
    if (n >= outN) n = outN - 1;
    memcpy(out, s, n); out[n] = 0;
    while (n > 0 && g.textWidth(font, out) > maxPx) {
        n--;
        while (n > 0 && (out[n] & 0xC0) == 0x80) n--;
        out[n] = 0;
    }
}

class KeyConfigScreen : public Screen {
public:
    KeyConfigScreen() : sel_(0), modal_(false), pickSel_(0) {}
    const char *title() const { return "KEYCONFIG"; }
    Context context() const { return CTX_MENU; }     // wheel scrolls, OK confirms (menu bindings)

    void onAction(Action a, int value, App &app) {
        if (!app.pickerActionAllowed()) return;
        if (a == ACT_DIAL_MAIN_CW || a == ACT_DIAL_SUB_CW)  a = ACT_NAV_DOWN;
        if (a == ACT_DIAL_MAIN_CCW || a == ACT_DIAL_SUB_CCW) a = ACT_NAV_UP;
        if (modal_) { pickerAction(a); return; }
        switch (a) {
            case ACT_NAV_UP:   sel_ = (sel_ - 1 + SK_COUNT) % SK_COUNT; break;
            case ACT_NAV_DOWN: sel_ = (sel_ + 1) % SK_COUNT; break;
            case ACT_NAV_RIGHT:
            case ACT_CONFIRM:  openPicker(); break;
            case ACT_NAV_LEFT:
            case ACT_BACK:
            case ACT_MENU:     app.popScreen(); break;
            default: break;
        }
    }

    void openPicker() {
        pickSel_ = (int)shootKeymap().func((ShootKey)sel_);
        if (pickSel_ < 0 || pickSel_ >= SF_COUNT) pickSel_ = 0;
        modal_ = true;
    }

    void pickerAction(Action a) {
        PickerRows rows;
        LeftRail rail = pickerRail(rows, true);
        // Right has always confirmed a key assignment on this screen.
        if (a == ACT_NAV_RIGHT) a = ACT_CONFIRM;
        LeftRailResult result = handleLeftRail(a, rail, LEFT_RAIL_BACK_ON_LEFT);
        pickSel_ = rail.columns[0].selected;
        if (result == LEFT_RAIL_CONFIRM) {
            shootKeymap().set((ShootKey)sel_, (ShootFunc)pickSel_);
            shootKeymapSave();
            modal_ = false;
        } else if (result == LEFT_RAIL_CANCEL) {
            modal_ = false;
        }
    }

    void draw(Canvas &c, App &app) {
        const Gfx &g = app.gfx();
        c.clear(kBg);
        // header
        const bool localized = g.hasFonts();
        g.text(c, GF_UI_27, 24, 34, localized ? "사용자 키 설정" : "Custom key settings", kAccent, false);
        char pos[24]; snprintf(pos, sizeof pos, "%d / %d", sel_ + 1, SK_COUNT);
        int pw = g.textWidth(GF_UI_24, pos);
        g.text(c, GF_UI_24, PANEL_W - 24 - pw, 32, pos, kDim, false);
        c.fillRect(0, 50, PANEL_W, 2, kRule);

        // key rows: [key label] .......... [assigned function]
        const int rowTop = 66, rowH = 58;
        for (int i = 0; i < SK_COUNT; i++) {
            int y = rowTop + i * rowH;
            bool sel = i == sel_;
            if (sel) c.fillRect(0, y, PANEL_W, rowH, kSel);
            Color lc = sel ? kWhite : kWhite;
            Color vc = sel ? kWhite : kAccent;
            char lb[64]; fitPx(g, GF_UI_26, keyLabel((ShootKey)i, localized), 300, lb, sizeof lb);
            g.text(c, GF_UI_26, 24, y + 38, lb, lc, false);
            const char *fl = functionLabel(shootKeymap().func((ShootKey)i), localized);
            char vb[64]; fitPx(g, GF_UI_26, fl, 320, vb, sizeof vb);
            int vw = g.textWidth(GF_UI_26, vb);
            g.text(c, GF_UI_26, PANEL_W - 24 - vw, y + 38, vb, vc, false);
        }

        c.fillRect(0, PANEL_H - 30, PANEL_W, 2, kRule);
        // hint: "▲▼ 선택   ● 변경   MENU 닫기"
        const char *h = "\xe2\x96\xb2\xe2\x96\xbc \xec\x84\xa0\xed\x83\x9d   \xe2\x97\x8f \xeb\xb3\x80\xea\xb2\xbd   MENU \xeb\x8b\xab\xea\xb8\xb0";
        const char *hint = localized ? h : "Up/Dn  OK Change  MENU Close";
        int hw = g.textWidth(GF_UI_20, hint);
        g.text(c, GF_UI_20, PANEL_W - 24 - hw, PANEL_H - 10, hint, kDim, false);

        if (modal_) {
            c.fillRect(0, 0, PANEL_W, PANEL_H, rgba(0, 0, 0, 0xaa));
            PickerRows rows;
            drawLeftRail(c, g, pickerRail(rows, localized));
        }
    }

private:
    static const char *keyLabel(ShootKey key, bool localized) {
        static const char *const english[] = { "Up", "Down", "Left", "Right", "Center", "C1" };
        return localized ? shootKeyLabel(key) : english[key];
    }

    static const char *functionLabel(ShootFunc function, bool localized) {
        if (localized || function == SF_STOCK_FN) return shootFuncLabel(function);
        switch (function) {
            case SF_QUICK_BAR: return "Quick bar";
            case SF_EXPO_TARGET: return "Shutter / aperture";
            case SF_ISO_EV: return "Switch ISO / EV";
            case SF_ISO: return "Direct ISO";
            case SF_MODE_PICKER: return "Shoot mode";
            case SF_DRIVE_PICKER: return "Drive mode";
            case SF_AE_LOCK: return "AE Lock";
            case SF_ISO_PICKER: return "ISO picker";
            case SF_EXPOSURE_CONTROL: return "Exposure controls";
            default: return shootFuncToken(function);
        }
    }

    struct PickerRows {
        ShootFunc current;
        bool localized;
    };

    static LeftRailRow pickerRow(const void *context, int, int row) {
        const PickerRows &rows = *static_cast<const PickerRows *>(context);
        const ShootFunc function = (ShootFunc)row;
        LeftRailRow item = { functionLabel(function, rows.localized), -1, true,
                             function == rows.current, true, false };
        return item;
    }

    LeftRail pickerRail(PickerRows &rows, bool localized) const {
        rows.current = shootKeymap().func((ShootKey)sel_);
        rows.localized = localized;
        LeftRail rail = LeftRail();
        rail.title = keyLabel((ShootKey)sel_, localized);
        rail.footer = localized ? "▲▼ 선택  ● 확정  MENU 뒤로" : "Up/Dn  OK  MENU Back";
        rail.columns[0].count = SF_COUNT;
        rail.columns[0].selected = pickSel_;
        rail.columns[0].enabled = true;
        rail.columnCount = 1;
        rail.rowAt = pickerRow;
        rail.context = &rows;
        return rail;
    }

    int  sel_;        // selected key row
    bool modal_;      // function picker open
    int  pickSel_;    // selected function in the picker
};

} // namespace

Screen *createKeyConfigScreen() { return new KeyConfigScreen(); }

} // namespace uicore
