#include "playback_ops.h"
#include "engine.h"
#include "resync.h"
#include "stock_ops.h"
#include "uicore/log.h"
#include <new>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

namespace a5kinproc {
using uicore::logf;
using uicore::MediaJob;
using uicore::MovieStatus;
using namespace uicore;

int galleryFocus(Engine *eng, int mode, int group, int item, bool prepAgain);     // actions_inproc.cpp

namespace {
enum : unsigned long {
    OFF_BoolParam_ctor = 0x2DBC54,        // libObj PrmBool(this, value)
    OFF_ContentList_ctor = 0x38C3DC,      // libObj PrmCntInfoList(this, group, item)
    OFF_View_requestModel = 0x392980      // libObj ViewBase::requestModel(this, tree node)
};
enum { ID_SINGLEPB = 0x7b, ID_ROTATE = 0x68, ID_MOVIEPB = 0x50 };
const char *const SINGLE = "@M0E9";                       // ModelScrollSinglePb

template <class F> F fn(unsigned long at) { return (F)(at | 1); }
long nowMs() { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000L + t.tv_nsec / 1000000; }
void pause100() { usleep(100 * 1000); uicore::beat(); }

// One typed parameter of a model request: 'i' number, 'b' Boolean, 'c' content (group, item).
struct Prm { char type; unsigned id; int a, b; };

int send(Engine *eng, const char *model, unsigned long cmd, const Prm *p = 0, int count = 0) {
    typedef void (*Life)(void *);
    typedef void (*Add)(void *, unsigned, void *);
    typedef void (*Num)(void *, int);
    typedef void (*Content)(void *, unsigned, unsigned);
    typedef int (*Request)(const char *, unsigned long, void *);
    const unsigned long lo = eng->libObj();
    void *list = ::operator new(8, std::nothrow);         // the event owns the list and its parameters
    if (!list) return -1;
    fn<Life>(lo + OFF_ParamList_ctor)(list);
    for (int i = 0; i < count; ++i) {
        void *v = ::operator new(p[i].type == 'c' ? 0x5C : 0x10, std::nothrow);
        if (!v) return -1;
        if (p[i].type == 'c') fn<Content>(lo + OFF_ContentList_ctor)(v, p[i].a, p[i].b);
        else if (p[i].type == 'b') fn<Num>(lo + OFF_BoolParam_ctor)(v, p[i].a);
        else fn<Num>(eng->vu() + OFF_IntParam_ctor)(v, p[i].a);
        fn<Add>(lo + OFF_ParamList_add)(list, p[i].id, v);
    }
    return fn<Request>(lo + OFF_requestModelExecute)(model, cmd, list);
}

struct Tree { Engine *eng; const char *node; };
int treeOnView(void *a) {
    Tree *t = (Tree *)a;
    typedef int (*Request)(void *, const char *);
    void *view = t->eng->topView();
    return view ? fn<Request>(t->eng->libObj() + OFF_View_requestModel)(view, t->node) : -2;
}
bool requestTree(Engine *eng, const char *node) {
    Tree t = { eng, node };
    int r = -1;
    return callOnViewThread(eng, treeOnView, &t, sizeof t, &r) == VT_RAN && r == 1;
}

// ---- the hidden playback view --------------------------------------------------------------------------
int g_base = -1;                                          // id of the view on top before ours
volatile int g_userMode = -1;                             // the user's View Mode, while a job has another one in use
volatile int g_restoring;
volatile int g_restores;

int topId(Engine *eng) { return eng->viewId(eng->topView()); }

bool hostSingle(Engine *eng, const PbFile &f) {
    if (g_hostedView) return false;
    while (g_restoring) pause100();
    const int stored = stockPlaybackViewMode(eng);
    if (g_userMode < 0) g_userMode = stored;
    int prep = -1;
    for (int i = 0; i < 4 && prep < 0; ++i) {             // the view thread can be busy with the last view
        if (i) for (int k = 0; k < 5; ++k) pause100();
        prep = browserPrepare(eng, logf, stockPlaybackViewMode(eng) == f.mode ? -1 : f.mode, uicore::beat);
    }
    if (prep < 0 || galleryFocus(eng, f.mode, f.group, f.item, prep == 0)) return false;
    g_base = topId(eng);
    g_hostedView = 1;
    __sync_synchronize();
    if (eng->openStockView("view/SINGLEPB") == 0) return true;
    g_hostedView = 0;
    return false;
}

int closeTop(void *p) {
    struct Call { Engine *eng; int id; } *c = (Call *)p;
    return topId(c->eng) == c->id && c->id != g_base ? c->eng->closeCurrentView() : 3;
}
void closeHosted(Engine *eng) {
    if (!g_hostedView) return;
    const long from = nowMs();
    int views = 0;
    for (int id; (id = topId(eng)) != g_base && nowMs() - from < 8000;) {
        struct { Engine *eng; int id; } call = { eng, id };
        int r = -1;
        if (callOnViewThread(eng, closeTop, &call, sizeof call, &r) == VT_RAN && r == 0) ++views;
        for (int i = 0; i < 25 && topId(eng) == id; ++i) pause100();
    }
    logf("playback: closed %d hidden view(s) in %ld ms, top %#x funcMode %d", views, nowMs() - from, topId(eng),
         eng->currentFuncEventMode());
    // Never leave a stock playback view without its cover.
    if (topId(eng) == g_base) g_hostedView = 0;
}

// ---- file changes --------------------------------------------------------------------------------------
enum { CHUNK = 100 };                                     // the most files stock takes in one selection
struct Edit {
    int edit;                                             // 0 = no job
    int *keys, count, done, failed;
    unsigned char *seen;                                  // 1 = in the present chunk, 2 = finished
    PbSource *source;
    PbFile chunk[CHUNK];
    int chunkCount, sent, tries, step;
    long since, limit;
    int state;
    int progress;                                         // most files the model has reported in this run
    int again;                                            // sessions that repeated missed files
} g_edit;
enum { S_NEXT, S_OPEN, S_TREE, S_BEGIN, S_MARK, S_RUN, S_CLOSE, S_END };
const int PATIENCE = 2000;                                // ms until an unanswered begin or selection is sent again

bool isPrint(int e) { return e == EDIT_PRINT || e == EDIT_UNPRINT; }
bool isProtect(int e) { return e == EDIT_PROTECT || e == EDIT_UNPROTECT; }
const char *treeOf(int e) { return isPrint(e) ? "@T145" : isProtect(e) ? "@T144" : "@T143"; }
const char *modelOf(int e) { return e == EDIT_ROTATE ? "@M014" : isPrint(e) ? "@M08F" : isProtect(e) ? "@M062" : "@M05F"; }

void go(int step, long limit) { g_edit.step = step; g_edit.since = nowMs(); g_edit.limit = limit; }

// Files of one kind for the next session. Indexes are read now, after the last session changed them.
bool nextChunk() {
    Edit &e = g_edit;
    e.chunkCount = 0;
    int mode = -1;
    const int most = e.edit == EDIT_ROTATE ? 1 : CHUNK;
    for (int i = 0; i < e.count && e.chunkCount < most; ++i) {
        PbFile f;
        if (e.seen[i]) continue;
        if (!e.source->locate(e.keys[i], &f)) { e.seen[i] = 2; ++e.done; ++e.failed; continue; }
        if (mode >= 0 && f.mode != mode) continue;
        mode = f.mode;
        e.seen[i] = 1;
        e.chunk[e.chunkCount++] = f;
        if ((i & 7) == 7) uicore::beat();
    }
    return e.chunkCount > 0;
}

bool chunkChanged() {
    for (int i = 0; i < g_edit.count; ++i)
        if (g_edit.seen[i] == 1 && !g_edit.source->changed(g_edit.keys[i], g_edit.edit)) return false;
    return true;
}

// Read the result from the card. Files that were missed get another session.
void finishChunk() {
    Edit &e = g_edit;
    bool missed = false;
    for (int i = 0; i < e.count; ++i) {
        if (e.seen[i] != 1) continue;
        const bool good = e.source->changed(e.keys[i], e.edit);
        if (!good && e.again < 3 && e.state == MediaJob::RUN && e.edit != EDIT_ROTATE) { e.seen[i] = 0; missed = true; continue; }
        e.seen[i] = 2;
        ++e.done;
        if (!good) ++e.failed;
    }
    if (missed) logf("playback: some files kept their state, once more");
    e.again = missed ? e.again + 1 : 0;
    e.chunkCount = 0;
}

int begin(Engine *eng) {
    const Prm del[] = { { 'i', 0x12016004, 0, 0 } };
    const Prm prot[] = { { 'i', 0x12037004, 0, 0 } };
    unsigned char imprint = 0;
    eng->storeByte(0x010708AD, &imprint);
    const Prm print[] = { { 'i', 0x105, 0, 0 }, { 'i', 0x114, 0, 0 }, { 'i', 0x115, imprint ? 0 : 1, 0 }, { 'b', 0x116, 1, 0 } };
    const int e = g_edit.edit;
    if (isPrint(e)) return send(eng, modelOf(e), 2, print, 4);
    if (isProtect(e)) return send(eng, modelOf(e), 2, prot, 1);
    return e == EDIT_DELETE ? send(eng, modelOf(e), 0xE, del, 1) : 0;
}
int mark(Engine *eng, const PbFile &f) {
    const int e = g_edit.edit;
    if (e == EDIT_ROTATE) {
        const Prm p[] = { { 'i', 0x101, 1, 0 }, { 'c', 0x109, f.group, f.item } };
        return send(eng, modelOf(e), 2, p, 2);
    }
    if (isPrint(e)) {
        const Prm p[] = { { 'c', 0x103, f.group, f.item }, { 'i', 0x106, 3, 0 }, { 'b', 0x10B, e == EDIT_PRINT, 0 } };
        return send(eng, modelOf(e), 3, p, 3);
    }
    if (isProtect(e)) {
        const Prm p[] = { { 'i', 0x12037005, 5, 0 }, { 'c', 0x12037007, f.group, f.item }, { 'b', 0x1203700D, e == EDIT_PROTECT, 0 } };
        return send(eng, modelOf(e), 3, p, 3);
    }
    const Prm p[] = { { 'i', 0x12016005, 5, 0 }, { 'c', 0x12016007, f.group, f.item } };
    return send(eng, modelOf(e), 3, p, 2);
}
bool ready(Engine *eng) {                                 // the tree is active and its model answers
    int v = 0;
    bool b = false;
    const int e = g_edit.edit;
    if (e == EDIT_ROTATE) return eng->readModelParam("@M014", 3, 0x107, &v) && v == 1;
    if (isPrint(e)) return eng->readModelParam("@M08F", 6, 0x10A, &v);
    if (isProtect(e)) return eng->readModelParam("@M062", 3, 0x1203700B, &v);
    return eng->readModelBool("@M05F", 7, 0x12016010, &b) || eng->readModelParam("@M05F", 3, 0x1201600B, &v);
}
// The session is open. Only the protect model says so; a selection sent too early is caught by marked().
bool begun(Engine *eng, long age) {
    int v = -1;
    const int e = g_edit.edit;
    if (isProtect(e)) return eng->readModelParam("@M062", 10, 0x12037014, &v) && v == 0;
    return age >= (isPrint(e) ? 800 : e == EDIT_DELETE ? 400 : 0);
}
// The model has taken the last selected file. The flag is cleared while it looks the file up.
bool marked(Engine *eng) {
    bool b = false;
    const int e = g_edit.edit;
    if (e == EDIT_ROTATE) return true;
    if (isProtect(e)) return eng->readModelBool("@M062", 7, 0x12037012, &b) && b;
    if (isPrint(e)) return eng->readModelBool("@M08F", 4, 0x10F, &b) && b;
    return eng->readModelBool("@M05F", 7, 0x12016010, &b) && b;
}
bool finished(Engine *eng) {
    const int e = g_edit.edit;
    int v = -1, busy = -1, all = 0;
    if (e == EDIT_ROTATE)
        return eng->readModelParam("@M014", 4, 0x10B, &busy) && busy == 0 && eng->readModelParam("@M014", 2, 0x106, &v) && v == 3;
    if (isPrint(e)) return eng->readModelParam("@M08F", 6, 0x10A, &v) && v == 0;
    const unsigned base = isProtect(e) ? 0x12037000 : 0x12016000;
    if (!eng->readModelParam(modelOf(e), 2, base + 9, &v) || !eng->readModelParam(modelOf(e), 2, base + 0xA, &all)) return false;
    if (v > g_edit.progress) { g_edit.progress = v; g_edit.since = nowMs(); }  // progress: the limit is for a job that stands still
    return eng->readModelParam(modelOf(e), 3, base + 0xB, &busy) && busy == 1 && v == all;
}

void stepEdit(Engine *eng) {
    Edit &e = g_edit;
    const long age = nowMs() - e.since;
    if (e.limit && age > e.limit) {
        logf("playback: edit %d stopped at step %d after %ld ms", e.edit, e.step, age);
        e.state = MediaJob::FAIL;
        go(S_CLOSE, 0);
    }
    switch (e.step) {
        case S_NEXT:
            if (!nextChunk()) { if (e.state == MediaJob::RUN) e.state = MediaJob::DONE; go(S_END, 0); break; }
            if (!hostSingle(eng, e.chunk[0])) { e.state = MediaJob::FAIL; finishChunk(); go(S_END, 0); break; }
            go(S_OPEN, 10000);
            break;
        case S_OPEN: {
            int kind = 0;
            if (topId(eng) != ID_SINGLEPB || age < 300 || !eng->readModelParam(SINGLE, 3329, 0x11FFFE24, &kind)) break;
            if (e.edit == EDIT_ROTATE) { if (eng->openStockView("view/ROTATE_IMAGE") == 0) go(S_TREE, 10000); }
            else if (requestTree(eng, treeOf(e.edit))) go(S_TREE, 8000);
            break;
        }
        case S_TREE:
            if (age < 200 || (e.edit == EDIT_ROTATE && topId(eng) != ID_ROTATE) || !ready(eng)) break;
            e.tries = 0;
            begin(eng);
            go(S_BEGIN, 12000);
            break;
        case S_BEGIN:
            if (!begun(eng, age)) {
                if (age > PATIENCE * (e.tries + 1)) { ++e.tries; begin(eng); }
                break;
            }
            e.sent = e.tries = 0;
            go(S_MARK, 0);
            break;
        case S_MARK:
            // One at a time: a model drops a request that comes while it looks up the file before. The wait
            // lets the request reach the model, which then clears the flag that marked() reads.
            if (e.sent && age < (isPrint(e.edit) ? 700 : 300)) break;
            if (e.sent && !marked(eng)) {
                if (age < PATIENCE) break;
                logf("playback: file %d of the selection was not taken", e.sent);
                if (++e.tries <= 3) --e.sent;             // send it again
            }
            if (e.sent < e.chunkCount) { mark(eng, e.chunk[e.sent++]); go(S_MARK, 0); break; }
            if (e.edit != EDIT_ROTATE) send(eng, modelOf(e.edit), 5);
            e.tries = 0;
            e.progress = -1;
            go(S_RUN, 20000);
            break;
        case S_RUN:
            if (age < 300 || !finished(eng)) {
                int done = -1;                            // -1 = the model has not begun: the request was dropped
                const bool idle = e.edit != EDIT_ROTATE &&
                    !(isPrint(e.edit) ? eng->readModelParam("@M08F", 6, 0x10A, &done) && done >= 0
                                      : eng->readModelParam(modelOf(e.edit), 2, isProtect(e.edit) ? 0x12037009 : 0x12016009, &done) && done >= 0);
                // A finished rotation can also have left its last state before it was read here.
                if (e.edit == EDIT_ROTATE && age > 4000 && chunkChanged()) { go(S_CLOSE, 0); break; }
                if (!idle || age < 2500) break;
                // Idle: the request was dropped, or the model finished and cleared its counters already.
                if (!chunkChanged()) {
                    if (e.tries < 3) {
                        logf("playback: execute again");
                        send(eng, modelOf(e.edit), 5);
                        const int tries = e.tries + 1;
                        go(S_RUN, 20000);
                        e.tries = tries;
                    }
                    break;
                }
            }
            if (e.edit == EDIT_DELETE) send(eng, modelOf(e.edit), 0xF);
            else if (isProtect(e.edit)) send(eng, modelOf(e.edit), 0xD);
            go(S_CLOSE, 0);
            break;
        case S_CLOSE:
            closeHosted(eng);
            finishChunk();
            go(e.state == MediaJob::RUN ? S_NEXT : S_END, 0);
            break;
    }
}

// ---- movie ---------------------------------------------------------------------------------------------
struct Movie { bool on; int step, state; long since; PbFile file; MovieStatus last; } g_movie;

void speed(Engine *eng, int mode, int level) {
    const Prm p[] = { { 'i', 0x11FFFE0D, mode, 0 }, { 'i', 0x11FFFE0E, level, 0 } };
    send(eng, SINGLE, 0xD08, p, 2);
}
bool movieTime(Engine *eng, int info, int *seconds, int *frames) {
    const unsigned ids[] = { 0x11FFFE2A, 0x11FFFE2B, 0x11FFFE2C, 0x11FFFE46 };
    int v[4];
    if (!eng->readModelParams(SINGLE, info, ids, v, 4) || v[0] < 0 || v[1] < 0 || v[2] < 0) return false;
    *seconds = v[0] * 3600 + v[1] * 60 + v[2];
    *frames = v[3];
    return true;
}

void *restoreMode(void *arg) {
    Engine *eng = (Engine *)arg;
    int r = 0;
    for (int i = 0; i < 20 && g_userMode >= 0; ++i) {
        if (stockPlaybackViewMode(eng) == g_userMode || (r = browserPrepare(eng, i ? 0 : logf, g_userMode)) == 1) break;
        usleep(500 * 1000);
    }
    logf("playback: View Mode %d put back (%d)", g_userMode, r);
    g_userMode = -1;
    __sync_fetch_and_add(&g_restores, 1);
    g_restoring = 0;
    return 0;
}
} // namespace

bool editBegin(Engine *eng, int edit, const int *keys, int count, PbSource *source) {
    Edit &e = g_edit;
    if (!eng || !eng->ok() || e.edit || g_movie.on || g_hostedView || count <= 0) return false;
    memset(&e, 0, sizeof e);
    e.keys = (int *)malloc(count * sizeof *keys);
    e.seen = (unsigned char *)calloc(count, 1);
    if (!e.keys || !e.seen) { free(e.keys); free(e.seen); return false; }
    memcpy(e.keys, keys, count * sizeof *keys);
    e.edit = edit;
    e.count = count;
    e.source = source;
    go(S_NEXT, 0);
    logf("playback: edit %d on %d file(s)", edit, count);
    return true;
}

void editStatus(Engine *eng, MediaJob *out) {
    Edit &e = g_edit;
    // The first call only answers, so that the progress box is on the panel before the view opens.
    static int first;
    if (e.edit && e.step == S_NEXT && !e.done && !first) first = 1;
    else { first = 0; if (e.edit && e.step != S_END) stepEdit(eng); }
    out->state = !e.edit ? (int)MediaJob::FAIL : e.step == S_END ? e.state : (int)MediaJob::RUN;
    int live = 0, total = 0;
    if (e.step == S_RUN && (e.edit == EDIT_DELETE || isProtect(e.edit)))
        eng->readModelParam(modelOf(e.edit), 2, (isProtect(e.edit) ? 0x12037000 : 0x12016000) + 9, &live);
    out->done = e.done + (live > 0 && live <= e.chunkCount ? live : 0);
    out->total = total = e.count;
    out->failed = e.failed + (e.step == S_END ? total - e.done : 0);
}

void editEnd(Engine *eng) {
    Edit &e = g_edit;
    if (!e.edit) return;
    closeHosted(eng);
    logf("playback: edit %d ended, %d of %d done, %d failed", e.edit, e.done, e.count, e.failed);
    free(e.keys);
    free(e.seen);
    memset(&e, 0, sizeof e);
    playbackClosed(eng);                                  // now, so that a menu opened next shows the user's mode
}

bool movieOpen(Engine *eng, const PbFile &file) {
    if (!eng || !eng->ok() || g_edit.edit || g_movie.on || g_hostedView) return false;
    memset(&g_movie, 0, sizeof g_movie);
    g_movie.on = true;
    g_movie.file = file;
    g_movie.state = MovieStatus::OPENING;
    g_movie.since = nowMs();
    return true;
}

void movieStatus(Engine *eng, MovieStatus *out) {
    Movie &m = g_movie;
    const long age = nowMs() - m.since;
    int v = 0, before = m.state;
    if (m.on && m.state != MovieStatus::ENDED && m.state != MovieStatus::FAIL) {
        const int id = topId(eng);
        if (m.step == 0) { m.step = 1; }                  // draw "opening" before the blocking part
        else if (m.step == 1) {
            if (hostSingle(eng, m.file)) { m.step = 2; m.since = nowMs(); }
            else m.state = MovieStatus::FAIL;
        } else if (m.step == 2) {                         // the first frame and the length are known
            if (id == ID_SINGLEPB && age > 400 && movieTime(eng, 3354, &m.last.totalSec, &m.last.total) && m.last.total > 0 &&
                eng->openStockView("view/MOVIEPB") == 0) { m.step = 3; m.since = nowMs(); }
            else if (age > 12000) m.state = MovieStatus::FAIL;
        } else if (m.step == 3) {
            if (id == ID_MOVIEPB && movieTime(eng, 3352, &m.last.posSec, &m.last.pos) && m.last.pos >= 0) {
                m.step = 4; m.state = MovieStatus::PLAY; m.since = nowMs();
            }
            else if (age > 10000) m.state = MovieStatus::FAIL;
        } else {
            movieTime(eng, 3352, &m.last.posSec, &m.last.pos);
            if (eng->readModelParam(SINGLE, 3344, 0x11FFFE4A, &v) && (v == -2 || v == -4)) {     // -1 = not known yet
                 logf("playback: movie error %d", v); m.state = MovieStatus::FAIL; }
            else if (id != ID_MOVIEPB) m.state = MovieStatus::ENDED;
            else if (age > 300 && eng->readModelParam(SINGLE, 3356, 0x11FFFE47, &v) && v >= 0)
                m.state = v == 0 ? MovieStatus::PLAY : v == 2 ? MovieStatus::FAST : v == 3 ? MovieStatus::REVERSE : MovieStatus::PAUSE;
        }
    }
    if (before != m.state) logf("playback: movie state %d -> %d at %d/%d", before, m.state, m.last.pos, m.last.total);
    *out = m.last;
    out->state = m.on ? m.state : (int)MovieStatus::FAIL;
}

void movieCommand(Engine *eng, int command) {
    static const int map[][3] = {                         // speed mode, level, state
        { 0, 0, MovieStatus::PLAY }, { 1, 0, MovieStatus::PAUSE }, { 2, 4, MovieStatus::FAST },
        { 3, 4, MovieStatus::REVERSE }, { 8, 0, MovieStatus::PAUSE }, { 9, 0, MovieStatus::PAUSE } };
    if (!g_movie.on || g_movie.step != 4 || command < 0 || command > 5) return;
    speed(eng, map[command][0], map[command][1]);
    g_movie.state = map[command][2];
    g_movie.since = nowMs();
}

void movieClose(Engine *eng) {
    if (!g_movie.on) return;
    closeHosted(eng);
    g_movie.on = false;
    playbackClosed(eng);
}

int playbackPref(Engine *eng, int which) {
    if (!eng || !eng->ok()) return -1;
    unsigned char b = 0;
    switch (which) {
        case PREF_VIEW_MODE: return g_userMode >= 0 ? g_userMode : stockPlaybackViewMode(eng);
        case PREF_INDEX_COUNT: return !eng->storeByte(0x01070042, &b) ? -1 : b == 1 ? 30 : 12;
        case PREF_SLIDE_SECONDS: return eng->storeByte(0x01070022, &b) ? b : -1;
        case PREF_SLIDE_REPEAT: return eng->storeByte(0x01070023, &b) ? b == 0xFE : -1;
        case PREF_PRINT_DATE: return eng->storeByte(0x010708AD, &b) ? b != 0 : -1;
    }
    return -1;
}

void setPlaybackPref(Engine *eng, int which, int value) {
    if (!eng || !eng->ok()) return;
    bool ok = false;
    switch (which) {
        case PREF_VIEW_MODE: {
            while (g_restoring) pause100();
            int r = 1;
            if (value != stockPlaybackViewMode(eng))
                for (int i = 0; i < 4 && (r = browserPrepare(eng, logf, value, uicore::beat)) == -2; ++i) pause100();
            ok = stockPlaybackViewMode(eng) == value;
            g_userMode = -1;
            break;
        }
        case PREF_INDEX_COUNT: ok = eng->settingWrite(0x01070042, value == 30 ? 1 : 2); break;
        case PREF_SLIDE_SECONDS: ok = eng->settingWrite(0x01070022, value); break;
        case PREF_SLIDE_REPEAT: ok = eng->settingWrite(0x01070023, value ? 0xFE : 0xFF); break;
        case PREF_PRINT_DATE: ok = eng->settingWrite(0x010708AD, value != 0); break;
    }
    logf("playback: setting %d = %d -> %s", which, value, ok ? "ok" : "refused");
}

int playbackRestores() { return __sync_fetch_and_add(&g_restores, 0); }

void playbackClosed(Engine *eng) {
    if (g_userMode < 0 || g_restoring) return;
    if (stockPlaybackViewMode(eng) == g_userMode) { g_userMode = -1; return; }
    g_restoring = 1;
    pthread_t t;
    if (pthread_create(&t, 0, restoreMode, eng) == 0) pthread_detach(t);
    else g_restoring = 0;
}

} // namespace a5kinproc
