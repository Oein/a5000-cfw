#include "wifi_files.h"
#include "stock_ops.h"
#include "cautions.h"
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
volatile int g_liveFramesOn = 0;
volatile int g_powerOff = 0;                    // the camera powers off: stock closes its own views, nobody may wait

namespace {
enum { ID_CREDENTIAL = 0x013E0006, ID_CREDENTIAL_SET = 0x013E0007, CREDENTIAL = 200 };
unsigned char g_credential[CREDENTIAL];     // the phone's SSID and password before the reset
bool g_hadCredential;
bool readStore(Engine *eng, int id, void *out) {
    return ((int (*)(int, void *))((eng->libObj() + 0x345A5A) | 1))(id, out) == 0;
}
enum { G_FORMAT = 145, G_REPAIR = 152, G_MEDIA = 153, G_VERSION = 154, G_MAC = 161, G_SSID = 165, G_NETWORK = 166,
       G_FOLDER = 148, G_NEW_FOLDER = 150 };
enum : unsigned long { OFF_Bkup_Reset = 0x34599C, OFF_RecoverFactory = 0x38E558 };
enum { CARD = 1, MEDIA_KEY = 0x12000001 };
const char *const REPAIR = "@M05E";
const char *const FORMAT = "@M017";
const char *const WIFI = "model/WIFI_INFO";
const char *const FILES = "@M07F";
const char *const PICK_FOLDER = "@M01D";
const char *const NEW_FOLDER = "@M01B";
const char *const SHOOT = "@M00B";

struct Op {
    int op, state, percent, seconds, step;
    bool usable;                                        // the folder shown can be chosen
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
    if (eng->viewId(eng->topView()) == g_baseView) return 3;     // already gone
    if (eng->currentFuncEventMode() == 0) return 4;              // power-off took the views down: the top one is not ours
    return eng->closeCurrentView();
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

// The folder the stock model stands on. False while it is not loaded.
bool folderRead(Engine *eng) {
    int ready = -1, number_ = 0, flag[3] = { 0, 0, 0 };
    char name[24] = "";
    if (!number(eng, PICK_FOLDER, 0, 0x100, &ready) || ready != 2) return false;
    if (!number(eng, PICK_FOLDER, 2, 0x103, &g_op.seconds) || !number(eng, PICK_FOLDER, 3, 0x104, &g_op.percent)) return false;
    number(eng, PICK_FOLDER, 3, 0x105, &number_);
    eng->modelString(PICK_FOLDER, 3, 0x106, name, sizeof name);
    for (int i = 0; i < 3; ++i) number(eng, PICK_FOLDER, 3, 0x10E + i, &flag[i]);
    g_op.usable = !flag[0] && !flag[1] && !flag[2];
    const int n = snprintf(g_op.text, sizeof g_op.text, "%s", name[0] ? name : "--");
    if (!g_op.usable) snprintf(g_op.text + n, sizeof g_op.text - n, "  (선택할 수 없음)");
    return true;
}

int factoryReset(void *p) {
    struct Call { Engine *eng; } *c = (Call *)p;
    typedef int (*Reset)(int);
    typedef int (*Recover)(void *);
    Engine *eng = c->eng;
    const Reset reset = (Reset)((eng->libObj() + OFF_Bkup_Reset) | 1);
    unsigned char b = 0, usb = 0;
    // The factory USB Connection is Auto. A card session starts only with MTP (3) or PC Remote (4), so it keeps its own.
    const bool keepUsb = access("/proc/a5k_emunand", F_OK) == 0 && eng->storeByte(0x0107001F, &usb) && (usb == 3 || usb == 4);
    // viewUnified6 sub_10FF8, in the stock order.
    if (eng->storeByte(0x0107092F, &b)) eng->settingWrite(0x01070076, b);
    eng->modelExec0("model/INDIV_RECOGNITION_EDIT", 5);
    if (eng->storeByte(0x0107092E, &b)) eng->settingWrite(0x01070040, b);
    eng->modelExec0("model/CLOCK", 0xB);
    reset(3);
    if (eng->storeByte(0x010709ED, &b) && b == 1) ((Recover)((eng->libObj() + OFF_RecoverFactory) | 1))(0);
    reset(0);
    if (keepUsb && !eng->settingWrite(0x0107001F, usb)) logf("op: USB Connection %d not kept after the reset", usb);
    return eng->modelExec0("model/AIRPLANE", 3);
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
            // At start the camera can open its shooting view over the repair view: open that once more. A view with
            // nothing to repair, or whose question was declined before, closes by itself.
            if (!a && age > 3000 && g_op.op == OP_REPAIR_AUTO && funcModeIsShooting(eng->currentFuncEventMode())) {
                logf("op: the repair view closed by itself (%d)", g_op.step);
                if (g_op.step == 0 && host(eng, "view/AUTOREPAIR", 1)) enter(OpStatus::PREP, 1);
                else enter(OpStatus::GONE);
                return;
            }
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
        else if (g_op.op == G_FOLDER && age >= 800 && folderRead(eng)) enter(OpStatus::PICK);
        else if (g_op.op == OP_CUSTOM_WB) {
            int on = 0;
            if (age >= 800 && number(eng, SHOOT, 104, 0x2DE, &on) && on == 1) enter(OpStatus::ASK);
        }
        if (g_op.state == OpStatus::PREP && nowMs() - g_op.since > 15000) enter(OpStatus::FAIL);
        return;
    }
    if (g_op.state == OpStatus::PICK) { folderRead(eng); return; }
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
    } else if (g_op.op == G_FOLDER) {
        int result = -1;
        if (age >= 300 && number(eng, PICK_FOLDER, 1, 0x101, &result) && (result == 2 || result == 4)) enter(result == 2 ? OpStatus::DONE : OpStatus::FAIL);
        else if (age >= 300 && eng->viewId(eng->topView()) == g_baseView) enter(OpStatus::DONE);   // it leaves by itself when the folder is set
        else if (age > 15000) enter(OpStatus::FAIL);
    } else if (g_op.op == G_NEW_FOLDER) {               // the hosted view asks for the folder by itself
        int result = 2;
        if (age >= 800 && number(eng, NEW_FOLDER, 1, 0x101, &result) && result <= 1) {
            if (result == 0) eng->modelString(NEW_FOLDER, 1, 0x103, g_op.text, sizeof g_op.text);
            enter(result == 0 ? OpStatus::DONE : OpStatus::FAIL);
        } else if (age > 15000) enter(OpStatus::FAIL);
    } else if (g_op.op == OP_CUSTOM_WB) {
        int done = 0, kelvin = 0, filter = 0;
        const bool flag = number(eng, SHOOT, 22, 0x151, &done);
        if (g_op.step == 0 && flag && !done) enter(OpStatus::RUN, 2);     // the flag still shows the previous capture at first
        else if (g_op.step == 2 && flag && done) {
            bool inRange = false;
            eng->readModelBool(SHOOT, 21, 0x14E, &inRange);
            if (!number(eng, SHOOT, 21, 0x150, &kelvin) || !number(eng, SHOOT, 21, 0x14F, &filter)) { enter(OpStatus::FAIL); return; }
            const int n = snprintf(g_op.text, sizeof g_op.text, "%dK", kelvin * 100);
            if (filter) snprintf(g_op.text + n, sizeof g_op.text - n, "  %c%d", filter > 0 ? 'M' : 'G', filter > 0 ? filter : -filter);
            logf("op: custom white balance %s, in range %d", g_op.text, inRange);
            if (!inRange) snprintf(g_op.text + strlen(g_op.text), sizeof g_op.text - strlen(g_op.text), "  범위를 벗어난 값입니다");
            enter(OpStatus::ASK, 1);                    // stock warns too and still registers the value
        } else if (g_op.step == 1 && age >= 600 && number(eng, SHOOT, 23, 0x152, &done) && done) {
            const int use[] = { 0x136, 11, 0x139, 0, 0x13C, 0 };
            eng->settingWrite(0x01070685, 0);
            eng->settingWrite(0x01070686, 0);
            enter(eng->modelSetN("model/CAMERA", 18, use, 3) < 0 ? OpStatus::FAIL : OpStatus::DONE);
        } else if (age > 45000) enter(OpStatus::FAIL);         // a long shutter time delays the capture
    } else if (g_op.op == OP_RESET_CAMERA) {            // the hosted view resets, then opens the mode view and leaves
        const int top = eng->viewId(eng->topView());
        if (g_op.step == 0 && top != g_baseView) enter(OpStatus::RUN, 1);
        else if (g_op.step == 1 && age >= 3000 && top == g_baseView) enter(OpStatus::DONE);
        else if (age > 20000) enter(OpStatus::FAIL);
    } else if (g_op.op == OP_RESET_ALL) {
        if (g_op.step == 0 && age >= 2000) {            // stock shows its message for two seconds, then restarts
            // Stock asks for a cold off (0x106 = 3). A card session ends through the suspend the lever uses.
            const int restart[] = { 0x105, 13, 0x106, 2, 0x107, 1 };
            const int r = eng->modelSetN("@M001", 2, restart, 3);
            logf("op: setting reset done, restart requested %d", r);
            enter(r < 0 ? OpStatus::FAIL : OpStatus::RUN, 1);
        }
    } else if (g_op.op == G_SSID) {
        // The stored value decides: the model's result was 0 after a request that changed nothing. A camera that
        // never made a password has none to replace; it makes one when it first needs it.
        unsigned char now[CREDENTIAL];
        if (age >= 500 && (!g_hadCredential || (readStore(eng, ID_CREDENTIAL, now) && memcmp(now, g_credential, CREDENTIAL)))) enter(OpStatus::DONE);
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
        case G_SSID: case G_NETWORK: case G_NEW_FOLDER: case OP_RESET_CAMERA: enter(OpStatus::ASK); break;
        case OP_RESET_ALL: if (!host(eng, "view/SETTING_RESET", 0)) return false; enter(OpStatus::ASK); break;
        case G_FOLDER: if (!host(eng, "view/SELECT_FOLDER", 0)) return false; break;
        case OP_CUSTOM_WB: {                            // with the stock view up the captured frame opens no review
            if (!host(eng, "view/CUSTOM_WB", 0)) return false;
            const int on[] = { 0x2DE, 1 };
            if (eng->modelSetN(SHOOT, 97, on, 1) < 0) return false;
            break;
        }
        case G_REPAIR: if (!host(eng, "view/MANUALREPAIR", 0)) return false; break;
        case OP_REPAIR_AUTO:
            if (adoptRepairView(eng, &g_baseView)) g_hostedView = 1;
            else if (!host(eng, "view/AUTOREPAIR", 1)) return false; break;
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
    if (!g_op.op || (g_op.state != OpStatus::ASK && g_op.state != OpStatus::PICK)) return;
    if (!yes) {
        if (isRepair(g_op.op)) {                        // the stock decline, so the card is not offered again
            const int again[] = { MEDIA_KEY, CARD, 0x4E, g_op.op == G_REPAIR ? 2 : 1 };
            eng->modelExec0(REPAIR, 6);
            if (g_op.op == OP_REPAIR_AUTO) eng->modelSetN("@M00A", 4, again, 2);
        }
        return;
    }
    if (g_op.op == G_FOLDER && !g_op.usable) return;
    if (g_op.op == G_FOLDER) g_op.percent = g_op.seconds = -1;
    enter(OpStatus::RUN, g_op.op == OP_CUSTOM_WB ? g_op.step : 0);
    int r = 0;
    if (isRepair(g_op.op)) {                            // the automatic view has made the estimate already
        int status = -1;
        if (number(eng, REPAIR, 2, 0x104, &status) && status == 7) { startRepair(eng); return; }
        r = eng->modelExec0(REPAIR, 2);
    }
    else if (g_op.op == G_FORMAT) r = eng->modelExec0(FORMAT, 3);
    else if (g_op.op == G_SSID) {
        unsigned char set = 0;
        wifiFilesPrepare();                             // the service takes the current one from its file
        g_hadCredential = readStore(eng, ID_CREDENTIAL_SET, &set) && set && readStore(eng, ID_CREDENTIAL, g_credential);
        r = eng->modelSet1(WIFI, 3, 0x10A, 5);
    }
    else if (g_op.op == G_NETWORK) {
        struct { Engine *eng; int kind; } call = { eng, 3 };
        const int vt = callOnViewThread(eng, resetGroup, &call, sizeof call, &r);
        if (vt == VT_RAN) wifiFilesReset();
        logf("op: network settings reset, view thread %d ret %d", vt, r);
        enter(vt == VT_RAN ? OpStatus::DONE : OpStatus::FAIL);
        return;
    }
    else if (g_op.op == G_FOLDER) r = eng->modelExec0(PICK_FOLDER, 3);
    else if (g_op.op == G_NEW_FOLDER) r = host(eng, "view/CREATE_FOLDER", 0) ? 0 : -1;
    else if (g_op.op == OP_CUSTOM_WB) {
        const int capture[] = { 0x14C | Engine::AS_BOOL, 1, 0x14B | Engine::AS_BOOL, 1 }, save[] = { 0x14D, 11 };
        r = g_op.step == 1 ? eng->modelSetN(SHOOT, 21, save, 1) : eng->modelSetN(SHOOT, 20, capture, 2);
    } else if (g_op.op == OP_RESET_CAMERA) r = host(eng, "view/REC_CUSTOM_RESET", 1) ? 0 : -1;
    else if (g_op.op == OP_RESET_ALL) {
        const int vt = callOnViewThread(eng, factoryReset, &eng, sizeof eng, &r);
        logf("op: factory reset, view thread %d ret %d", vt, r);
        if (vt != VT_RAN) r = -1;
    }
    logf("op: %d confirmed, request ret %d", g_op.op, r);
    if (r < 0) enter(OpStatus::FAIL);
}

void opStep(Engine *eng, int dir) {
    if (g_op.op == G_FOLDER && g_op.state == OpStatus::PICK) eng->modelExec0(PICK_FOLDER, dir > 0 ? 4 : 5);
}

void opEnd(Engine *eng) {
    if (g_op.op == OP_CUSTOM_WB) {
        const int off[] = { 0x2DE, 0 };
        eng->modelSetN(SHOOT, 97, off, 1);
    }
    hostClose(eng);
    g_op.op = 0;
}

bool hostOpen(Engine *eng, const char *view, int boot) { return !g_op.op && !g_hostedView && host(eng, view, boot); }
bool hostGone(Engine *eng) { return g_hostedView && eng->viewId(eng->topView()) == g_baseView; }
void hostCloseTo(Engine *eng, int baseView) {
    const int base = g_baseView;
    g_baseView = baseView;
    int r = -1;
    const int vt = callOnViewThread(eng, closeOnView, &eng, sizeof eng, &r);
    // Give the stock view time to leave before the gate looks at the funcMode again. FuncMode 0 for 0.5 s is power-off:
    // the previous view does not come back, and the terminal stop waits for this thread.
    for (int i = 0, off = 0; i < 30 && !g_powerOff && r != 4 && off < 5 && eng->viewId(eng->topView()) != g_baseView; ++i) {
        usleep(100 * 1000);
        uicore::beat();
        off = eng->currentFuncEventMode() == 0 ? off + 1 : 0;
    }
    logf("op: hosted view close vt %d ret %d, funcMode %d", vt, r, eng->currentFuncEventMode());
    g_baseView = base;
    g_liveFramesOn = 1;
}
void hostClose(Engine *eng) {
    if (!g_hostedView || g_powerOff) return;
    hostCloseTo(eng, g_baseView);
    g_hostedView = 0;
}

int takeOpRequest() { return __sync_lock_test_and_set(&g_request, 0); }
void requestOp(int op) { g_request = op; }

} // namespace a5kinproc
