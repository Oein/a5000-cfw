// Each transfer has a stock view that starts the network, the model tree and the first request by itself. It is
// opened behind our picture and never gets a key: we read the models and send the commands its keys would send.
#include "link_ops.h"
#include "engine.h"
#include "model_request.h"
#include "resync.h"
#include "stock_ops.h"
#include "wifi_files.h"
#include "uicore/log.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

namespace a5kinproc {
using uicore::LinkDevice;
using uicore::MediaLink;
using uicore::logf;

namespace {
const char *const PHONE = "model/DLNA_SERVER";
const char *const PC = "model/WIFI_BACKUP";
const char *const UPLOADER = "model/DLNA_UPLOADER";
enum : unsigned long { OFF_getStruct = 0x2DBD00, OFF_structData = 0x2DBCF8, OFF_Bkup_Write = 0x345A2C };
enum { MAX_DEVICES = 16, BK_DATABASE_CHECKED = 0x01070A60 };

long nowMs() { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000L + t.tv_nsec / 1000000; }

void copyText(char *out, int n, const char *in, int inMax) {
    int i = 0;
    for (; i < n - 1 && i < inMax && in[i]; ++i) out[i] = in[i];
    out[i] = 0;
}

// The structures of one answer, copied on the view thread, which changes them.
struct Structs {
    Engine *eng;
    const char *model;
    int selector, count;
    unsigned first;
    LinkDevice device[MAX_DEVICES];
    char ssid[33], key[65], name[34];
};
Structs g_read;                      // written by the view thread during a query only

int runQuery(void *) {
    Structs &q = g_read;
    const unsigned long lib = q.eng->libObj();
    typedef void (*Life)(void *);
    uint32_t list[2];
    ((Life)((lib + OFF_ParamList_ctor) | 1))(list);
    const int ok = ((int (*)(const char *, unsigned long, void *, void *, void *))((lib + OFF_getModelInfo) | 1))(q.model, q.selector, list, 0, 0);
    int n = 0;
    if (ok) {
        const bool phone = q.model == PHONE;
        int count = 1;
        if (!phone) {
            const char *v = ((const char *(*)(const void *, unsigned long))((q.eng->vu() + OFF_ParamList_get) | 1))(list, 0x101);
            count = v ? *(const int *)(v + 12) : 0;
        }
        for (int i = 0; i < count && i < MAX_DEVICES; ++i) {
            void *s = ((void *(*)(void *, unsigned long))((lib + OFF_getStruct) | 1))(list, q.first + i);
            const char *r = s ? ((const char *(*)(void *))((lib + OFF_structData) | 1))(s) : 0;
            if (!r) break;
            if (phone) {
                copyText(q.ssid, sizeof q.ssid, r, 33);
                copyText(q.key, sizeof q.key, r + 33, 65);
                copyText(q.name, sizeof q.name, r + 98, 33);
            } else {
                memcpy(&q.device[i].handle, r, 4);
                q.device[i].last = r[4] != 0;
                copyText(q.device[i].name, sizeof q.device[i].name, r + 16, 255);
            }
            ++n;
        }
    }
    ((Life)((lib + OFF_ParamList_dtor) | 1))(list);
    q.count = n;
    return ok != 0;
}

class Ops : public MediaLink {
public:
    explicit Ops(Engine *eng) : eng_(eng), open_(false), error_(-1) {}

    bool begin(int kind) {
        if (open_) return true;
        if (!eng_->ok() || g_hostedView) return false;
        kind_ = kind;
        error_ = -1;
        memset(&now_, 0, sizeof now_);
        logged_ = -1;
        polled_ = asked_ = 0;
        since_ = nowMs();
        listing_ = sent_ = false;
        base_ = top();
        open_ = true;
        int air = 0;
        if (eng_->readModelParam("model/AIRPLANE", 1, 0x101, &air) && air == 1) { error_ = ERR_AIRPLANE; return true; }
        bool card = false;
        if (eng_->readModelBoolIn("model/MEDIA", 64, 0x12000001, 1, 0x40, &card) && !card) { error_ = ERR_NO_CARD; return true; }
        // The stock menu prepares the playback models before it opens one of these views (menu/0013).
        browserPrepare(eng_, logf, -1, uicore::beat);
        int empty = 0;
        const bool ready = eng_->readModelParam("@M010", 6, 0x403, &empty);
        if (ready && empty == 1) { error_ = ERR_NO_IMAGE; return true; }
        if (ready && empty == 0) databaseChecked();
        wifiFilesPrepare();
        base_ = top();
        g_hostedView = HOSTED_NOT_SHOOTING;
        __sync_synchronize();
        openView();
        return true;
    }

