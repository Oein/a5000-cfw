#include "cautions.h"
#include "stock_ops.h"
#include "engine.h"
#include "resync.h"
#include "handoff_watch.h"
#include "uicore/log.h"
#include <string.h>
#include <time.h>

namespace a5kinproc {
using uicore::Notice;
using uicore::logf;

namespace {
enum : unsigned long { OFF_IdGet = 0x37DCBC, OFF_GetResource = 0x34978C, OFF_HighlightManager = 0xEED98C };
enum { NO_CAUTION = 0xFFFF, TRIGGER = 1, STAY = 2, EXCLUSION = 16 };

// Fields of the stock ViewCaution (viewUnified2 sub_36A156 and the actions it calls).
enum { VIEW_STATE = 4, VIEW_TYPE = 300, VIEW_CAUTION = 308 };

struct Resource {               // one record of the caution table, 32-bit layout
    const unsigned *text;
    const void *icon;
    int beep;
    const void *lamp;
    unsigned char type, mute;
    unsigned short lampPattern, seconds;
};

struct Covered { const char *name; int kind, arg, id; };
Covered g_views[] = {
    { "view/CAUTION", Notice::CAUTION, 0, -1 },
    { "@V00F", Notice::CAUTION, 0, -1 },
    { "view/SALVAGERESTORE", Notice::RECOVERY, 0, -1 },
    { "view/USBAUTO", Notice::USB, 1, -1 },
    { "view/USBMASSSTORAGE", Notice::USB, 2, -1 },
    { "view/USBMTP", Notice::USB, 3, -1 },
    { "view/USBREMOTEPC", Notice::USB, 4, -1 },
};
enum { VIEWS = sizeof g_views / sizeof g_views[0] };

Engine *volatile g_eng;         // set once the ids are known
const Covered *volatile g_on;   // worker thread
volatile bool g_shown;          // our screen has read the message
bool g_hadPanel;
Notice g_notice;

// The shooting views, to go back to the one the camera was in.
struct Named { const char *name; int id; };
Named g_shooting[] = { { "view/STLREC", -1 }, { "view/PANORAMA_STL", -1 }, { "view/MOVIE_REC_PATCH", -1 } };
int g_lastShooting;
long g_straySince, g_strayTry;  // 0 = no stray view
long g_strayFirst;              // the first of a run of stray views
int g_strayCount;
enum { STRAY_NOTICE_MS = 700, STRAY_CLOSE_MS = 1200, STRAY_GIVE_UP_MS = 15000, STRAY_RUN_MS = 60000, STRAY_RUN = 4 };

// Views that work on the card: closing one could leave the work half done, so it stays open behind our notice and
// gets the keys. The offer to repair the image database goes on in our own repair screen instead.
enum { KEEP_NO = -1, KEEP_REPAIR = 2, KEEP_UNKNOWN = 99 };      // index of g_keep; UNKNOWN = a view that does not close
volatile int g_strayKeep = KEEP_NO;
Named g_keep[] = { { "view/RECOVERY", -1 }, { "view/REPAIR_BROWSER", -1 }, { "view/AUTOREPAIR", -1 },
                      { "view/FORMAT", -1 }, { "view/SETTING_SAVE", -1 } };
int g_clockView = -1;           // the stock clock wizard: our own setup screen takes its place

int closeTop(void *p) {
    Engine *eng = *(Engine **)p;
    return funcModeIsStockView(eng->currentFuncEventMode()) ? eng->closeCurrentView() : 3;
}

int recoveryId() {
    for (int i = 0; i < VIEWS; ++i) if (g_views[i].kind == Notice::RECOVERY) return g_views[i].id;
    return -1;
}

long uptimeMs() { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000L + t.tv_nsec / 1000000; }

int findIds(void *p) {
    Engine *eng = *(Engine **)p;
    typedef int (*Get)(const char *, const char *);
    for (int i = 0; i < VIEWS; ++i)
        g_views[i].id = ((Get)((eng->libObj() + OFF_IdGet) | 1))(g_views[i].name, 0);
    g_clockView = ((Get)((eng->libObj() + OFF_IdGet) | 1))("view/INITIAL_SETTING", 0);
    for (unsigned i = 0; i < sizeof g_keep / sizeof g_keep[0]; ++i)
        g_keep[i].id = ((Get)((eng->libObj() + OFF_IdGet) | 1))(g_keep[i].name, 0);
    for (unsigned i = 0; i < sizeof g_shooting / sizeof g_shooting[0]; ++i)
        g_shooting[i].id = ((Get)((eng->libObj() + OFF_IdGet) | 1))(g_shooting[i].name, 0);
    return 1;
}

int readRow(void *p) {
    Engine *eng = *(Engine **)p;
    // The two rows are widgets of their own. HighlightManager: +24 = 32-byte records per layer (+8 = the
    // selected widget), +28 = the layer in use. ViewBaseProduct::GetHighlightPos reads another layer here.
    enum { ROW_OK = 0x7E23FEB, ROW_CANCEL = 0x7E33FEB, LAYERS = 64 };
    void *view = eng->topView();
    const int *hl = *(const int *const *)(eng->libObj() + OFF_HighlightManager);
    if (!view || eng->viewId(view) != recoveryId() || !hl || !hl[6] || hl[7] < 0 || hl[7] >= LAYERS) return -1;
    const int widget = ((const int *)hl[6])[8 * hl[7] + 2];
    return widget == ROW_OK ? 0 : widget == ROW_CANCEL ? 1 : -1;
}

int keptView(Engine *eng) {
    const int id = eng->viewId(eng->topView());
    for (unsigned i = 0; i < sizeof g_keep / sizeof g_keep[0]; ++i) if (id > 0 && g_keep[i].id == id) return i;
    return KEEP_NO;
}

const Covered *coveredView(Engine *eng) {
    const int id = eng->viewId(eng->topView());
    for (int i = 0; i < VIEWS; ++i)
        if (id > 0 && g_views[i].id == id) return &g_views[i];
    return 0;
}

const Resource *resourceOf(Engine *eng, unsigned id, int type) {
    typedef const Resource *(*Get)(unsigned, unsigned);
    const Get get = (Get)((eng->libObj() + OFF_GetResource) | 1);
    const int layer = type == 9 ? STAY : type == 12 || (type >= 15 && type <= 17) ? EXCLUSION : TRIGGER;
    return get(id, layer);
}

// ViewSalvageRestore (viewUnified8 sub_12D7C): 4 = the question, 5 = the second question, 6 = really stop.
void readRecovery(Engine *eng) {
    const char *view = (const char *)eng->topView();
    if (!view) return;
    const int state = *(const volatile int *)(view + VIEW_STATE);
    g_notice.arg = state >= 4 && state <= 6 ? state - 3 : 0;
    struct Row { Engine *eng; int row; } r = { eng, -1 };
    int ret = -1;
    if (g_notice.arg && callOnViewThread(eng, readRow, &r, sizeof r, &ret) == VT_RAN && ret >= 0) g_notice.row = ret;
}

void readCaution(Engine *eng) {
    const char *view = (const char *)eng->topView();
    if (!view) return;
    const unsigned id = *(const volatile unsigned short *)(view + VIEW_CAUTION);
    const int type = *(const volatile unsigned char *)(view + VIEW_TYPE);
    if (id == NO_CAUTION || (g_notice.kind == Notice::CAUTION && g_notice.code == id)) return;
    Notice n;
    n.kind = Notice::CAUTION;
    n.code = id;
    n.type = type;
    if (const Resource *r = resourceOf(eng, id, type)) {
        const int texts = r->type == 28 ? 3 : 1;
        for (int i = 0; r->text && i < texts; ++i) n.text[i] = r->text[i] & 0xffffff;
        n.dark = r->mute == 1;
        n.seconds = r->seconds;
    }
    g_notice = n;
    logf("notice: caution 0x%x type %d text 0x%x 0x%x 0x%x, %d s", id, type, n.text[0], n.text[1], n.text[2], n.seconds);
}
} // namespace

bool coverTick(Engine *eng, int funcMode, long now) {
    static long retry = 0;
    if (!g_eng) {
        if (now < retry) return false;
        retry = now + 1000;
        int r = -1;
        if (callOnViewThread(eng, findIds, &eng, sizeof eng, &r) != VT_RAN) return false;
        for (int i = 0; i < VIEWS; ++i) logf("notice: %s = view id 0x%x", g_views[i].name, g_views[i].id);
        __sync_synchronize();
        g_eng = eng;
    }
    const Covered *v = eng->viewIsNative() ? coveredView(eng) : 0;
    if (v != g_on) {
        if (v && !g_on) g_hadPanel = coverTakePanel();
        if (!v) coverReturnPanel(g_hadPanel);
        logf("notice: %s (funcMode %d)", v ? v->name : "closed", funcMode);
        g_shown = false;
        g_on = v;
        g_notice = Notice();
        if (v) { g_notice.kind = v->kind; g_notice.arg = v->arg; }
    }
    if (v && v->kind == Notice::CAUTION) readCaution(eng);
    if (v && v->kind == Notice::RECOVERY) readRecovery(eng);
    return v != 0;
}

bool coverStray(Engine *eng, int funcMode, bool stray, long now) {
    if (!stray) {
        if (g_straySince) logf("notice: unasked stock view gone after %ld ms (funcMode %d)", now - g_straySince, funcMode);
        g_straySince = 0;
        g_strayKeep = KEEP_NO;
        if (funcModeIsShooting(funcMode)) {
            const int id = eng->viewId(eng->topView());
            for (unsigned i = 0; i < sizeof g_shooting / sizeof g_shooting[0]; ++i)
                if (g_shooting[i].id == id) g_lastShooting = i;
        }
        return false;
    }
    if (!g_eng || (funcMode != 21 && funcMode != 23) || !eng->viewIsNative()) return false;
    if (!g_straySince) {
        if (!g_strayFirst || now - g_strayFirst > STRAY_RUN_MS) { g_strayFirst = now; g_strayCount = 0; }
        if (keptView(eng) == KEEP_NO && ++g_strayCount > STRAY_RUN) g_strayKeep = KEEP_UNKNOWN;     // it comes back
        g_straySince = now;
        g_strayTry = now;
        logf("notice: unasked stock view 0x%x (funcMode %d) kept behind our picture", eng->viewId(eng->topView()), funcMode);
        if (g_clockView > 0 && eng->viewId(eng->topView()) == g_clockView) askClock();
    }
    const int kept = keptView(eng);
    if (kept != KEEP_NO && g_strayKeep != kept) {
        logf("notice: view 0x%x works on the card, left open", eng->viewId(eng->topView()));
        g_strayKeep = kept;
        if (kept == KEEP_REPAIR) requestOp(uicore::OP_REPAIR_AUTO);
    } else if (g_strayKeep == KEEP_NO && now - g_straySince > STRAY_GIVE_UP_MS) {
        logf("notice: view 0x%x does not close, the keys go to it", eng->viewId(eng->topView()));
        g_strayKeep = KEEP_UNKNOWN;
    }
    if (g_strayKeep != KEEP_NO) return true;
    if (now - g_strayTry < (funcMode == 21 ? STRAY_NOTICE_MS : STRAY_CLOSE_MS)) return true;
    g_strayTry = now + STRAY_CLOSE_MS;
    int r = -1;
    if (funcMode == 21) r = eng->openStockView(g_shooting[g_lastShooting].name);
    else callOnViewThread(eng, closeTop, &eng, sizeof eng, &r);
    logf("notice: back to shooting from funcMode %d: %d", funcMode, r);
    return true;
}

CoverKey coverKey() {
    Engine *eng = g_eng;
    const Covered *v = eng ? coveredView(eng) : 0;
    if (!v && g_strayKeep != KEEP_NO && g_strayKeep != KEEP_REPAIR && !g_hostedView) return COVER_STOCK;
    return !v ? COVER_NONE : v->kind == Notice::CAUTION ? COVER_ANY_BUTTON : v->kind == Notice::RECOVERY ? COVER_STOCK : COVER_NONE;
}

bool coverNotice(Notice *out) {
    if (!g_on && g_straySince && g_strayKeep != KEEP_REPAIR && uptimeMs() - g_straySince >= STRAY_NOTICE_MS) {
        *out = Notice();
        out->kind = Notice::WAIT;
        out->arg = g_strayKeep == KEEP_NO ? 0 : g_strayKeep == KEEP_UNKNOWN ? 2 : 1;
        out->dark = true;
        return true;
    }
    if (!g_on || (g_notice.kind == Notice::CAUTION && !g_notice.code)) return false;
    *out = g_notice;
    g_shown = true;
    return true;
}

bool coverShown() { return g_shown; }

bool adoptRepairView(Engine *eng, int *below) {
    if (!g_eng || !eng->viewIsNative() || keptView(eng) != KEEP_REPAIR) return false;
    *below = g_shooting[g_lastShooting].id;
    return true;
}

bool autoReviewUp(Engine *eng, int funcMode) {
    if (funcMode != 21 || !g_eng || !eng->viewIsNative()) return false;
    const int id = eng->viewId(eng->topView());
    for (unsigned i = 0; i < sizeof g_shooting / sizeof g_shooting[0]; ++i)
        if (id > 0 && g_shooting[i].id == id) return true;
    return false;
}

} // namespace a5kinproc
