// The first clock setup without the stock wizard. The stock view sends model/CLOCK (@M018) the home area (cmd 5) and
// then everything at once (cmd 2); leaving it sends cmd 3, which stores the camera's default date (menu/0003,
// emulator/RE_RTC s11). These commands need the model in one of its unset states.
#include "cautions.h"
#include "engine.h"
#include "uicore/log.h"
#include <stdlib.h>
#include <unistd.h>

namespace a5kinproc {
namespace {
const char *const CLOCK = "@M018";
enum : unsigned long { OFF_BoolParam_ctor = 0x2DBC54 };
volatile bool g_asked;

struct Param { unsigned id; int value; bool flag; };

int send(Engine *eng, unsigned long cmd, const Param *p, int count) {
    typedef void (*ListNew)(void *);
    typedef void (*ParamNew)(void *, int);
    typedef void (*Add)(void *, unsigned long, void *);
    typedef int (*Execute)(const char *, unsigned long, void *);
    void *list = malloc(8);                 // the request owns the list and its parameters
    if (!list) return -1;
    ((ListNew)((eng->libObj() + OFF_ParamList_ctor) | 1))(list);
    for (int i = 0; i < count; ++i) {
        void *param = malloc(0x10);
        if (!param) return -1;
        ((ParamNew)((p[i].flag ? eng->libObj() + OFF_BoolParam_ctor : eng->vu() + OFF_IntParam_ctor) | 1))(param, p[i].value);
        ((Add)((eng->libObj() + OFF_ParamList_add) | 1))(list, p[i].id, param);
    }
    return ((Execute)((eng->libObj() + OFF_requestModelExecute) | 1))(CLOCK, cmd, list);
}

bool readDate(Engine *eng, int t[6]) {
    static const unsigned ids[] = { 0x101, 0x102, 0x103, 0x104, 0x105, 0x106 };
    return eng->readModelParams(CLOCK, 0, ids, t, 6) == 6;
}
} // namespace

void askClock() {
    if (!g_asked) uicore::logf("clock: the camera waits for its clock");
    g_asked = true;
}

bool clockAsked(Engine *eng, uicore::ClockStart *out) {
    if (!g_asked) return false;
    int t[6] = { 2026, 1, 1, 0, 0, 0 };
    readDate(eng, t);
    out->year = t[0]; out->month = t[1]; out->day = t[2]; out->hour = t[3]; out->minute = t[4];
    out->offset = 540;
    out->summer = false;
    return true;
}

bool setClock(Engine *eng, const uicore::ClockStart *v) {
    if (!v) {
        g_asked = false;
        uicore::logf("clock: setup left, default date kept, rc %d", send(eng, 3, 0, 0));
        return true;
    }
    const Param home[] = { { 0x107, 0, false } };
    const Param all[] = {
        { 0x101, v->year, false }, { 0x102, v->month, false }, { 0x103, v->day, false }, { 0x104, v->hour, false },
        { 0x105, v->minute, false }, { 0x106, 0, false }, { 0x108, v->offset, false }, { 0x109, v->summer, true },
    };
    bool sent = send(eng, 5, home, 1) >= 0 && send(eng, 2, all, sizeof all / sizeof all[0]) >= 0, same = false;
    for (int i = 0; sent && !same && i < 30; ++i) {
        int t[6];
        usleep(100 * 1000);
        uicore::beat();
        same = readDate(eng, t) && t[0] == v->year && t[1] == v->month && t[2] == v->day && t[3] == v->hour &&
               t[4] - v->minute >= 0 && t[4] - v->minute <= 1;
    }
    uicore::logf("clock: %04d-%02d-%02d %02d:%02d zone %d summer %d -> %s", v->year, v->month, v->day, v->hour, v->minute,
                 v->offset, v->summer, same ? "read back" : "not read back");
    if (same) g_asked = false;
    return same;
}
} // namespace a5kinproc