    void end() {
        if (!open_) return;
        open_ = false;
        if (g_powerOff || !g_hostedView) return;
        if (kind_ == TV) ModelRequest(eng_).flag(0x16F, true).send(UPLOADER, 7);
        else if (kind_ == COMPUTER) ModelRequest(eng_).send(PC, 3);
        else if (now_.state == SENDING || now_.state == CONNECTED) ModelRequest(eng_).send(PHONE, 7);
        const long from = nowMs();
        wait(500);
        if (kind_ == COMPUTER) settle();
        const long idle = nowMs();
        while (!g_powerOff && top() != base_ && nowMs() - idle < 10000) {
            const int id = top();
            struct Close { Engine *eng; int id; } c = { eng_, id };
            int r = -1;
            callOnViewThread(eng_, closeTop, &c, sizeof c, &r);
            for (int i = 0; i < 25 && !g_powerOff && top() == id; ++i) wait(100);
        }
        logf("link: views closed in %ld ms, top %#x base %#x funcMode %d", nowMs() - from, top(), base_, eng_->currentFuncEventMode());
        if (top() == base_) g_hostedView = 0;               // never uncover a stock view
        wifiFilesSave();
    }

    void status(Status *out) {
        const long now = nowMs();
        if (open_ && error_ < 0 && now - polled_ >= 300) {
            polled_ = now;
            // A view asked for while another one still closes is dropped.
            if (now_.state == STARTING && top() == base_ && now - tried_ > 3000) openView();
            if (kind_ == TV) pollTv(now);
            else if (kind_ == COMPUTER) pollPc(now);
            else pollPhone(now);
        }
        if (error_ >= 0) { now_.state = FAILED; now_.error = error_; }
        *out = now_;
    }

