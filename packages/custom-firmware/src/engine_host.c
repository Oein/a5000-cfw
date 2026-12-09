/*
 * engine_host — rung-② engine-stack bring-up scaffold.
 *
 * Reproduces im.elf's engine init order in ONE process, so a replacement binary can
 * host Sony's camera engine `.so` and run OUR UI instead of the stock UI.
 *
 * RE basis — docs/RE/subsystems/0007 "im.elf launcher + engine init order":
 *   im.elf is a tiny table-driven launcher; the authoritative order is libIMDB's imdb_raw
 *   table. The minimal rung-② sequence (0007 §b) is:
 *     1. OSAL up: dlopen libosal_uipc/utm/ulogio + libbackup (RTLD_GLOBAL).
 *     2. dlopen /usr/lib/libObj.so once (hardcoded path); MWF_Init (libMWF).
 *     3. ABT_init (arbiter.so) — arbiter worker thread.
 *     4. input-stack inits (bodies all in libObj): infra_input_init, indicator/tp/hotshoe/
 *        sircs/dial, input_servant_init, uxengine/grm/gs/DDS.
 *     5. ScalarDaemon_Init (libScalarDaemon) — registers ABT_reg_resource(0x1540432);
 *        requires arbiter up first.
 *     6. OSAL message-dispatch loop; then drive libObj EventManager with our UI.
 *   Co-location is mandatory: {libObj, libMWF, arbiter, libScalarDaemon, libOnDemandLoader}
 *   must share one address space (resource callbacks are in-process fn-ptrs from ABT_WORKER).
 *   No argv[0] self-check exists, so a non-"im.elf" host name is fine.
 *
 * SAFETY (CLAUDE.md §1, brick-0):
 *   DRY-RUN BY DEFAULT. Without --go this only dlopens the libs and RESOLVES the init
 *   symbols, printing what it found — it calls NOTHING. That is non-destructive and is the
 *   correct first emulator step (prove the stack loads + symbols resolve in one process).
 *   --go actually calls the inits IN ORDER; run that ONLY in the emulator, and ONLY when
 *   im.elf is NOT already running (two arbiters/daemons in one system = undefined). The OSAL
 *   message loop (step 8, queue 0x94016a) and the first-view open (step 9, exported
 *   viewManagerIf::openView) are wired below; both inputs are CONFIRMED (docs/RE/subsystems/0008).
 *
 * The full step map (which step is dlsym-able now vs needs an emulator OSAL trace vs must go
 * through libObj's EventManager) is in docs/RUNG2_IMPLEMENTATION_SPEC.md. The one blocking input
 * is the launcher sync-msg-queue id/buffer (im.elf.c:1350 — IDA did not recover its args), which
 * that spec's §4 experiment captures by tracing stock im.elf startup in the emulator.
 *
 * Build: glibc ARM (hosts the native /usr/lib engine libs), a5k-cross toolchain:
 *   arm-linux-gnueabi-gcc -O2 -o engine_host engine_host.c -ldl
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <unistd.h>

/* Launcher OSAL command queue id — CONFIRMED 0x94016a (static recovery, no runtime trace).
 * im.elf main disasm: `ldr r0,[0x9dd0]=0x0094016a` precedes both osal_reg_sync_msg_queue_cb
 * (blx 0x8ea8 @0x9ba2) and — via the global dword_15410 — osal_rcv_msg_tmo (blx 0x8f80 @0x9eaa);
 * reg and rcv provably share the id. Secondary sub-mode queue = 0x920169 (not used here).
 * See docs/RE/subsystems/0008 + RUNG2_IMPLEMENTATION_SPEC.md §4. Override: -DLAUNCHER_Q=0x<id>. */
#ifndef LAUNCHER_Q
#define LAUNCHER_Q 0x94016au
#endif

/* The first view to open at step 9 (viewManagerIf::openView). Undefined by default → step 9 skips
 * (honest). To raise live-view, open a STOCK model-owning engine view — e.g. "view/STLREC" (ViewStlrec
 * owns model/STILL_REC → EE_START → ch51/ch53); our own UI then layers as a route-b overlay (detour
 * vdf + input), NOT a re-implemented framework view. A custom registered view is optional (register via
 * IdSoTable::add + open "@V4xx"). NB: openView DISCARDS its variant arg. subsystems/0009 §2/§4/§5.
 *   e.g.  -DFIRSTVIEW_KEY='"view/STLREC"'  */
/* #define FIRSTVIEW_KEY "view/STLREC" */

/* ---- the ordered bring-up table (docs/RE/subsystems/0007 §a/§b) ---------------------- */

typedef struct { const char *path; int global; } lib_dep_t;

