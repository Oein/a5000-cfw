// Debug-only read probes into viewUnified2.so shared by the UI debug channel (debug_channel.cpp) and
// the read-only probe (resync_main.cpp). A5K_DEBUG builds only.
//
//   vcall [v] <off> [arg...]   call the viewUnified2 Thumb function at vu+<off> with up to 4 int args
//                              and print the int result. An arg "E<g>" = the CVPDM Element of group g
//                              (CmnViewProcessDataMgr::getElement, vu+0x1942FC); "Vk" = the Element's
//                              ViewBaseProduct (+4). Prefix "v" runs the call on the stock view thread.
//   factor <id> <0|1>          raise or drop a caution cause
//   vrd <off> [n]              read n words at vu+<off>
//   pbdiag [v] <g>             the stock media / inhibit conditions the playback Elements test in
//                              isGrayedOut (menu/0013 s2), for group g's Element.
//
// Only for helpers that read (getModelInfo, Bkup_Read, INH_WRAPPER): calling a function that writes or
// opens a view through vcall is the operator's responsibility. Offsets: docs/RE/menu/0013.
#pragma once
#ifdef A5K_DEBUG
#include "engine.h"
#include "resync.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace a5kinproc {
namespace dbgv {

enum { OFF_getElement = 0x1942FC };

inline void *element(Engine *e, int g) {
    if (!e || !e->ok() || !e->cvpdmConstructed() || g < 0 || g > 0xE3) return 0;
    void **obj = (void **)(e->vu() + 0x47FFF8);
    typedef void *(*ge)(void *, unsigned);
    return ((ge)((e->vu() + OFF_getElement) | 1))(obj, (unsigned)g);
}

struct Call { Engine *e; unsigned long fn; int a[6]; int r; };
inline int runCall(void *p) {
    Call *c = (Call *)p;
    typedef int (*f6)(int, int, int, int, int, int);
    c->r = ((f6)c->fn)(c->a[0], c->a[1], c->a[2], c->a[3], c->a[4], c->a[5]);
    return c->r;
}
struct GreyArg { Engine *e; int g; };
inline int greyOnView(void *p) {
    GreyArg *a = (GreyArg *)p;
    return a && a->e ? a->e->cvpdmCall(Engine::CVPDM_GREY, a->g) : -1;
}
// parse an arg: number, E<g> (element), V<g> (element's ViewBaseProduct), C (the CVPDM view),
// L (liveStockView), B (CmnViewBigModelUtil instance), "@..."/"model/..." (string, static copy)
inline bool arg(Engine *e, const char *s, int *v) {
    if (!s || !*s) return false;
    if (!strcmp(s, "C")) { *v = *(int *)(e->vu() + 0x47FFFC); return true; }
    if (!strcmp(s, "L")) { *v = (int)(long)liveStockView(e, 0); return true; }
    if (!strcmp(s, "B")) { typedef void *(*gi)(void); *v = (int)(long)((gi)((e->vu() + 0x1714A0) | 1))(); return true; }
    if (s[0] == '@' || !strncmp(s, "model/", 6) || !strncmp(s, "view/", 5)) {
        static char strs[4][40]; static int k = 0;
        char *d = strs[k++ & 3]; snprintf(d, 40, "%s", s); *v = (int)(long)d; return true;
    }
    if (s[0] == 'E' || s[0] == 'V') {
        void *el = element(e, atoi(s + 1));
        if (!el) return false;
        *v = s[0] == 'E' ? (int)(long)el : *(int *)((char *)el + 4);
        return true;
    }
    char *end = 0; long x = strtol(s, &end, 0);
    if (end == s || *end) return false;
    *v = (int)x; return true;
}
// returns 0 = ran (result in *r), <0 = refused / not run
inline int call(Engine *e, bool view, unsigned off, const int *a, int *r) {
    if (!e || !e->ok()) return -10;
    unsigned long fn = e->vu() + off;
    if (!e->inVu(fn)) return -11;
    static Call c;
    c.e = e; c.fn = fn | 1UL;
    for (int i = 0; i < 6; i++) c.a[i] = a[i];
    if (!view) { *r = runCall(&c); return 0; }
    int vr = callOnViewThread(e, runCall, &c, sizeof c, r);
    return vr == VT_RAN ? 0 : vr;
}

// line-oriented command handler; returns false if cmd is not ours
template <class Out>
bool exec(Engine *e, char **tok, int n, Out out) {
    const char *cmd = tok[0];
    if (!strcmp(cmd, "vcall")) {
        int i = 1; bool view = false;
        if (i < n && !strcmp(tok[i], "v")) { view = true; i++; }
        if (i >= n) { out("vcall: usage [v] <off> [arg..]"); return true; }
        unsigned off = (unsigned)strtoul(tok[i++], 0, 0);
        int a[6] = { 0, 0, 0, 0, 0, 0 };
        for (int k = 0; k < 6 && i < n; k++, i++)
            if (!arg(e, tok[i], &a[k])) { out("vcall: bad arg %s", tok[i]); return true; }
        int r = -1, rc = call(e, view, off, a, &r);
        if (rc) out("vcall 0x%x -> not run (%d)", off, rc);
        else out("vcall 0x%x(%x,%x,%x,%x,%x,%x)%s -> %d (0x%x)", off, a[0], a[1], a[2], a[3], a[4], a[5],
                 view ? " [view]" : "", r, r);
        return true;
    }
    if (!strcmp(cmd, "oview") && n >= 2) {   // oview <view> [boot]: open a stock view as the camera itself would (display/0018)
        out("oview %s -> %d", tok[1], e->openStockView(tok[1], n > 2 ? atoi(tok[2]) : 0));
        return true;
    }
    if (!strcmp(cmd, "factor")) {        // libObj SetFactor: raise or drop a caution cause (display/0018 s2)
        if (n < 3 || !e || !e->ok()) { out("factor: usage <id> <0|1>"); return true; }
        ((int (*)(int, int))((e->libObj() + 0x38E870) | 1))((int)strtol(tok[1], 0, 0), atoi(tok[2]));
        out("factor %s = %s", tok[1], tok[2]);
        return true;
    }
    if (!strcmp(cmd, "vrd")) {
        if (n < 2 || !e || !e->ok()) { out("vrd: usage <off> [n]"); return true; }
        unsigned off = (unsigned)strtoul(tok[1], 0, 0);
        int cnt = n >= 3 ? atoi(tok[2]) : 1; if (cnt < 1) cnt = 1; if (cnt > 16) cnt = 16;
        char b[300]; int o = snprintf(b, sizeof b, "vrd 0x%x:", off);
        for (int k = 0; k < cnt; k++) {
            unsigned long a = e->vu() + off + 4 * k;
            if (!e->inVu(a)) break;
            o += snprintf(b + o, sizeof b - o, " %08x", *(volatile unsigned *)a);
        }
        out("%s", b);
        return true;
    }
    if (!strcmp(cmd, "mi")) {      // mi <model> <sel> <pid>... : getModelInfo read (own thread), +12 int of each pid
        if (n < 4 || !e || !e->ok()) { out("mi: usage <model> <sel> <pid>..."); return true; }
        unsigned long sel = strtoul(tok[2], 0, 0);
        char b[300]; int o = snprintf(b, sizeof b, "mi %s %s:", tok[1], tok[2]);
        for (int i = 3; i < n && o < (int)sizeof b - 24; i++) {
            unsigned pid = (unsigned)strtoul(tok[i], 0, 0); int v = -12345;
            bool k = e->readModelParam(tok[1], sel, pid, &v);
            o += snprintf(b + o, sizeof b - o, " 0x%x=%s%d", pid, k ? "" : "(x)", v);
        }
        out("%s", b);
        return true;
    }
    if (!strcmp(cmd, "mis")) {     // mis <model> <sel> [last pid]: every int param one getModelInfo answer holds
        if (n < 3 || !e || !e->ok()) { out("mis: usage <model> <sel> [last pid]"); return true; }
        typedef void *(*pl_ctor)(void *);
        typedef int   (*gmi)(const char *, unsigned long, void *, void *, void *);
        typedef void *(*pl_get)(void *, unsigned int);
        unsigned char st[0x20]; memset(st, 0, sizeof st);
        ((pl_ctor)((e->libObj() + OFF_ParamList_ctor) | 1))(st);
        int r = ((gmi)((e->libObj() + OFF_getModelInfo) | 1))(tok[1], strtoul(tok[2], 0, 0), st, 0, 0);
        char b[400]; int o = snprintf(b, sizeof b, "mis %s %s: ret %d", tok[1], tok[2], r);
        unsigned last = n > 3 ? (unsigned)strtoul(tok[3], 0, 0) : 0x1000;
        for (unsigned pid = 1; r && pid <= last && o < (int)sizeof b - 28; pid++)
            if (void *p = ((pl_get)((e->vu() + OFF_ParamList_get) | 1))(st, pid))
                o += snprintf(b + o, sizeof b - o, " 0x%x=%d", pid, *(int *)((char *)p + 12));
        out("%s", b);
        return true;
    }
    if (!strcmp(cmd, "greys")) {   // greys [v] g... : CVPDM isGrayedOut per group (own thread or view thread)
        int i = 1; bool view = false;
        if (i < n && !strcmp(tok[i], "v")) { view = true; i++; }
        char b[300]; int o = snprintf(b, sizeof b, "greys%s:", view ? " [view]" : "");
        for (; i < n && o < (int)sizeof b - 16; i++) {
            int g = atoi(tok[i]), r = -1;
            if (!view) r = e->cvpdmCall(Engine::CVPDM_GREY, g);
            else {
                static GreyArg ga; ga.e = e; ga.g = g;
                int vr = callOnViewThread(e, greyOnView, &ga, sizeof ga, &r);
                if (vr != VT_RAN) r = -100 + vr;
            }
            o += snprintf(b + o, sizeof b - o, " %d=%d", g, r);
        }
        out("%s", b);
        return true;
    }
    if (!strcmp(cmd, "lcall")) {  // lcall [v] <off> [args]: call the libObj Thumb function at libObj+<off>
        int i = 1; bool view = false;
        if (i < n && !strcmp(tok[i], "v")) { view = true; i++; }
        if (i >= n || !e || !e->ok()) { out("lcall: usage [v] <off> [arg..]"); return true; }
        unsigned off = (unsigned)strtoul(tok[i++], 0, 0);
        static Call c; c.e = e; c.fn = (e->libObj() + off) | 1UL;
        for (int k = 0; k < 6; k++) c.a[k] = 0;
        for (int k = 0; k < 6 && i < n; k++, i++)
            if (!arg(e, tok[i], &c.a[k])) { out("lcall: bad arg %s", tok[i]); return true; }
        int r = -1;
        if (!view) r = runCall(&c);
        else { int vr = callOnViewThread(e, runCall, &c, sizeof c, &r); if (vr != VT_RAN) { out("lcall 0x%x -> not run (%d)", off, vr); return true; } }
        out("lcall 0x%x%s -> %d (0x%x)", off, view ? " [view]" : "", r, r);
        return true;
    }
    if (!strcmp(cmd, "lrd")) {    // lrd <off> [n]: read n words at libObj+<off>
        if (n < 2 || !e || !e->ok()) { out("lrd: usage <off> [n]"); return true; }
        unsigned off = (unsigned)strtoul(tok[1], 0, 0);
        int cnt = n >= 3 ? atoi(tok[2]) : 1; if (cnt < 1) cnt = 1; if (cnt > 16) cnt = 16;
        char b[300]; int o = snprintf(b, sizeof b, "lrd 0x%x:", off);
        for (int k = 0; k < cnt; k++) o += snprintf(b + o, sizeof b - o, " %08x", *(volatile unsigned *)(e->libObj() + off + 4 * k));
        out("%s", b);
        return true;
    }
    if (!strcmp(cmd, "cv")) {     // cv: funcMode + the view manager stack (entry word 0, view, vtable rel. vu, view+24)
        unsigned long lo = e->libObj(), vu = e->vu();
        unsigned long *vm = *(unsigned long **)(lo + 0xEEDDD8);
        char b[480]; int o = snprintf(b, sizeof b, "cv fm %d cur %p:", e->currentFuncEventMode(), *(void **)(lo + 0xEEDDE0));
        int nv = vm ? (int)vm[0] : -1;
        unsigned long arr = vm ? vm[9] : 0;
        for (int i = 0; i < nv && i < 12 && arr && o < (int)sizeof b - 40; i++) {
            unsigned long *ent = (unsigned long *)(arr + 16 * i);
            void *v = (void *)ent[1];
            unsigned long vt = v ? *(unsigned long *)v : 0;
            o += snprintf(b + o, sizeof b - o, " [%lx %s%lx id%x]", ent[0], e->inVu(vt) ? "vu+" : "", e->inVu(vt) ? vt - vu : vt,
                          v ? *(unsigned *)((char *)v + 24) : 0);
        }
        out("%s", b);
        return true;
    }
    if (!strcmp(cmd, "menuprep")) {   // menuprep: the stock menu's playback-model preparation (browserPrepare)
        out("menuprep -> %d", browserPrepare(e, 0));
        return true;
    }
    if (!strcmp(cmd, "pbv")) {     // pbv <g>: the views a playback list call could use (vtable slots rel. vu)
        int g = n >= 2 ? atoi(tok[1]) : 109;
        unsigned long vu = e->vu();
        void *el = element(e, g);
        void *cands[3] = { el ? *(void **)((char *)el + 4) : 0, *(void **)(vu + 0x47FFFC), liveStockView(e, 0) };
        static const char *nm[3] = { "elemView", "cvpdmView", "liveView" };
        char b[400]; int o = snprintf(b, sizeof b, "pbv %d el %p:", g, el);
        for (int k = 0; k < 3; k++) {
            void *v = cands[k];
            unsigned long vt = v ? *(unsigned long *)v : 0;
            if (!v || !e->inVu(vt)) { o += snprintf(b + o, sizeof b - o, " %s=%p(vt %lx)", nm[k], v, vt); continue; }
            unsigned long *t = (unsigned long *)vt;
            o += snprintf(b + o, sizeof b - o, " %s=%p vt+%lx [0x140]=%lx [0x144]=%lx [0x14c]=%lx", nm[k], v, vt - vu,
                          t[0x140 / 4] - vu, t[0x144 / 4] - vu, t[0x14c / 4] - vu);
        }
        out("%s", b);
        return true;
    }
    if (!strcmp(cmd, "pbdiag")) {
        int i = 1; bool view = false;
        if (i < n && !strcmp(tok[i], "v")) { view = true; i++; }
        int g = i < n ? atoi(tok[i]) : 109;
        void *el = element(e, g);
        if (!el) { out("pbdiag %d -> no element", g); return true; }
        int E = (int)(long)el;
        // the conditions of CmnViewProcessDataElementCustomDelete::isGrayedOut (vu 0x22F7C4), in order
        struct { const char *name; unsigned off; int nargs; bool kindArg; } q[] = {
            { "kind",      0x2283E0, 1, false },   // Bkup 0x1070A44: 0 -> 1, 1 -> 2 (playback media)
            { "exist1",    0x2284A8, 0, false },   // @M00A 0x40 {kind 1} -> 0x40
            { "exist2",    0x228530, 1, false },   // Bkup 0x1070A03 + @M00A 0x40 {kind 2}
            { "m0f5",      0x228708, 0, false },   // @M0F5 1 -> 0x101 == 0  => greyed
            { "m010",      0x22883C, 1, false },   // @M010 6 -> 0x403 == 0 || inh 1637 (false => greyed)
            { "inh30",     0x228824, 2, true  },   // INH 22: idx(kind)+30
            { "still",     0x2287D6, 1, false },   // StillMedia != 4 => inh 1637
            { "inh238",    0x2287BE, 2, true  },
            { "inh1386",   0x2287A4, 2, true  },
            { "m00a55",    0x2285D0, 2, true  },   // @M00A 0x55 {kind}: content state
            { "m096",      0x22841C, 2, true  },   // @M096 3 {kind} -> 0x105 (index for the inh ids)
            { "inh1637",   0x228760, 2, false },
        };
        int kind = 0;
        char b[400]; int o = snprintf(b, sizeof b, "pbdiag %d%s grey %d:", g, view ? " [view]" : "",
                                      e->cvpdmCall(Engine::CVPDM_GREY, g));
        for (unsigned k = 0; k < sizeof q / sizeof q[0]; k++) {
            int a[4] = { E, 0, 0, 0 };
            if (q[k].kindArg) a[1] = kind;
            if (!strcmp(q[k].name, "inh1637")) a[1] = 1637;
            if (q[k].nargs == 0) a[0] = 0;
            int r = -99, rc = call(e, view, q[k].off, a, &r);
            if (k == 0 && rc == 0) kind = r;
            o += snprintf(b + o, sizeof b - o, " %s=%d", q[k].name, rc ? -1000 + rc : r);
        }
        out("%s", b);
        return true;
    }
    return false;
}

} // namespace dbgv
} // namespace a5kinproc
#endif