    int devices(LinkDevice *out, int max) {
        if (!open_ || !query(UPLOADER, 2, 0x102)) return -1;
        const int n = g_read.count < max ? g_read.count : max;
        for (int i = 0; i < n; ++i) out[i] = g_read.device[i];
        return n;
    }
    void choose(int handle) {
        if (!open_ || kind_ != TV) return;
        ModelRequest(eng_).send(UPLOADER, 3);
        ModelRequest(eng_).number(0x16E, handle).send(UPLOADER, 4);
        now_.state = CONNECTING;
        asked_ = nowMs();
    }
    void search() {
        if (!open_ || kind_ != TV || !g_hostedView) return;
        error_ = -1;
        now_.state = DEVICES;
        listing_ = true;
        asked_ = since_ = nowMs();
        ModelRequest(eng_).number(0x16D, 0).send(UPLOADER, 2);
    }
    void answer(bool yes) {
        if (open_ && now_.state == ASK_PHONE) ModelRequest(eng_).send(PHONE, yes ? 6 : 7);
    }

private:
    int top() const { return eng_->viewId(eng_->topView()); }
    // Closing the view destroys the model and unloads libptp.so. Its thread must have ended by then, or it runs on in
    // unmapped memory. The model shows no thread state, so wait until its own state stands still.
    void settle() {
        const long from = nowMs();
        long still = from;
        int last = -2;
        while (!g_powerOff && nowMs() - from < 30000 && nowMs() - still < 6000) {
            int s = -1;
            eng_->readModelParam(PC, 0, 0x100, &s);
            if (s != last || (s >= 4 && s <= 8 && s != 7)) still = nowMs();
            if (s != last) logf("link: computer state %d, %ld ms after the cancel", s, nowMs() - from);
            last = s;
            wait(200);
        }
    }
    static void wait(int ms) { usleep(ms * 1000); uicore::beat(); }
    // These views open view/MANUAL_REPAIR_FOR_PLAY first unless this flag says that the card's image database was
    // checked since the card went in. That view never ends behind our picture and forgets the boot element. The
    // browser model has just listed the card from the database, so the flag is set as the check would set it.
    void databaseChecked() {
        unsigned char done = 0;
        if (eng_->storeByte(BK_DATABASE_CHECKED, &done) && done == 1) return;
        done = 1;
        const int r = ((int (*)(int, const void *))((eng_->libObj() + OFF_Bkup_Write) | 1))(BK_DATABASE_CHECKED, &done);
        logf("link: image database marked as checked (%d)", r);
    }
    void openView() {
        // Boot elements: viewUnified4 sub_140298 (phone).
        Open o = { eng_, kind_ == TV ? "view/VIEW_ON_TV_FOR_CONNECT" : kind_ == COMPUTER ? "view/SEND_TO_COMPUTER" : "view/SEND_TO_SMARTPHONE",
                   kind_ == PHONE_BROWSE ? 1 : kind_ == PHONE_IMAGE ? 4 : kind_ == PHONE_DATE ? 6 : 0 };
        int r = -1;
        const int vt = callOnViewThread(eng_, openOnView, &o, sizeof o, &r);
        logf("link: view opened vt %d ret %d", vt, r);
        tried_ = nowMs();
    }
    struct Open { Engine *eng; const char *view; int boot; };
    static int openOnView(void *p) { Open *o = (Open *)p; return o->eng->openStockView(o->view, o->boot); }
    static int closeTop(void *p) {
        struct Close { Engine *eng; int id; } *c = (Close *)p;
        return c->eng->viewId(c->eng->topView()) == c->id ? c->eng->closeCurrentView() : 3;
    }
    bool query(const char *model, int selector, unsigned first) {
        memset(&g_read, 0, sizeof g_read);
        g_read.eng = eng_; g_read.model = model; g_read.selector = selector; g_read.first = first;
        int r = 0, none = 0;
        return callOnViewThread(eng_, runQuery, &none, sizeof none, &r) == VT_RAN && r;
    }
    void trace(int a, int b, int c) {
        const int key = (a & 255) | (b & 255) << 8 | (c & 255) << 16 ^ top() << 24;
        if (key == logged_) return;
        logged_ = key;
        logf("link: kind %d model %d %d %d top %#x after %ld ms", kind_, a, b, c, top(), nowMs() - since_);
    }