/* step 1 + deps: loaded RTLD_GLOBAL so later libs resolve against them. */
static const lib_dep_t kDeps[] = {
    { "/usr/lib/libosal_uipc.so",       1 },
    { "/usr/lib/libosal_utm.so",        1 },
    /* libosal_ulogio.so DELIBERATELY NOT loaded (SPEC §7.11): its ctor starts the ULOGIOD_MAIN
     * telnet-log daemon, which in the bare sole-owner context makes osal_ulogio.ko flood
     * "BUG: scheduling while atomic: ULOGIOD_MAIN" and degrade the guest into the exception monitor.
     * A symbol cross-check (nm -D) confirms NONE of the libs we load (libosal_uipc/utm, libbackup,
     * libOnDemandLoader, libMWF, arbiter, libObj, libScalarDaemon) reference any symbol ulogio
     * exports — it was only here as part of the stock OSAL preload set. The engine itself logs via
     * the osal_ulogio.ko KERNEL side (insmod ulogio_initfile=), which is independent of this daemon. */
    { "/usr/lib/libbackup.so",          1 },
    { "/usr/lib/libOnDemandLoader.so",  1 },   /* odl_init (step 3 in table order) */
    { "/usr/lib/libMWF.so",             1 },
    { "/usr/lib/arbiter.so",            1 },
    /* libObj NEEDs libusb.so, which references PTPT_fin (defined in libInfraPtpControl.so @0x2d9c,
     * preloaded RTLD_GLOBAL by im.elf at boot). Under RTLD_NOW that reference made libObj's dlopen
     * fail "undefined symbol: PTPT_fin" (first DRY-RUN); under RTLD_LAZY (below) it is a deferred PLT
     * reloc, so libObj loads without it and PTPT_fin binds only if a USB/PTP path is actually called.
     * libInfraPtpControl is NOT preloaded: it cannot load standalone (it itself needs
     * DataflowInfraReceiver::~DataflowInfraReceiver from a deeper PTP chain). If --go aborts on
     * PTPT_fin, preload that full PTP chain then. */
    { "/usr/lib/libObj.so",             1 },   /* hardcoded path, im.elf.c:2957 */
    { "/usr/lib/libScalarDaemon.so",    1 },
    /* libInputServant.so (input_servant_init @0x2a7c) is NOT preloaded: its load-time init registers
     * an OSAL broadcast msgq, opens input device nodes, and installs ISV_sync_cb/dial_cb (static
     * reloc survey: osal_set_msgq_broadcast, open, dial_cb, ISV_sync_cb). Without the live engine
     * that path spins/blocks and hangs the host under QEMU TCG (observed: the stack loads in <25 s
     * without it, then hangs >170 s once it is dlopen'd). So it is loaded only on the --go path,
     * in the kInit loop, after odl/MWF/ABT/infra inits have run. */
    { 0, 0 }
};

/* An init step: the symbol to resolve, which handle it lives in, and the phase. */
typedef struct { const char *sym; const char *lib; const char *note; } init_step_t;

/* step order from subsystems/0007 §a (the IMDB table walk), restricted to what a
 * UI-replacement host needs. input-stack bodies are exported by libObj, except
 * input_servant_init, which lives in libInputServant.so (@0x2a7c). */
static const init_step_t kInit[] = {
    { "odl_init",             "/usr/lib/libOnDemandLoader.so", "on-demand loader" },
    { "MWF_Init",             "/usr/lib/libMWF.so",            "AV object-pin framework" },
    { "ABT_init",             "/usr/lib/arbiter.so",           "arbiter worker (must precede ScalarDaemon)" },
    { "infra_input_init",     "/usr/lib/libObj.so",            "input core" },
    { "infra_indctr_init",    "/usr/lib/libObj.so",            "indicator" },
    { "infra_hotshoe_init",   "/usr/lib/libObj.so",            "hotshoe" },
    { "infra_dial_init",      "/usr/lib/libObj.so",            "dial" },
    { "input_servant_init",   "/usr/lib/libInputServant.so",   "input servant" },
    { "uxengine_init",        "/usr/lib/libObj.so",            "ux engine" },
    { "grm_init",             "/usr/lib/libObj.so",            "graphics resource mgr (in libObj @0x556adc, not a libgrm.so)" },
    { "DDSUserInit",          "/usr/lib/libObj.so",            "DDS" },
    { "udate_init",           "/usr/lib/libObj.so",            "date" },
    { "ScalarDaemon_Init",    "/usr/lib/libScalarDaemon.so",   "SDCom daemon; ABT_reg_resource(0x1540432)" },
    { 0, 0, 0 }
};

