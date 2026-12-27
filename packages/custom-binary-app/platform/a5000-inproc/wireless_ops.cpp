#include "wireless_ops.h"
#include "engine.h"
#include "resync.h"
#include "stock_ops.h"
#include "wifi_files.h"
#include "uicore/log.h"
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

namespace a5kinproc {
using uicore::AccessPoint;
using uicore::Wireless;
using uicore::logf;

namespace {
const char *const SETTING = "model/WIFI_SETTING";
const char *const INFO = "model/WIFI_INFO";
enum { BOOT_DEVICE_NAME = 3 };      // the page of view/ACCESS_POINT that sends nothing by itself
enum { MAX_AP = 32, AP_BYTES = 172 };
enum : unsigned long { OFF_PrmNumber = 0x2DA97C, OFF_PrmBool = 0x2DBC54, OFF_PrmString = 0x2DD12C,
                       OFF_getStruct = 0x2DBD00, OFF_structData = 0x2DBCF8 };
enum { CMD_SCAN = 2, CMD_DELETE = 4, CMD_CONNECT = 5, CMD_CONNECT_NEW = 6, CMD_DISCONNECT = 7, CMD_WPS = 8,
       CMD_WPS_CANCEL = 9, CMD_UPDATE = 10, CMD_SAVE = 11 };
enum { P_HANDLE = 0x101, P_AP = 0x102, P_IP = 0x169, P_AUTO_IP = 0x16A, P_PRIORITY = 0x16B, P_SECURITY = 0x16F,
       P_SSID = 0x170, P_MASK = 0x171, P_KEY = 0x173, P_WPS_KIND = 0x174, P_GATEWAY = 0x17A };

long nowMs() { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000L + t.tv_nsec / 1000000; }

// A request with typed parameters. The event owns the list after send().
class Request {
public:
    explicit Request(Engine *eng) : eng_(eng), list_(::operator new(8)) { ((One)(eng->libObj() + OFF_ParamList_ctor + 1))(list_); }
    Request &number(unsigned id, int v)          { return add(id, OFF_PrmNumber, (void *)(long)v); }
    Request &flag(unsigned id, bool v)           { return add(id, OFF_PrmBool, (void *)(long)v); }
    Request &text(unsigned id, const char *s)    { return add(id, OFF_PrmString, (void *)s); }
    int send(const char *model, unsigned long cmd) {
        return ((int (*)(const char *, unsigned long, void *))((eng_->libObj() + OFF_requestModelExecute) | 1))(model, cmd, list_);
    }
private:
    typedef void *(*One)(void *);
    Request &add(unsigned id, unsigned long ctor, void *v) {
        void *p = ::operator new(0x14);
        ((void *(*)(void *, void *))((eng_->libObj() + ctor) | 1))(p, v);
        ((void (*)(void *, unsigned long, void *))((eng_->libObj() + OFF_ParamList_add) | 1))(list_, id, p);
        return *this;
    }
    Engine *eng_;
    void *list_;
};

void copyText(char *out, int n, const char *in, int inMax) {
    int i = 0;
    for (; i < n - 1 && i < inMax && in[i]; ++i) out[i] = in[i];
    out[i] = 0;
}

// The model's record of one access point (libObj sub_5E2668).
void decode(const char *r, AccessPoint *ap) {
    memcpy(&ap->handle, r, 4);
    ap->saved = r[4] != 0;
    ap->priority = r[5] != 0;
    copyText(ap->ssid, sizeof ap->ssid, r + 12, 33);
    int level, security;
    memcpy(&level, r + 48, 4);
    memcpy(&security, r + 52, 4);
    ap->signal = level < 0 ? 0 : level > 3 ? 100 : (level + 1) * 25;
    ap->security = security < 0 || security > 3 ? (int)uicore::APS_UNSUPPORTED : security;
    copyText(ap->key, sizeof ap->key, r + 56, 65);
    ap->autoIp = r[121] != 0;
    copyText(ap->ip, sizeof ap->ip, r + 122, 16);
    copyText(ap->mask, sizeof ap->mask, r + 138, 16);
    copyText(ap->gateway, sizeof ap->gateway, r + 154, 16);
}

// One getModelInfo on the thread that changes the model's lists.
struct Query {
    Engine *eng;
    int selector, count, state;     // state: 0x175 connect, 0x176 delete, 0x177 save, 0x179 WPS, 0x17B error
    bool ready, full;
    char pin[12];
};
AccessPoint g_read[MAX_AP];          // written by the view thread during a Query only

int runQuery(void *p) {
    Query *q = (Query *)p;
    const unsigned long lib = q->eng->libObj();
    typedef void (*Life)(void *);
    typedef const char *(*Typed)(const void *, unsigned long, unsigned long);
    uint32_t list[2];
    ((Life)((lib + OFF_ParamList_ctor) | 1))(list);
    const bool ok = ((int (*)(const char *, unsigned long, void *, void *, void *))((lib + OFF_getModelInfo) | 1))(
                        SETTING, q->selector, list, 0, 0) != 0;
    if (ok) {
        const Typed typed = (Typed)((lib + 0x708FBA) | 1);
        typedef const char *(*Get)(const void *, unsigned long);
        const Get number = (Get)((q->eng->vu() + OFF_ParamList_get) | 1), flag = (Get)((q->eng->vu() + OFF_BoolParam_get) | 1);
        const unsigned ids[] = { 0x175, 0x176, 0x177, 0x179, 0x17B };
        for (unsigned i = 0; i < sizeof ids / sizeof ids[0]; ++i)
            if (const char *v = number(list, ids[i])) q->state = *(const int *)(v + 12);
        if (const char *v = number(list, 0x167)) q->count = *(const int *)(v + 12);
        if (const char *v = flag(list, 0x172)) q->ready = v[12] != 0;
        if (const char *v = flag(list, 0x16E)) q->full = v[12] != 0;
        if (q->selector == 4)
            if (const char *v = typed(list, 0x178, 2)) if (const char *s = *(const char *const *)(v + 12)) copyText(q->pin, sizeof q->pin, s, 9);
        const bool one = q->selector == 4 || q->selector == 5;
        if (one) q->count = 0;
        for (int i = 0, n = one ? 1 : q->count; i < n && i < MAX_AP; ++i) {
            void *s = ((void *(*)(void *, unsigned long))((lib + OFF_getStruct) | 1))(list, one ? (unsigned long)P_AP : 0x103UL + i);
            const char *r = s ? ((const char *(*)(void *))((lib + OFF_structData) | 1))(s) : 0;
            if (!r) { q->count = i; break; }
            g_read[i] = AccessPoint();
            decode(r, &g_read[i]);
            if (one) q->count = 1;
        }
        if (q->count > MAX_AP) q->count = MAX_AP;
    }
    ((Life)((lib + OFF_ParamList_dtor) | 1))(list);
    return ok;
}

bool sameSettings(const AccessPoint &a, const AccessPoint &b) {
    return a.autoIp == b.autoIp && (a.autoIp || (!strcmp(a.ip, b.ip) && !strcmp(a.mask, b.mask) && !strcmp(a.gateway, b.gateway)));
}

class Ops : public Wireless {
public:
    explicit Ops(Engine *eng) : eng_(eng), open_(false), job_(NONE) {}

