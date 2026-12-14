#include "menu_actions.h"
#include "uicore/app.h"
#include "uicore/platform.h"
#include "uicore/log.h"
#include "uicore/camera_state.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace uicore {
namespace {

const char *SA_name(int r) {
    switch (r) {
        case SA_DONE:        return "DONE";
        case SA_DEVICE_SEAL: return "DEVICE-SEAL";
        case SA_NOT_AVAILABLE: return "NOT-AVAILABLE";
        default:             return "UNSUPPORTED";
    }
}

} // namespace

bool menuActionGateEnabled() {
    const char *e = getenv("A5K_EXPERIMENTAL");
    if (e && *e) return true;
    FILE *f = fopen("/android/a5k/experimental", "r");   // RAM tmpfs marker (brick-safe)
    if (f) { fclose(f); return true; }
    return false;
}

const char *menuCardBlock(int group, int value, int cardSession) {
    if (cardSession != CARD_UP && cardSession != CARD_AWAY) return 0;
    if (group == 138 && value >= 0 && value != 2)
        return "\xec\xb9\xb4\xeb\x93\x9c \xec\x84\xb8\xec\x85\x98 \xec\xa4\x91: USB\xeb\x8a\x94 MTP \xea\xb3\xa0\xec\xa0\x95";   // "카드 세션 중: USB는 MTP 고정"
    if (group == 145 && value < 0)
        return "\xec\xb9\xb4\xeb\x93\x9c \xec\x84\xb8\xec\x85\x98 \xec\xa4\x91\xec\x97\x90\xeb\x8a\x94 \xed\x8f\xac\xeb\xa7\xb7 \xeb\xb6\x88\xea\xb0\x80";   // "카드 세션 중에는 포맷 불가"
    if (group == 155 && value < 0)
        return "\xec\xb9\xb4\xeb\x93\x9c \xec\x84\xb8\xec\x85\x98 \xec\xa4\x91\xec\x97\x90\xeb\x8a\x94 \xeb\xa6\xac\xec\x85\x8b \xeb\xb6\x88\xea\xb0\x80";   // "카드 세션 중에는 리셋 불가"
    return 0;   // Recover Image DB / Delete act on the image DB (DCIM, PRIVATE), never on A5K/
}

const char *menuActionCardBlock(const MenuActionDesc &d, int cardSession) {
    return menuCardBlock(d.group, -1, cardSession);
}

int runMenuAction(App &app, const MenuActionDesc &d, char *toastOut, int n) {
    CameraControl *cam = app.camera();
    int r = cam ? cam->systemAction(d.sysAction, d.arg) : SA_UNSUPPORTED;
    logf("menu-action: %s arg=%s -> %s", d.title ? d.title : "?", d.arg ? d.arg : "(launcher)", SA_name(r));
    if (!toastOut || n <= 0) return r;
    // UTF-8 result lines.
    const char *done = "\xec\x8b\xa4\xed\x96\x89\xeb\x90\xa8";                                        // "실행됨"
    const char *seal = "\xea\xb8\xb0\xea\xb8\xb0\xec\x97\x90\xec\x84\x9c \xeb\x8f\x99\xec\x9e\x91 (device-seal)";  // "기기에서 동작 (device-seal)"
    const char *nope = "\xea\xb2\xbd\xeb\xa1\x9c \xec\x97\x86\xec\x9d\x8c";                            // "경로 없음"
    // The stock caution for an item that refuses in the current state (measured, menu/0012: Delete with no
    // registered image, Wi-Fi items in airplane mode): "이 기능이 현재 사용되지 않습니다."
    const char *na = "\xec\x9d\xb4 \xea\xb8\xb0\xeb\x8a\xa5\xec\x9d\xb4 \xed\x98\x84\xec\x9e\xac \xec\x82\xac\xec\x9a\xa9\xeb\x90\x98\xec\xa7\x80 \xec\x95\x8a\xec\x8a\xb5\xeb\x8b\x88\xeb\x8b\xa4.";
    const char *msg = r == SA_DONE ? done : r == SA_DEVICE_SEAL ? seal : r == SA_NOT_AVAILABLE ? na : nope;
    snprintf(toastOut, n, "%s", msg);
    return r;
}

} // namespace uicore
