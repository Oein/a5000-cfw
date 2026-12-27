// Face registration behind our own screen (docs/RE/menu/0022). ViewIndividualRecognition stays open behind our
// picture because it owns the models; ViewIRShooting is opened over it for one capture. The shutter button always
// reaches the stock view on top, so focusing and taking the picture are its own work.
#include "stock_ops.h"
#include "engine.h"
#include "uicore/log.h"
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

namespace a5kinproc {
using uicore::logf;
using namespace uicore;

namespace {
const char *const LIST = "@M0D6";       // model/INDIV_RECOGNITION
const char *const CAPTURE = "@M0D7";    // model/INDIV_RECOGNITION_CAP
const char *const EDIT = "@M0D8";       // model/INDIV_RECOGNITION_EDIT
enum { FACE_ROW = 0x01380000, PICTURE_AT = 6688, PICTURE_BYTES = FACE_SIZE * FACE_SIZE * 2 };

int g_listView = -1;                    // id of the hosted list view, -1 = not up yet
bool g_capture, g_captureUp;
int g_answer;                           // 0 none, 1 save sent, 2 discard sent
long g_since;

long nowMs() { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000L + t.tv_nsec / 1000000; }

FaceState captureState(Engine *eng) {
    int status = 0, saved = 0;
    if (!g_captureUp) {
        if (eng->viewId(eng->topView()) != g_listView && eng->readModelParam(CAPTURE, 3, 0x111, &status)) g_captureUp = true;
        else return nowMs() - g_since > 10000 ? FACE_FAILED : FACE_OPENING;
    }
    if (!eng->readModelParam(CAPTURE, 3, 0x111, &status))        // power-off takes the model away: not a failure
        return eng->currentFuncEventMode() == 0 ? FACE_FRAMING : FACE_FAILED;
    if (g_answer == 1) {
        if (eng->readModelParam(CAPTURE, 4, 0x112, &saved) && saved == 1) return FACE_SAVED;
        return saved == 2 || nowMs() - g_since > 15000 ? FACE_FAILED : FACE_WORKING;
    }
    if (g_answer == 2) {                // the model shows the answered picture a little longer
        if (status == 5 && nowMs() - g_since < 5000) return FACE_WORKING;
        g_answer = 0;
    }
    return status == 5 ? FACE_FOUND : status == 6 ? FACE_MISSING : status == 3 || status == 4 ? FACE_WORKING : FACE_FRAMING;
}
} // namespace

bool faceOpen(Engine *eng) {
    if (!eng || !eng->ok()) return false;
    const short off = 2;                // execProc of the menu row does these two first
    if (!eng->backupWriteMenu(0x01070774, &off) || eng->modelSet1("@M00B", 99, 0x2E3, 2) < 0) return false;
    g_listView = -1;
    g_capture = false;
    g_since = nowMs();
    return hostOpen(eng, "@V03F", 0);
}

void faceClose(Engine *eng) {
    if (g_capture) faceCapture(eng, false);
    hostClose(eng);
    g_listView = -1;
}

FaceState faceState(Engine *eng) {
    if (!eng || !eng->ok() || !g_hostedView) return FACE_FAILED;
    static int last = -1;
    FaceState s;
    if (g_listView >= 0 && hostGone(eng)) s = FACE_GONE;
    else if (g_capture) s = captureState(eng);
    else if (g_listView >= 0) s = FACE_READY;
    else {
        int count = 0, edit = 0;
        const long age = nowMs() - g_since;
        if (age >= 500 && eng->readModelParam(LIST, 1, 0x101, &count) && eng->readModelParam(EDIT, 1, 0x102, &edit)) {
            g_listView = eng->viewId(eng->topView());
            logf("face: list view %d ready after %ld ms, %d faces", g_listView, age, count);
            s = FACE_READY;
        } else s = age > 8000 ? FACE_FAILED : FACE_OPENING;
    }
    if (s != last) logf("face: state %d -> %d", last, s);
    last = s;
    return s;
}

// Backup row: count, 3 bytes, the picture of each place, then 4 bytes per picture.
bool faceList(Engine *eng, FaceList *out) {
    unsigned char row[64] = {};
    if (!eng || !eng->backupRead(FACE_ROW, row) || row[0] > FACES) return false;
    out->count = row[0];
    unsigned seen = 0;
    for (int i = 0; i < FACES; ++i) {
        out->id[i] = row[4 + i];
        if (i >= out->count) continue;
        if (out->id[i] >= FACES || seen >> out->id[i] & 1) return false;
        seen |= 1u << out->id[i];
    }
    return true;
}

bool facePicture(int id, unsigned char *yuv) {
    char path[32];
    snprintf(path, sizeof path, "/setting/facerec%d.bin", id);
    const int fd = open(path, O_RDONLY);
    if (fd < 0) return false;
    const bool ok = pread(fd, yuv, PICTURE_BYTES, PICTURE_AT) == PICTURE_BYTES;
    close(fd);
    return ok;
}

bool faceEdit(Engine *eng, int what, int place, int before) {
    FaceList was, want, now;
    if (!eng || g_capture || g_listView < 0 || !faceList(eng, &was)) return false;
    want = was;
    int selector, sent;
    if (what == CameraControl::FACE_MOVE) {
        if (place < 0 || place >= was.count || before < 0 || before > was.count) return false;
        if (before == place || before == place + 1) return true;
        const int to = before > place ? before - 1 : before, step = to > place ? 1 : -1;
        for (int i = place; i != to; i += step) want.id[i] = was.id[i + step];
        want.id[to] = was.id[place];
        const int in[] = { 0x104, place, 0x105, before };
        selector = 1;
        sent = eng->modelSetN(EDIT, 3, in, 2);
    } else if (what == CameraControl::FACE_DELETE) {
        if (place < 0 || place >= was.count) return false;
        for (int i = place; i + 1 < was.count; ++i) want.id[i] = was.id[i + 1];
        --want.count;
        selector = 2;
        sent = eng->modelSet1(EDIT, 4, 0x103, place);
    } else {
        want.count = 0;
        selector = 3;
        sent = eng->modelExec0(EDIT, 5);
    }
    int result = -1;
    bool same = false;
    for (int i = 0; sent >= 0 && !same && i < 100; ++i) {
        usleep(100 * 1000);
        uicore::beat();
        eng->readModelParam(EDIT, selector, 0x102, &result);
        same = result == 3 && faceList(eng, &now) && now.count == want.count && !memcmp(now.id, want.id, want.count);
        if (result == 4 && i > 5) break;
    }
    logf("face: edit %d place %d before %d -> request %d result %d, %s", what, place, before, sent, result, same ? "read back" : "not read back");
    return same;
}

bool faceCapture(Engine *eng, bool on) {
    if (!eng || !g_hostedView) return false;
    if (on) {
        int blocked = 0;                // the condition that greys the stock row
        if (g_capture || g_listView < 0 || (eng->readModelParamIn("@M096", 1, 0x101, 934, 0x103, &blocked) && blocked == 200)) return false;
        g_captureUp = false;
        g_answer = 0;
        g_since = nowMs();
        g_capture = eng->openStockView("@V041", 0) == 0;
        return g_capture;
    }
    if (!g_capture) return true;
    if (!hostGone(eng)) hostCloseTo(eng, g_listView);
    g_capture = false;
    return true;
}

void faceAnswer(Engine *eng, bool save) {
    if (!eng || !g_capture || !g_captureUp) return;
    const int r = eng->modelExec0(CAPTURE, save ? 5 : 6);
    g_answer = save ? 1 : 2;
    g_since = nowMs();
    logf("face: %s requested %d", save ? "save" : "discard", r);
}

} // namespace a5kinproc