    bool begin() {
        if (open_) return true;
        if (!eng_->ok() || g_hostedView) return false;
        wifiFilesPrepare();
        base_ = eng_->viewId(eng_->topView());
        g_hostedView = 1;
        __sync_synchronize();
        if (eng_->openStockView("view/ACCESS_POINT", BOOT_DEVICE_NAME) != 0) { g_hostedView = 0; return false; }
        open_ = true;
        job_ = NONE;
        state_ = STARTING;
        since_ = nowMs();
        asked_ = 0;
        full_ = false;
        return true;
    }

    void end() {
        if (!open_) return;
        open_ = false;
        if (g_powerOff) return;
        cancel();
        struct Close { Engine *eng; int base; } c = { eng_, base_ };
        int r = -1;
        const int vt = callOnViewThread(eng_, closeTop, &c, sizeof c, &r);
        long t = nowMs();
        while (!g_powerOff && eng_->viewId(eng_->topView()) != base_ && nowMs() - t < 5000) { usleep(100 * 1000); uicore::beat(); }
        logf("wireless: view closed vt %d ret %d after %ld ms, funcMode %d", vt, r, nowMs() - t, eng_->currentFuncEventMode());
        g_hostedView = 0;
        wifiFilesSave();
    }

    int state() {
        if (state_ != STARTING || !open_) return open_ ? state_ : (int)FAILED;
        const long now = nowMs();
        if (now - asked_ < 1000) return state_;
        // The model ignores commands until the radio is up. A list with a generation proves that it took one.
        Query q;
        if (query(&q, 1) && q.ready) state_ = READY;
        else if (query(&q, 8) && (q.state == 7 || q.state == 8)) state_ = FAILED;
        else if (now - since_ > 90000) state_ = FAILED;
        else if (eng_->viewId(eng_->topView()) != base_) Request(eng_).send(SETTING, CMD_SCAN);
        asked_ = nowMs();
        if (state_ != STARTING) logf("wireless: radio service %s after %ld ms", state_ == READY ? "ready" : "failed", now - since_);
        return state_;
    }