typedef void (*init_fn)(void);
typedef int (*osal_reg_sync_fn)(unsigned q, void *buf, void *cb, void *cookie);
typedef int (*osal_rcv_fn)(unsigned q, void *buf, int tmo);
typedef int (*osal_free_fn)(void *msg);

static void *resolve_sym(const char *lib, const char *sym) {
    void *h = dlopen(lib, RTLD_LAZY | RTLD_GLOBAL);
    return h ? dlsym(h, sym) : 0;
}

/* Minimal sync-msg-queue callback: subsystems/0007 §b step 2 only requires that SOME cb is
 * registered for the launcher queue before arbiter PRXY_init / libMWF / most libInfra inits. */
static int launcher_sync_cb(int result) { (void)result; return 0; }

static void *open_dep(const char *path, int global) {
    /* RTLD_LAZY, not RTLD_NOW: im.elf loads the engine libs with lazy function binding. Eager
     * (RTLD_NOW) relocation of the 15.6 MB libObj resolves millions of symbols up front, which under
     * QEMU TCG saturates the CPU for minutes and starves the serial shell. Data relocs still resolve
     * at load, so the PTPT_fin / ux::core::ID::ZERO globals must still be satisfied (deps order). */
    int flags = RTLD_LAZY | (global ? RTLD_GLOBAL : RTLD_LOCAL);
    void *h = dlopen(path, flags);
    if (!h) fprintf(stderr, "  [dep] FAILED %s : %s\n", path, dlerror());
    else    fprintf(stderr, "  [dep] ok     %s\n", path);
    return h;
}