    void pollTv(long now) {
        // Status 7 = connected (result 4). Close factors 0..2 say that the attempt or the connection is over, the
        // result then says why (viewUnified4 sub_14B4B0, sub_14B768, sub_14BCF0).
        int s = -1, result = -1, why = -1;
        eng_->readModelParam(UPLOADER, 1, 0x166, &s);
        eng_->readModelParam(UPLOADER, 1, 0x167, &result);
        eng_->readModelParam(UPLOADER, 4, 0x16C, &why);
        trace(s, result, why);
        if (s < 0 && now_.state == CONNECTING) { if (now - asked_ > 60000) error_ = ERR_NO_DEVICE; return; }     // no status before the first connection and during a search
        if (s < 0 && !listing_) { now_.state = STARTING; if (now - since_ > 60000) error_ = ERR_UNKNOWN; return; }
        const bool closed = why >= 0 && why <= 2;
        if (closed && now - asked_ < 1500) return;          // the result of the attempt before
        if (closed && !listing_ && now_.state != CONNECTED) { search(); return; }   // the last TV is not there: look for others
        if (closed) {
            static const signed char text[] = { ERR_UNKNOWN, ERR_NO_DEVICE, ERR_AUTH, ERR_UNSUPPORTED, ERR_UNKNOWN, ERR_NO_AP, ERR_AUTH, ERR_NO_DEVICE };
            error_ = result >= 0 && result < 8 ? text[result] : now_.state == CONNECTED ? (int)ERR_DISCONNECTED : (int)ERR_UNKNOWN;
            logf("link: TV stopped, status %d result %d close factor %d", s, result, why);
            return;
        }
        // Connected. The stock transfer of the picture does not start behind our page (docs/RE/menu/0020 s5).
        if (s == 7) now_.state = CONNECTED;
        else if (now_.state != CONNECTING) now_.state = listing_ ? DEVICES : SEARCHING;
        eng_->modelString(UPLOADER, 1, 0x169, now_.name, sizeof now_.name);
        eng_->modelString(UPLOADER, 1, 0x16A, now_.ssid, sizeof now_.ssid);
    }
    void pollPc(long now) {
        // State numbers: viewUnified4, the text of view/SEND_TO_COMPUTER for each one (docs/RE/menu/0020 s5).
        int s = -1;
        bool done = false;
        eng_->readModelParam(PC, 0, 0x100, &s);
        eng_->readModelBool(PC, 3, 0x103, &done);
        trace(s, done, 0);
        eng_->modelString(PC, 1, 0x101, now_.ssid, sizeof now_.ssid);
        char to[64] = "";
        eng_->modelString("model/WIFI_INFO", 4, 0x107, to, sizeof to);
        if (to[0]) snprintf(now_.name, sizeof now_.name, "%s", to);
        else if (now - since_ > 1500) { error_ = ERR_NO_COMPUTER; return; }     // chosen once over USB
        switch (s) {
            case 4: now_.state = SEARCHING; break;
            case 5: now_.state = CONNECTING; break;
            case 6: case 8: now_.state = SENDING; break;
            case 7: now_.state = DONE; break;
            case 11: case 12: case 19: error_ = ERR_CANCELLED; break;
            case 13: error_ = ERR_DISCONNECTED; break;
            case 15: case 16: error_ = ERR_NO_AP; break;            // stock offers WPS and the access point list here
            case 17: error_ = ERR_COMPUTER_AWAY; break;
            case 14: case 18: case 20: error_ = ERR_UNKNOWN; break;
            case 24: error_ = ERR_AUTH; break;
            default: now_.state = STARTING; if (now - since_ > 90000) error_ = ERR_UNKNOWN; break;
        }
        if (done) { now_.state = DONE; error_ = -1; }
    }
    void pollPhone(long now) {
        int s = -1, result = -1, x = -1;
        eng_->readModelParam(PHONE, 13, 0x108, &s);
        eng_->readModelParam(PHONE, 12, 0x107, &result);
        eng_->readModelParam(PHONE, 15, 0x10F, &x);
        trace(s, result, x);
        // Selector 13 (guards in viewUnified4 0x13DC44-0x13E954): 1 the camera's own network is up or starting, 2 a
        // phone is connected, 5 it asks to be accepted, 6 connecting, 7 it asks for a WPS PIN (not offered here).
        if (x == 0 || x == 1) sent_ = true;
        bool valid = false;
        if (eng_->readModelBool(PHONE, 9, 0x104, &valid) && valid) eng_->modelString(PHONE, 8, 0x105, now_.name, sizeof now_.name);
        if (result == 4 || result == 5) { error_ = ERR_AUTH; return; }
        if (result == 10) { error_ = ERR_UNKNOWN; return; }
        if (s == 1 && (now_.state == SENDING || now_.state == CONNECTED)) {
            if (sent_) now_.state = DONE; else error_ = ERR_DISCONNECTED;
            return;
        }
        if (x == 0 || x == 1) now_.state = SENDING;
        else if (s == 2) now_.state = CONNECTED;
        else if (s == 5) now_.state = ASK_PHONE;
        else if (s == 6) now_.state = CONNECTING;
        else if (s == 7) error_ = ERR_PIN;
        else if (eng_->readModelBool(PHONE, 7, 0x104, &valid) && valid && query(PHONE, 6, 0x103)) {
            memcpy(now_.ssid, g_read.ssid, sizeof now_.ssid);
            memcpy(now_.key, g_read.key, sizeof now_.key);
            now_.state = WAIT_PHONE;
        } else if (now - since_ > 60000) error_ = ERR_UNKNOWN;
    }

    Engine *eng_;
    bool open_, listing_, sent_;
    int kind_, base_, error_, logged_;
    long tried_, since_, polled_, asked_;
    Status now_;
};
} // namespace

MediaLink *linkOps(Engine *eng) {
    static Ops *ops = eng ? new Ops(eng) : 0;
    return ops;
}

} // namespace a5kinproc