    void scan() { if (open_) Request(eng_).send(SETTING, CMD_SCAN); }
    int found(AccessPoint *out, int max) { return list(1, out, max); }
    int saved(AccessPoint *out, int max) { return list(3, out, max); }
    bool savedFull() { Query q; if (query(&q, 2)) full_ = q.full; return full_; }

    bool registerAp(const AccessPoint &ap) {
        if (!open_ || state_ != READY || job_ != NONE) return false;
        ap_ = ap;
        remember(5);
        Request r(eng_);
        if (ap.handle) r.number(P_HANDLE, ap.handle);
        else r.text(P_SSID, ap.ssid).number(P_SECURITY, ap.security);
        if (ap.security != uicore::APS_OPEN && ap.key[0]) r.text(P_KEY, ap.key);
        r.flag(P_AUTO_IP, ap.autoIp);
        if (!ap.autoIp) r.text(P_IP, ap.ip).text(P_MASK, ap.mask).text(P_GATEWAY, ap.gateway);
        return start(CONNECT, r.send(SETTING, ap.handle ? CMD_CONNECT : CMD_CONNECT_NEW));
    }
    bool removeAp(int handle) {
        if (!open_ || state_ != READY || job_ != NONE) return false;
        ap_.handle = handle;
        return start(REMOVE, Request(eng_).number(P_HANDLE, handle).send(SETTING, CMD_DELETE));
    }
    bool startWps(bool pin) {
        if (!open_ || state_ != READY || job_ != NONE) return false;
        remember(4);
        return start(WPS, Request(eng_).number(P_WPS_KIND, pin).send(SETTING, CMD_WPS));
    }

    void cancel() {
        if (job_ != CONNECT && job_ != WPS) return;
        Request(eng_).send(SETTING, job_ == WPS ? CMD_WPS_CANCEL : CMD_DISCONNECT);
        if (!cancelled_) { cancelled_ = true; at_ = nowMs(); }
    }

    int result(char *text, int n) {
        if (n > 0) text[0] = 0;
        if (job_ == NONE) return last_;
        const long now = nowMs();
        if (now - polled_ < 400) { if (job_ == WPS) copyText(text, n, pin_, 12); return RUNNING; }
        polled_ = now;
        const int r = poll(text, n);
        if (r == RUNNING) return r;
        logf("wireless: job %d finished, result %d (model %d) after %ld ms", job_, r, model_, now - started_);
        job_ = NONE;
        last_ = r;
        scan();                                             // leaves the connected state and clears the old results
        return r;
    }

    bool deviceName(char *out, int n) { return eng_->ok() && eng_->modelString(INFO, 0, 0x100, out, n); }
    bool setDeviceName(const char *name) {
        if (!eng_->ok()) return false;
        Request(eng_).text(0x100, name).send(INFO, 2);
        char now[64];
        for (int i = 0; i < 20; ++i) {
            usleep(100 * 1000);
            uicore::beat();
            if (deviceName(now, sizeof now) && !strcmp(now, name)) return true;
        }
        return false;
    }

private:
    enum Job { NONE, CONNECT, SAVE, REMOVE, WPS };