int main(int argc, char **argv) {
    int go = 0, i;
    int ok_deps = 0, n_deps = 0, resolved = 0, n_init = 0, deferred = 0;

    for (i = 1; i < argc; i++)
        if (!strcmp(argv[i], "--go")) go = 1;
        else { fprintf(stderr,
            "usage: engine_host [--go]\n"
            "  default = DRY-RUN: dlopen libs + resolve init symbols, call nothing.\n"
            "  --go    = actually call the inits in order (EMULATOR ONLY, im.elf NOT running).\n");
            return 2; }

    fprintf(stderr, "engine_host: %s (docs/RE/subsystems/0007)\n", go ? "LIVE --go" : "DRY-RUN");

    /* step 1-2: load the co-located engine stack (RTLD_GLOBAL) */
    fprintf(stderr, "== load engine .so (co-located, RTLD_GLOBAL) ==\n");
    for (i = 0; kDeps[i].path; i++) { n_deps++; if (open_dep(kDeps[i].path, kDeps[i].global)) ok_deps++; }

    /* STEP 2: register the launcher sync-msg-queue cb (im.elf.c:1350) — before odl/MWF/ABT.
     * arbiter PRXY_init, libMWF and most libInfra inits depend on it. Needs LAUNCHER_Q (trace). */
    if (go && LAUNCHER_Q) {
        static unsigned char qbuf[512];
        osal_reg_sync_fn reg = (osal_reg_sync_fn)resolve_sym("/usr/lib/libosal_uipc.so", "osal_reg_sync_msg_queue_cb");
        if (reg) { int rc = reg(LAUNCHER_Q, qbuf, (void *)launcher_sync_cb, (void *)(size_t)LAUNCHER_Q);
                   fprintf(stderr, "  [step2] osal_reg_sync_msg_queue_cb(q=%#x) = %d\n", (unsigned)LAUNCHER_Q, rc); }
        else fprintf(stderr, "  [step2] osal_reg_sync_msg_queue_cb unresolved\n");
    } else if (go) {
        fprintf(stderr, "  [step2] SKIP sync-cb: LAUNCHER_Q not captured — build -DLAUNCHER_Q=<id> from trace (RUNG2_SPEC §4); --go incomplete without it\n");
    }

    /* resolve (and in --go, call) the init symbols in order */
    fprintf(stderr, "== init steps (order = IMDB table) ==\n");
    for (i = 0; kInit[i].sym; i++) {
        void *h, *p;
        /* libInputServant's load-time init needs the live engine (see kDeps note): dlopen it only
         * under --go, after the inits above have run; in DRY-RUN just record it as deferred. */
        int go_only = (strcmp(kInit[i].lib, "/usr/lib/libInputServant.so") == 0);
        if (go_only && !go) {
            fprintf(stderr, "  [init] deferred %-16s (%s) — %s; dlopen'd only at --go\n",
                    kInit[i].sym, kInit[i].lib, kInit[i].note);
            deferred++;
            continue;
        }
        n_init++;
        h = dlopen(kInit[i].lib, RTLD_LAZY | RTLD_GLOBAL);  /* already loaded → just a handle */
        p = h ? dlsym(h, kInit[i].sym) : 0;
        if (!p) { fprintf(stderr, "  [init] MISSING %-18s (%s) — %s\n", kInit[i].sym, kInit[i].lib, kInit[i].note); continue; }
        resolved++;
        if (!go) { fprintf(stderr, "  [init] resolved %-16s @%p  %s\n", kInit[i].sym, p, kInit[i].note); continue; }
        fprintf(stderr, "  [init] CALL %-18s %s\n", kInit[i].sym, kInit[i].note);
        ((init_fn)p)();                                     /* step 3/4/5: run it */
    }

    fprintf(stderr, "== summary: deps %d/%d, init syms resolved %d/%d (%d deferred to --go) ==\n",
            ok_deps, n_deps, resolved, n_init, deferred);

    if (!go) {
        fprintf(stderr, "DRY-RUN done. Re-run with --go in the emulator (im.elf stopped) to bring the stack up.\n");
        return (ok_deps == n_deps && resolved == n_init) ? 0 : 1;
    }

    /* STEP 8: OSAL message-dispatch loop (bounded; stop via /android/a5k/stop).
     * STEP 9: open our first view — ONE exported viewManagerIf::openView call (CONFIRMED). It builds
     * Event(globalEventId=0x11012001, cat=4) + param#6=IdGenerator::Get(name) + param#0x1A=name, then
     * EventManager::push → sub_70BF90 → SET_A + EE_START + VDF liveview (the whole menu/0008 cascade,
     * inside libObj). First-view engine target = modelId 2 (SCALAR_CAMERA). s_postEventFunc (sub_38D14C)
     * is already installed by the ScalarBase ctor at step 6 — do NOT re-register it. (subsystems/0008) */
    if (LAUNCHER_Q) {
        static unsigned char mbuf[512];
        osal_rcv_fn  rcv  = (osal_rcv_fn) resolve_sym("/usr/lib/libosal_uipc.so", "osal_rcv_msg_tmo");
        osal_free_fn freem = (osal_free_fn)resolve_sym("/usr/lib/libosal_uipc.so", "osal_free_msg");
        if (!rcv) { fprintf(stderr, "engine_host: osal_rcv_msg_tmo unresolved — cannot run OSAL loop.\n"); return 1; }

#ifdef FIRSTVIEW_KEY
        {   /* step 9: open the first view (exported symbol; mangled name is mandatory). openView is
             * effectively STATIC — its real ABI is (r0=name, r1=variant), NO `this` (it pushes to the
             * GLOBAL ViewManager; subsystems/0009 §1/§5). An earlier version prepended a dummy self,
             * which shifted name into r0=NULL and crashed at IdGenerator::Get `ldrb r3,[r0]`
             * (libObj+0x37DCC4; confirmed by RE + the fault regs r0=0, r1=&"view/STLREC"=0x8e30 —
             * SPEC §7.13/§7.14). The int variant arg is discarded by openView → pass 0. */
            typedef int (*openview_fn)(const char *name, int variant);
            openview_fn ov = (openview_fn)resolve_sym("/usr/lib/libObj.so", "_ZN13viewManagerIf8openViewEPKci");
            if (ov) { int rc = ov(FIRSTVIEW_KEY, 0);   /* r0=name, r1=variant */
                      fprintf(stderr, "  [step9] viewManagerIf::openView(\"%s\")=%d -> Event 0x11012001 -> push -> (model-owning view) SET_A/EE_START/VDF\n", FIRSTVIEW_KEY, rc); }
            else fprintf(stderr, "  [step9] viewManagerIf::openView symbol unresolved\n");
        }
#else
        fprintf(stderr, "  [step9] SKIP first-view open: build -DFIRSTVIEW_KEY='\"view/STLREC\"' (a stock model-owning engine view) to raise live-view. openView is CONFIRMED exported @libObj 0x394a1c (subsystems/0009).\n");
#endif

        fprintf(stderr, "engine_host: OSAL loop on q=%#x (step 8). stop=/android/a5k/stop\n", (unsigned)LAUNCHER_Q);
        for (;;) {
            if (access("/android/a5k/stop", F_OK) == 0) { fprintf(stderr, "engine_host: stop file seen, exiting loop.\n"); break; }
            if (rcv(LAUNCHER_Q, mbuf, 1000) == 0 && freem) freem(mbuf);   /* 1s tmo; free handled msg */
        }
    } else {
        fprintf(stderr, "engine_host: stack up (--go). OSAL loop skipped (LAUNCHER_Q=0); set -DLAUNCHER_Q=0x94016a.\n");
    }
    return 0;
}
