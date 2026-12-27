// The few menu actions that are not a setting and not one of our screens: the stock focus views under our OSD, the
// end of the card session, USB storage. Also the position the stock browser opens at. No stock screen is shown.
// Everything here is RAM only: nothing writes Backup.bin, flash or NAND.
#include "engine.h"
#include "emunand_session.h"
#include "resync.h"                 // callOnViewThread
#include "uicore/platform.h"       // SysAction / SysActionResult
#include "uicore/log.h"
#include <unistd.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

namespace a5kinproc {

using uicore::logf;
using uicore::SA_DONE;
using uicore::SA_NOT_AVAILABLE;
using uicore::SA_UNSUPPORTED;

// Playback/0003. These structures are passed by value by the camera's ARM ABI.
struct PlaybackCondition { unsigned words[14]; };
struct PlaybackEntryId { unsigned words[4]; };

static unsigned galleryManager(Engine *eng, unsigned long ctrl) {
    unsigned media = 0;
    typedef int (*GetMedia)(int, unsigned *);
    ((GetMedia)((eng->libObj() + 0x2FAF3C) | 1))(1, &media);
    typedef unsigned (*GetManager)(unsigned);
    return media ? ((GetManager)((ctrl + 0x10EC4) | 1))(media) : 0;
}

static int setGalleryFocus(Engine *eng, int mode, int group, int item, bool *emptyAvchd) {
    unsigned long mpr = find_base("libmpr.so"), ctrl = find_base("libmprctrl.so");
    if (!mpr || !ctrl) return -1;

    const unsigned masks[] = { 1, 4, 8 };
    PlaybackCondition cond = {{ masks[mode], mode == 2 ? 1u : 3u }};
    PlaybackEntryId id = {{ mode == 2 ? 1u : 0u, 0, (unsigned)group, (unsigned)item }};
    *emptyAvchd = false;
    if (mode == 2) {
        void *self = *(void **)(ctrl + 0x3DD1C);
        unsigned manager = galleryManager(eng, ctrl);
        if (!self || !manager) return -1;
        typedef int (*GetFocus)(void *, unsigned, PlaybackCondition, PlaybackEntryId,
                                unsigned, unsigned *, unsigned *, PlaybackEntryId *, unsigned *);
        PlaybackEntryId query = {{ 1, 0, ~0u, ~0u }}, out = {};
        unsigned found[2] = {}, kind = 0, resume[32] = {};
        int r = ((GetFocus)((mpr + 0x21BF88) | 1))(self, manager, cond, query, 8, found, &kind, &out, resume);
        if (r != 0 && r != 8) return r;
        *emptyAvchd = r == 8;
    }
    void *self = *(void **)(ctrl + 0x3DD1C);
    unsigned manager = galleryManager(eng, ctrl);
    if (!self || !manager) return -1;
    typedef int (*SetFocus)(void *, unsigned, PlaybackCondition, PlaybackEntryId);
    return ((SetFocus)((mpr + 0x21C014) | 1))(self, manager, cond, id);
}

// Position the stock browser opens at. prepAgain: the browser models were not prepared for this call.
int galleryFocus(Engine *eng, int mode, int group, int item, bool prepAgain) {
    bool emptyAvchd;
    uicore::beat();
    int focus = setGalleryFocus(eng, mode, group, item, &emptyAvchd);
    uicore::beat();
    if (focus == 0xA && prepAgain && browserPrepare(eng, logf, mode, uicore::beat) == 1)
        focus = setGalleryFocus(eng, mode, group, item, &emptyAvchd);
    logf("action: gallery focus mode %d position %d/%d -> %d", mode, group, item, focus);
    if (focus == 0 && emptyAvchd && browserPrepare(eng, logf, mode, uicore::beat) != 1) return -1;
    return focus;
}

// Forwarded from InprocCamera::systemAction (camera_inproc.cpp). eng may be 0.
int runSystemAction(Engine *eng, int kind, const char *arg) {
    switch (kind) {
        case uicore::SYS_FOCUS_VIEW: {
            if (!eng || !eng->ok() || !arg) return SA_NOT_AVAILABLE;
            int r = 0;
            if (!strcmp(arg, "review-end")) return eng->modelExec0("@M00F", 9) == 0 ? SA_DONE : SA_NOT_AVAILABLE;
            if (!strcmp(arg, "magnifier")) {
                const int g = 184;
                bool known = false;
                if (eng->cvpdmCall(Engine::CVPDM_GREY, g, 0, &known) || !known) return SA_NOT_AVAILABLE;
                const int vr = callOnViewThread(eng, [](void *a) -> int {
                    bool called = false; const int ok = (*(Engine **)a)->cvpdmCall(Engine::CVPDM_EXEC, 184, 0, &called);
                    return called && ok; }, &eng, sizeof eng, &r);
                logf("action: focus magnifier, view thread %d ret %d", vr, r);
                return vr == VT_RAN && r ? SA_DONE : SA_NOT_AVAILABLE;
            }
            // The stock list opens the same view after Zone (raw 11) or Flexible Spot (4) was confirmed.
            int area = 0;
            if (!eng->readModelParam("@M00B", 24, 0x155, &area) || (area != 4 && area != 11)) return SA_NOT_AVAILABLE;
            r = eng->openStockView("view/FOCUSAREA_C", area == 11 ? 7 : 6);
            logf("action: AF frame placing for area %d -> %d", area, r);
            return r == 0 ? SA_DONE : SA_NOT_AVAILABLE;
        }
        case uicore::SYS_END_CARD_SESSION:
            return requestFormatDetach() ? SA_DONE : SA_NOT_AVAILABLE;
        case uicore::SYS_USB_STORAGE:
            if (!arg || (strcmp(arg, "auto") && strcmp(arg, "msc"))) return SA_UNSUPPORTED;
            return requestUsbStorage(eng, !strcmp(arg, "auto") ? 1 : 2) ? SA_DONE : SA_NOT_AVAILABLE;
        default:
            return SA_UNSUPPORTED;
    }
}

} // namespace a5kinproc