    static int closeTop(void *p) {
        struct Close { Engine *eng; int base; } *c = (Close *)p;
        return c->eng->viewId(c->eng->topView()) == c->base ? 3 : c->eng->closeCurrentView();
    }
    bool query(Query *q, int selector) {
        memset(q, 0, sizeof *q);
        q->eng = eng_;
        q->selector = selector;
        q->state = -1;
        int r = 0;
        return callOnViewThread(eng_, runQuery, q, sizeof *q, &r) == VT_RAN && r;
    }
    int list(int selector, AccessPoint *out, int max) {
        Query q;
        if (!open_ || state_ != READY || !query(&q, selector) || (selector == 1 && !q.ready)) return -1;
        const int n = q.count < max ? q.count : max;
        for (int i = 0; i < n; ++i) out[i] = g_read[i];
        return n;
    }
    bool start(Job job, int ret) {
        logf("wireless: job %d requested, ret %d", job, ret);
        if (ret < 0) return false;
        job_ = job;
        started_ = at_ = nowMs();
        polled_ = 0;
        seen_ = cancelled_ = false;
        pin_[0] = 0;
        model_ = -1;
        return true;
    }
    void remember(int selector) { Query q; before_ = query(&q, selector) ? q.state : -1; }
    int poll(char *text, int n) {
        Query q;
        const long age = nowMs() - at_;
        const int sel = job_ == CONNECT ? 5 : job_ == SAVE ? 7 : job_ == WPS ? 4 : 6;
        if (!query(&q, sel)) return age > 30000 ? (int)ERROR : (int)RUNNING;
        model_ = q.state;
        if (job_ == REMOVE || job_ == SAVE) {               // believe the registered list, not the stored result
            if (age < 500) return RUNNING;
            Query s;
            bool listed = false;
            if (!query(&s, 3)) return age > 15000 ? (int)ERROR : (int)RUNNING;
            for (int i = 0; i < s.count; ++i) listed |= job_ == REMOVE ? g_read[i].handle == ap_.handle : !strcmp(g_read[i].ssid, ap_.ssid);
            if (listed == (job_ == SAVE) && q.state == 3) return OK;
            return age > 5000 ? (int)ERROR : (int)RUNNING;
        }
        // -1 before the first attempt; the result of an earlier one stays readable until the model has taken the
        // request, which waits for a running scan.
        const bool running = job_ == CONNECT ? q.state == 0 : q.state >= 0 && q.state <= 2;
        if (running) seen_ = true;
        if (running || (!seen_ && age < 15000 && (q.state == before_ || q.state == -1))) {
            if (job_ == WPS && q.pin[0]) copyText(pin_, sizeof pin_, q.pin, 9);
            copyText(text, n, pin_, 12);
            if (cancelled_) return age > 10000 ? (int)CANCELLED : (int)RUNNING;
            return age > 180000 ? (int)TIMEOUT : (int)RUNNING;
        }
        if (job_ == WPS) {
            if (q.state == 3 && q.count) { copyText(text, n, g_read[0].ssid, 33); return OK; }
            return q.state == 4 ? CANCELLED : q.state == 9 ? TIMEOUT : ERROR;
        }
        switch (q.state) {
            case 1: return cancelled_ ? (int)CANCELLED : store(q.count ? g_read[0] : ap_);
            case 3: return WRONG_KEY;
            case 6: case 7: return WRONG_KEY_OR_IP;
            case 8: return NOT_FOUND;
            case 9: return WRONG_IP;
            case 12: return CANCELLED;
            default: return ERROR;
        }
    }
    // Connected: the changed settings, then the registration (viewUnified4 sub_A8238).
    int store(const AccessPoint &now) {
        ap_.handle = now.handle;
        Request update(eng_);
        update.number(P_HANDLE, now.handle);
        if (!now.saved || now.priority != ap_.priority) update.flag(P_PRIORITY, ap_.priority);
        if (!sameSettings(now, ap_)) {
            update.flag(P_AUTO_IP, ap_.autoIp);
            if (!ap_.autoIp) update.text(P_IP, ap_.ip).text(P_MASK, ap_.mask).text(P_GATEWAY, ap_.gateway);
        }
        const int u = update.send(SETTING, CMD_UPDATE), s = Request(eng_).number(P_HANDLE, now.handle).send(SETTING, CMD_SAVE);
        logf("wireless: connected, update %d save %d", u, s);
        job_ = SAVE;
        at_ = nowMs();
        return RUNNING;
    }

    Engine *eng_;
    bool open_, full_, seen_, cancelled_;
    int base_, state_, last_, model_, before_;
    Job job_;
    long since_, asked_, started_, at_, polled_;
    AccessPoint ap_;
    char pin_[12];
};
} // namespace

Wireless *wirelessOps(Engine *eng) {
    static Ops *ops = eng ? new Ops(eng) : 0;
    return ops;
}

} // namespace a5kinproc
