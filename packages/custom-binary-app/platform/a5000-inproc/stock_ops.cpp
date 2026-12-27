#include "stock_ops.h"
#include "engine.h"
#include "resync.h"
#include "handoff_watch.h"
#include "uicore/log.h"
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

namespace a5kinproc {
using uicore::logf;
using uicore::OpStatus;
using namespace uicore;

volatile int g_hostedView = 0;
volatile int g_powerOff = 0;                    // the camera powers off: stock closes its own views, nobody may wait

namespace {
enum { G_FORMAT = 145, G_REPAIR = 152, G_MEDIA = 153, G_VERSION = 154, G_MAC = 161, G_SSID = 165, G_NETWORK = 166 };
enum : unsigned long { OFF_Bkup_Reset = 0x34599C };
enum { CARD = 1, MEDIA_KEY = 0x12000001 };
const char *const REPAIR = "@M05E";
const char *const FORMAT = "@M017";
const char *const WIFI = "model/WIFI_INFO";
const char *const FILES = "@M07F";

struct Op {
    int op, state, percent, seconds, step;
    long since;
    char text[160];
} g_op;
volatile int g_request;
int g_baseView = -1;                                    // id of the view that was on top before host()

long nowMs() { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000L + t.tv_nsec / 1000000; }
bool isRepair(int op) { return op == G_REPAIR || op == OP_REPAIR_AUTO; }
void enter(int state, int step = 0) { g_op.state = state; g_op.step = step; g_op.since = nowMs(); }

bool host(Engine *eng, const char *view, int boot) {
    g_baseView = eng->viewId(eng->topView());
    g_hostedView = 1;
    __sync_synchronize();
    if (eng->openStockView(view, boot) == 0) return true;
    g_hostedView = 0;
    return false;
}
int closeOnView(void *p) {
    Engine *eng = *(Engine **)p;
    return eng->viewId(eng->topView()) == g_baseView ? 3 : eng->closeCurrentView();     // 3 = already gone
}

int resetGroup(void *p) {
    typedef int (*Reset)(int);
    struct Call { Engine *eng; int kind; } *c = (Call *)p;
    return ((Reset)((c->eng->libObj() + OFF_Bkup_Reset) | 1))(c->kind);
}

bool number(Engine *eng, const char *model, int selector, unsigned id, int *v) {
    return eng->readModelParam(model, selector, id, v);
}

// Remaining stills and movie time (viewUnified6 sub_36660 and sub_36338). The hosted stock view sends the two
// estimate requests; the answers are looked up with the same settings as keys. A lookup without the key list
// dereferences a null list inside the model.
void put(int *a, int &n, int id, int v) { a[2 * n] = id; a[2 * n + 1] = v; ++n; }

bool mediaRead(Engine *eng) {
    const unsigned ids[] = { 0x155, 0x156, 0x157, 0x158 };
    int q[4] = { -1, -1, -1, -1 }, in[16], n = 0;
    if (!eng->readModelParams("@M00F", 22, ids, q, 4)) return false;
    put(in, n, MEDIA_KEY, CARD);
    put(in, n, 0x12000002, 5);
    put(in, n, 0x106, q[0] >= 1 && q[0] <= 3 ? q[0] : 0);
    put(in, n, 0x107, q[1] == 0 ? 1 : q[1] == 2 || q[1] == 3 ? q[1] : 0);
    put(in, n, 0x108, q[2] == 0 || q[2] == 1 ? q[2] : 2);
    put(in, n, 0x109, q[3] == 1 ? 2 : q[3] == 0 ? 0 : 1);
    put(in, n, 0x10A, 0);
    const bool shots = eng->modelQueryN(FILES, 1, in, n, 0x10D, &g_op.percent) && g_op.percent >= 0;
    unsigned char format = 0, size = 0;
    n = 0;
    eng->storeByte(0x01070087, &format);
    put(in, n, 0x12000002, format);
    if (format == 4) {
        eng->storeByte(0x010700A5, &size);
        const int mapped = size == 3 ? 2 : 0;
        put(in, n, 0x104, mapped);
        put(in, n, 0x102, 4);
        put(in, n, 0x101, mapped == 2 ? 1 : 2);
    } else {
        eng->storeByte(0x010700A1, &size);
        put(in, n, 0x101, size);
        put(in, n, 0x102, 0);
    }
    put(in, n, MEDIA_KEY, CARD);
    const bool time = eng->modelQueryN(FILES, 0, in, n, 0x103, &g_op.seconds) && g_op.seconds >= 0;
    static int last = -1;
    const int now = shots * 2 + time;
    if (now != last) logf("op: media info size %d aspect %d drive %d/%d movie %d/%d -> %d shots, %d s", q[0], q[1], q[2], q[3],
                          format, size, g_op.percent, g_op.seconds);
    last = now;
    return shots && time;
}

// The estimate is ready (status 7): remember it and start the repair.
void startRepair(Engine *eng) {
    bool valid = false;
    if (eng->readModelBool(REPAIR, 3, 0x105, &valid) && valid) number(eng, REPAIR, 3, 0x106, &g_op.seconds);
    const int r = eng->modelExec0(REPAIR, 4);
    logf("op: image database estimate %d s, repair requested %d", g_op.seconds, r);
    enter(r < 0 ? OpStatus::FAIL : OpStatus::RUN, 1);
}

void step(Engine *eng) {
    const long age = nowMs() - g_op.since;
    if (g_op.state == OpStatus::PREP) {
        if (isRepair(g_op.op)) {
            bool ready = false;
            int status = -1;
            const bool a = eng->readModelBool(REPAIR, 1, 0x103, &ready), b = number(eng, REPAIR, 2, 0x104, &status);
            static int last = -1;
            const int now = (a << 9) | (ready << 8) | (b ? status & 0xff : 0xff);
            if (now != last) logf("op: image database model ready %d/%d status %d/%d after %ld ms", a, ready, b, status, age);
            last = now;
            if (age >= 800 && a && ready && b) enter(OpStatus::ASK);
        } else if (g_op.op == G_FORMAT) {
            int status = -1;
            if (age >= 800 && number(eng, FORMAT, 0, 0x100, &status)) {
                if (status == 0) enter(OpStatus::ASK);
                else if (status == 2 || age > 5000) enter(OpStatus::FAIL);
            }
        } else if (g_op.op == G_MEDIA && age >= 800) {
            if (mediaRead(eng)) enter(OpStatus::INFO);
            else if (age > 6000) enter(g_op.percent >= 0 ? OpStatus::INFO : OpStatus::FAIL);
        }
        if (g_op.state == OpStatus::PREP && nowMs() - g_op.since > 15000) enter(OpStatus::FAIL);
        return;
    }
    if (g_op.state != OpStatus::RUN) return;
    if (isRepair(g_op.op)) {
        int status = -1;
        number(eng, REPAIR, 2, 0x104, &status);
        if (g_op.step == 0) {                           // the estimate comes first, like the stock second question
            if (status == 7) startRepair(eng);
        } else number(eng, REPAIR, 4, 0x107, &g_op.percent);
        if (g_op.step == 1 && status == 2) { g_op.percent = 100; enter(OpStatus::DONE); }
        else if (status == 12) enter(OpStatus::FAIL);
        else if (g_op.step == 0 && age > 60000) enter(OpStatus::FAIL);
    } else if (g_op.op == G_FORMAT) {
        int result = -1;
        number(eng, FORMAT, 3, 0x105, &g_op.percent);
        if (age >= 500 && number(eng, FORMAT, 1, 0x101, &result) && result >= 0) enter(result == 0 ? OpStatus::DONE : OpStatus::FAIL);
    } else if (g_op.op == G_SSID) {
        int result = -1;
        if (age >= 500 && number(eng, WIFI, 5, 0x109, &result)) enter(result == 0 ? OpStatus::DONE : OpStatus::FAIL);
        else if (age > 10000) enter(OpStatus::FAIL);
    }
}
} // namespace

bool opBegin(Engine *eng, int op) {
    if (!eng || !eng->ok() || g_op.op) return false;
    memset(&g_op, 0, sizeof g_op);
    g_op.percent = -1;
    g_op.seconds = -1;
    enter(OpStatus::PREP);
    switch (op) {
        case G_MAC:
            enter(eng->modelString(WIFI, 1, 0x101, g_op.text, sizeof g_op.text) ? OpStatus::INFO : OpStatus::FAIL);
            break;
        case G_VERSION: {
            int lens = 0;
            if (number(eng, "@M076", 1, 0x101, &lens) && lens > 0)
                snprintf(g_op.text, sizeof g_op.text, "%d.%02d", (lens >> 16) & 0xffff, lens & 0xffff);
            enter(OpStatus::INFO);
            break;
        }
        case G_SSID: case G_NETWORK: enter(OpStatus::ASK); break;
        case G_REPAIR: if (!host(eng, "view/MANUALREPAIR", 0)) return false; break;
        case OP_REPAIR_AUTO: if (!host(eng, "view/AUTOREPAIR", 1)) return false; break;
        case G_FORMAT: if (!host(eng, "view/FORMAT", 1)) return false; break;
        case G_MEDIA: if (!host(eng, "view/MEDIA_FILE_MANAGEMENT", 0)) return false; break;
        default: return false;
    }
    g_op.op = op;
    logf("op: %d begin, state %d hosted %d", op, g_op.state, g_hostedView);
    return true;
}

void opStatus(Engine *eng, OpStatus *out) {
    const int before = g_op.state;
    if (g_op.op && eng && eng->ok()) step(eng);
    if (g_op.state != before) logf("op: %d state %d -> %d (percent %d, seconds %d)", g_op.op, before, g_op.state, g_op.percent, g_op.seconds);
    out->state = g_op.op ? g_op.state : (int)OpStatus::FAIL;
    out->percent = g_op.percent;
    out->seconds = g_op.seconds;
    snprintf(out->text, sizeof out->text, "%s", g_op.text);
}

void opAnswer(Engine *eng, bool yes) {
    if (!g_op.op || g_op.state != OpStatus::ASK) return;
    if (!yes) {
        if (isRepair(g_op.op)) {                        // the stock decline, so the card is not offered again
            const int again[] = { MEDIA_KEY, CARD, 0x4E, g_op.op == G_REPAIR ? 2 : 1 };
            eng->modelExec0(REPAIR, 6);
            if (g_op.op == OP_REPAIR_AUTO) eng->modelSetN("@M00A", 4, again, 2);
        }
        return;
    }
    enter(OpStatus::RUN);
    int r = 0;
    if (isRepair(g_op.op)) {                            // the automatic view has made the estimate already
        int status = -1;
        if (number(eng, REPAIR, 2, 0x104, &status) && status == 7) { startRepair(eng); return; }
        r = eng->modelExec0(REPAIR, 2);
    }
    else if (g_op.op == G_FORMAT) r = eng->modelExec0(FORMAT, 3);
    else if (g_op.op == G_SSID) r = eng->modelSet1(WIFI, 3, 0x10A, 5);
    else if (g_op.op == G_NETWORK) {
        struct { Engine *eng; int kind; } call = { eng, 3 };
        const int vt = callOnViewThread(eng, resetGroup, &call, sizeof call, &r);
        logf("op: network settings reset, view thread %d ret %d", vt, r);
        enter(vt == VT_RAN ? OpStatus::DONE : OpStatus::FAIL);
        return;
    }
    logf("op: %d confirmed, request ret %d", g_op.op, r);
    if (r < 0) enter(OpStatus::FAIL);
}

void opEnd(Engine *eng) {
    if (g_hostedView && !g_powerOff) {
        int r = -1;
        const int vt = callOnViewThread(eng, closeOnView, &eng, sizeof eng, &r);
        // Give the stock view time to leave before the gate looks at the funcMode again.
        for (int i = 0; i < 30 && !g_powerOff && eng->viewId(eng->topView()) != g_baseView; ++i) { usleep(100 * 1000); uicore::beat(); }
        logf("op: hosted view close vt %d ret %d, funcMode %d", vt, r, eng->currentFuncEventMode());
        g_hostedView = 0;
    }
    g_op.op = 0;
}

int takeOpRequest() { return __sync_lock_test_and_set(&g_request, 0); }
void requestOp(int op) { g_request = op; }

} // namespace a5kinproc
