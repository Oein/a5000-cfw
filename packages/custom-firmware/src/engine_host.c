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
 *   -DOSAL_ENGINE_THREAD runs --go on a native worker (SPEC §7.49.88).
 *   -DGS_INIT starts the native WindowServer (SPEC §7.49.90).
 *   -DPUSHEV_TEST with -DAPPFW_INIT reports native model state and needs -lrt.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <unistd.h>
#include <signal.h>
#include <stdint.h>
#include <time.h>

#ifdef NATIVE_MECHANICAL_SHUTDOWN
#include "native_shutdown.h"
#ifdef NATIVE_SERVICES
#include "native_services.h"
#endif
#if !defined(SD_GUARD_STARTUP_TEST) || !defined(ROOT_POWER_VIEW_TEST) || !defined(REPLACEMENT_UI_TEST) || !defined(STLREC_TEST) || !defined(MEDIA_POWER_MANAGER_STARTUP) || !defined(CAMERA_BACKGROUND_STARTUP)
#error "NATIVE_MECHANICAL_SHUTDOWN needs the guarded replacement profile"
#endif
static int shutdown_ui_ready;
static int shutdown_sd_owner_ready;
#endif

#if defined(SD_GUARD_ENROLL_TEST) && (!defined(MEDIA_STACK) || !defined(MEDIA_SALVAGE_TEST) || !defined(MEDIA_FUSE_TEST) || !defined(SD_GUARD_STARTUP_TEST) || !defined(APPFW_INIT))
#error "SD_GUARD_ENROLL_TEST needs the guarded media and appFw startup profile"
#endif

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
#ifdef MEDIA_STACK
    /* SPEC §7.49.70-71: the MEDIA_CONFIG sync-msg channel (well-known queue 0xcf016d) is serviced by the
     * media/mpr subsystem stack that engine_host does NOT load — libInfraMediaDetect/Mount run receive-loop
     * threads on that channel (StartThreads: SetSendId(0xcf016d)+osal_reg_msg_queue_cb+osal_rcv_msg_tmo).
     * §7.49.8 dismissed loading this stack on STATIC grounds only; §7.49.9 never actually loaded it. Load it
     * (RTLD_GLOBAL, as stock's preload set does) so its inits can register/own the queue. Opt-in only. */
    { "/usr/lib/libInfraMediaCommon.so", 1 },
    { "/usr/lib/libInfraMediaDetect.so", 1 },
    { "/usr/lib/libInfraMediaMount.so",  1 },
#ifdef MEDIA_SALVAGE_TEST
    /* Native startup binds libObj's kikilog_set_notify_cb. */
    { "/usr/lib/libInfraKikiLogGenerator.so", 1 },
#endif
#endif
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
#ifdef INFRA_LANC_STARTUP
    /* The stock launcher retains the native Lanc instance for its lifetime. */
    { "infra_lanc_init",      "/usr/lib/libObj.so",            "Lanc" },
#endif
    { "input_servant_init",   "/usr/lib/libInputServant.so",   "input servant" },
    { "uxengine_init",        "/usr/lib/libObj.so",            "ux engine" },
    { "grm_init",             "/usr/lib/libObj.so",            "graphics resource mgr (in libObj @0x556adc, not a libgrm.so)" },
#ifdef GS_INIT
    { "gs_init",              "/usr/lib/libObj.so",            "stock graphics server (after grm_init)" },
#endif
    { "DDSUserInit",          "/usr/lib/libObj.so",            "DDS" },
    { "udate_init",           "/usr/lib/libObj.so",            "date" },
    { "ScalarDaemon_Init",    "/usr/lib/libScalarDaemon.so",   "SDCom daemon; ABT_reg_resource(0x1540432)" },
    { 0, 0, 0 }
};

typedef void (*init_fn)(void);
typedef int (*osal_sync_callback_fn)(const void *msg);
typedef int (*osal_reg_sync_fn)(unsigned q, void *buf, osal_sync_callback_fn cb, void *cookie);
typedef int (*osal_rcv_fn)(unsigned q, void **msg, int tmo);
typedef int (*osal_free_fn)(unsigned q, void *msg);

static void receive_launcher_message(osal_rcv_fn receive, osal_free_fn release, int timeout) {
    void *msg = NULL;
    if (receive(LAUNCHER_Q, &msg, timeout) == 0 && msg) {
#ifdef LAUNCHER_TRACE
        fprintf(stderr, "  [launcher] async command %#x\n", *(const unsigned *)msg);
        int rc = release(LAUNCHER_Q, msg);
        if (rc) fprintf(stderr, "  [launcher] OSAL message release failed (%d)\n", rc);
#else
        release(LAUNCHER_Q, msg);
#endif
    }
}

static void *resolve_sym(const char *lib, const char *sym) {
    void *h = dlopen(lib, RTLD_LAZY | RTLD_GLOBAL);
    return h ? dlsym(h, sym) : 0;
}

/* Minimal sync-msg-queue callback: subsystems/0007 §b step 2 only requires that SOME cb is
 * registered for the launcher queue before arbiter PRXY_init / libMWF / most libInfra inits. */
static int launcher_sync_cb(const void *msg) {
#ifdef NATIVE_SERVICES
    /* Stock returns the result in the message itself: word 0 command, half-word at +4 member,
     * word 3 requester. */
    unsigned *request = (unsigned *)msg;
    if (request && (request[0] == 0x940021 || request[0] == 0x940022)) {
        unsigned member = *(const uint16_t *)&request[1];
        request[1] = request[0] == 0x940021 ? native_services_load(member, request[3])
                                            : native_services_unload(member, request[3]);
        return 0;
    }
#endif
#ifdef LAUNCHER_TRACE
    if (msg) {
        unsigned command = *(const unsigned *)msg;
        if (command == 0x940021 || command == 0x940022) {
            unsigned member = *(const uint16_t *)((const char *)msg + 4);
            fprintf(stderr, "  [launcher] sync command %#x member %#x\n", command, member);
        } else {
            fprintf(stderr, "  [launcher] sync command %#x\n", command);
        }
    }
#else
    (void)msg;
#endif
    return 0;
}

#ifdef VDF_CONNECT
/* ===== step 10: VDF live-view CONNECT/CONFIGURE (SPEC §7.16/§7.18, display/0010 §4) =====
 * Issue the scenario_run case-33 message set so the VDF port grm_init creates has a CONNECTED
 * downstream BEFORE the (gated) engine fires a frame into it — the §7.15 grm_dn_vdf_if crash is
 * exactly that unconnected FIRE. Byte layouts are from the decompiled scene (SPEC §7.16); the
 * 20-byte dataflow wire header (sig 0xA09C73E0) is built by DataflowInfraMsg::SetDataflowMsg —
 * do NOT hand-roll it. SetEE/scn_mode (engine frame-start) stay LAST (openView's cascade, step 9).
 *
 *  !!! UNVALIDATED SCAFFOLD (not built by default; -DVDF_CONNECT to enable) !!!
 *  Open assumptions to confirm with a working OSAL trace (fix a5ktrace task->mm offset first, §7.18):
 *    (a) VDF payload field WIDTHS — coded here as BYTES at buf+8 per the "01 0A 00 00 (v5=1,v6=10)"
 *        reading; could be dwords.  (b) DataflowInfraMsg/Sender/Receiver object SIZES (over-allocated
 *        256 B each).  (c) member-call ABI (this in r0).  (d) that issuing PinConnect right after
 *        grm_init wins the race vs the engine's first FIRE. */
#define DFF "/usr/lib/dataflowInfraFramework.so"
typedef void (*df_ctor_fn)(void *self);
typedef int  (*df_setmsg_fn)(void *self, void *buf, unsigned short size);
typedef int  (*df_setid_fn)(void *self, unsigned id);
typedef int  (*df_send_fn)(void *self, unsigned dest, void *msg);
typedef int  (*df_recv_fn)(void *self, unsigned myid, void *msg, unsigned long tmo);
typedef int  (*osal_did_fn)(int a, int b, unsigned *out);

static unsigned char g_sender[256], g_recv[256], g_msg[256], g_rmsg[256];
static df_ctor_fn   df_msg_ctor, df_snd_ctor, df_rcv_ctor;
static df_setmsg_fn df_msg_set;
static df_setid_fn  df_msg_reply, df_msg_src;
static df_send_fn   df_snd_async;
static df_recv_fn   df_rcv_async;

static int vdf_resolve(void) {
    df_msg_ctor  = (df_ctor_fn) resolve_sym(DFF, "_ZN16DataflowInfraMsgC1Ev");
    df_snd_ctor  = (df_ctor_fn) resolve_sym(DFF, "_ZN19DataflowInfraSenderC1Ev");
    df_rcv_ctor  = (df_ctor_fn) resolve_sym(DFF, "_ZN21DataflowInfraReceiverC1Ev");
    df_msg_set   = (df_setmsg_fn)resolve_sym(DFF, "_ZN16DataflowInfraMsg14SetDataflowMsgEPvt");
    df_msg_reply = (df_setid_fn) resolve_sym(DFF, "_ZN16DataflowInfraMsg10SetReplyIdEj");
    df_msg_src   = (df_setid_fn) resolve_sym(DFF, "_ZN16DataflowInfraMsg8SetSrcIdEj");
    df_snd_async = (df_send_fn)  resolve_sym(DFF, "_ZN19DataflowInfraSender9SendASyncEjP16DataflowInfraMsg");
    df_rcv_async = (df_recv_fn)  resolve_sym(DFF, "_ZN21DataflowInfraReceiver12ReceiveASyncEjP16DataflowInfraMsgm");
    return df_msg_ctor && df_snd_ctor && df_rcv_ctor && df_msg_set &&
           df_msg_reply && df_msg_src && df_snd_async && df_rcv_async;
}

/* §7.21: a missing PinConnect ack must NOT hang bring-up. The pin-mgr may not reply in the
 * re-host, and the connect registers on the async SEND regardless — so the reply wait is finite
 * (1 s) and purely diagnostic. Both rc values are logged to locate any ABI/queue fault. */
#ifndef VDF_REPLY_TMO
#define VDF_REPLY_TMO 1000ul
#endif
static void vdf_send(unsigned myid, unsigned dest, void *buf, unsigned short size, int want_reply) {
    df_msg_ctor(g_msg);
    df_msg_set(g_msg, buf, size);
    df_msg_reply(g_msg, myid);
    df_msg_src(g_msg, myid);
    int sr = df_snd_async(g_sender, dest, g_msg);
    fprintf(stderr, "  [vdf]   SendASync dest=%#x size=%u rc=%d\n", dest, size, sr);
    if (want_reply) {
        df_msg_ctor(g_rmsg);
        int rr = df_rcv_async(g_recv, myid, g_rmsg, VDF_REPLY_TMO);
        fprintf(stderr, "  [vdf]   ReceiveASync rc=%d (tmo=%lu)\n", rr, (unsigned long)VDF_REPLY_TMO);
    }
}

static void vdf_bringup(void) {
    osal_did_fn did = (osal_did_fn)resolve_sym("/usr/lib/libosal_uipc.so", "osal_dynamic_id");
    unsigned myid = 0;
    if (did) did(42, 220, &myid);
    fprintf(stderr, "  [vdf] osal_dynamic_id -> myid=%#x\n", myid);
    if (!vdf_resolve()) { fprintf(stderr, "  [vdf] dataflow symbols unresolved — abort\n"); return; }
    df_snd_ctor(g_sender); df_rcv_ctor(g_recv);

    /* 1. PinConnect (0x28) -> pin-mgr 0x50004; SRC{0,2,0,0x50004} DST{0,1,0,0x59000E}; reply 0x8001 */
    {   unsigned char b[0x28]; memset(b, 0, sizeof b);
        unsigned short *h = (unsigned short *)b; unsigned *d = (unsigned *)b;
        h[0] = 0x1000; h[1] = 1; h[2] = 0x28; h[3] = 2;        /* msgId,ver,size,class */
        d[2] = 0; d[3] = 2; d[4] = 0; d[5] = 0x50004u;         /* SRC desc @0x08 */
        d[6] = 0; d[7] = 1; d[8] = 0; d[9] = 0x59000Eu;        /* DST desc @0x18 */
        vdf_send(myid, 0x50004u, b, 0x28, 1);
        fprintf(stderr, "  [vdf] 1 PinConnect -> 0x50004\n"); }

    /* VDF configure -> 0x59000E: header {0x2001,msgId,0x80,1} + byte payload @+8 (assumption a) */
#define VDFMSG(mid, reply, ...) do { \
        unsigned char b[0x80]; memset(b, 0, sizeof b); \
        unsigned short *h = (unsigned short *)b; \
        h[0] = 0x2001; h[1] = (mid); h[2] = 0x80; h[3] = 1; \
        unsigned char pay[] = { __VA_ARGS__ }; memcpy(b + 8, pay, sizeof pay); \
        vdf_send(myid, 0x59000Eu, b, 0x80, (reply)); \
        fprintf(stderr, "  [vdf]   VDF cfg msgId=%#x\n", (unsigned)(mid)); \
    } while (0)
    VDFMSG(0x400, 1, 1, 1, 4, 0, 0);                              /* SetPathVDF */
    VDFMSG(0x100, 1, 1, 0, 0, 0);                                 /* SetEEPanelOutOn panel=1,evf=0 */
    VDFMSG(0x301, 1, 1, 0, 0, 0, 0, 0, 0x7f, 0xc8, 0xc8);         /* Panel mute off */
    VDFMSG(0x102, 1, 1, 0x0a, 0, 0);                              /* Brightness */
    VDFMSG(0x104, 0, 1, 7, 0, 0);                                 /* Color (no reply) */
#undef VDFMSG
    fprintf(stderr, "  [vdf] connect/configure set issued (SetEE/scn_mode deferred to openView cascade)\n");
}
#endif /* VDF_CONNECT */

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

#if defined(APPFW_INIT) && defined(PUSHEV_TEST)
static void report_native_config(void) {
    const char *lib = "/usr/lib/libObj.so";
    typedef void *(*get_config_fn)(void);
    get_config_fn get_app_config = (get_config_fn)resolve_sym(lib, "getConfig");
    get_config_fn get_model_config = (get_config_fn)resolve_sym(lib, "getModelConfig");
    void **event_manager_slot = (void **)resolve_sym(lib, "g_pEvtMgr");
    if (!get_app_config || !get_model_config || !event_manager_slot) {
        fprintf(stderr, "  [native-config] required libObj symbols unavailable\n");
        return;
    }

    void *app = get_app_config();
    void *model = get_model_config();
    void *app_model = app ? *(void **)((char *)app + 0x08) : NULL;
    void *utility = app ? *(void **)((char *)app + 0x10) : NULL;
    void *model_utility = model ? *(void **)((char *)model + 0x04) : NULL;
    void *event_manager = *event_manager_slot;
    void *utility_event = utility ? *(void **)((char *)utility + 0x04) : NULL;
    int matches = model && model == app_model && utility &&
                  utility == model_utility && event_manager &&
                  event_manager == utility_event && utility != event_manager;

    fprintf(stderr, "  [native-config] app=%p model=%p app_model=%p utility=%p model_utility=%p "
                    "event_manager=%p utility_event=%p aliases=%s\n",
            app, model, app_model, utility, model_utility,
            event_manager, utility_event, matches ? "match" : "incomplete");
}
#endif

#if defined(OSAL_ENGINE_THREAD) && defined(APPFW_INIT) && defined(STLREC_TEST)
static int wait_view_manager(void *open_view, osal_rcv_fn rcv, osal_free_fn freem) {
    Dl_info info;
    uintptr_t entry = (uintptr_t)open_view & ~(uintptr_t)1;
    if (!dladdr(open_view, &info) || entry - (uintptr_t)info.dli_fbase != 0x394a1c) {
        fprintf(stderr, "  [stlrec] unsupported libObj view-manager layout\n");
        return 0;
    }
    const uint16_t *code = (const uint16_t *)entry;
    if (code[0] != 0xb580 || code[1] != 0xaf00 || code[2] != 0xf7ff || code[3] != 0xff90) {
        fprintf(stderr, "  [stlrec] unsupported libObj openView entry\n");
        return 0;
    }

    /* Firmware 1.10 openView follows the published ViewManager to its EventManager. */
    void *volatile *view_manager = (void *volatile *)((char *)info.dli_fbase + 0xeeddd8);
    int i;
    for (i = 0; i < 150; i++) {
        void *manager = *view_manager;
        if (manager && *(void *volatile *)((char *)manager + 0x10)) {
            fprintf(stderr, "  [stlrec] native ViewManager ready\n");
            return 1;
        }
        if (access("/android/a5k/stop", F_OK) == 0) break;
        receive_launcher_message(rcv, freem, 100);
        usleep(100000);
    }
    fprintf(stderr, "  [stlrec] native ViewManager unavailable, skipping view request\n");
    return 0;
}
#endif

#if defined(SD_GUARD_STARTUP_TEST) && defined(MEDIA_STACK) && defined(APPFW_INIT)
/* Keep the native root-device reference alive across the normal ModelMedia mount. */
static void *retained_sd_card;

static int wait_for_sd_guard(void) {
    typedef int (*media_open_fn)(const char *, int, void **);
    media_open_fn open_media = (media_open_fn)resolve_sym(
        "/usr/lib/libInfraMediaCommon.so", "mcmn_drv_open");
    int i, result = open_media ? open_media("/dev/mmca", 0, &retained_sd_card) : -1;
    if (result || !retained_sd_card) {
        fprintf(stderr, "  [sd-guard] native SD open failed (%d)\n", result);
        return 0;
    }
    fprintf(stderr, "  [sd-guard] native SD ready; waiting for the guard and settings reload\n");
    for (i = 0; i < 600; i++) {
        char nonce[32], token[32], status[512];
        FILE *file = fopen("/android/a5k/early-sd.ready", "r");
        if (file) {
            int valid = fgets(nonce, sizeof nonce, file) &&
                        strspn(nonce, "0123456789abcdef") == 16 &&
                        nonce[16] == '\n' && nonce[17] == '\0';
            fclose(file);
            if (valid) {
                snprintf(token, sizeof token, " nonce=%.16s ", nonce);
                file = fopen("/proc/a5k_emunand", "r");
                if (file) {
                    int ready = fgets(status, sizeof status, file) &&
                                !strncmp(status, "state=UP sub=- ", 15) &&
                                strstr(status, token) && strstr(status, " usb=idle ") &&
                                strstr(status, " format=idle ");
                    fclose(file);
                    if (ready) {
#ifdef NATIVE_MECHANICAL_SHUTDOWN
                        native_shutdown_set_nonce(nonce);
#endif
                        return 1;
                    }
                }
            }
        }
        usleep(200000);
    }
    fprintf(stderr, "  [sd-guard] preparation timed out before appFw startup\n");
    return 0;
}
#endif

#if defined(REPLACEMENT_UI_TEST) && defined(STLREC_TEST)
typedef int (*replacement_mode_fn)(void);

static int (*ui_media_repair)(void);

/* Before the stock shooting view opens: the UI library keeps the stock screen and menu keys back until it draws. */
static void hold_stock_screen(const char *path) {
    void *ui = path && path[0] == '/' ? dlopen(path, RTLD_NOW | RTLD_LOCAL) : NULL;
    int (*hold)(void) = ui ? (int (*)(void))dlsym(ui, "a5k_ui_hold_v1") : NULL;
    if (hold) fprintf(stderr, "  [ui] stock screen held: %d\n", hold());
}

static void start_replacement_ui(const char *path) {
    void *ui = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!ui) {
        fprintf(stderr, "  [ui] dlopen failed: %s\n", dlerror());
        return;
    }
    int (*start)(void) = (int (*)(void))dlsym(ui, "a5k_ui_start_v1");
    ui_media_repair = (int (*)(void))dlsym(ui, "a5k_ui_media_repair_v1");
    if (start)
#ifdef NATIVE_MECHANICAL_SHUTDOWN
    {
        void (*set_shutdown_status)(int (*)(void)) =
            (void (*)(int (*)(void)))dlsym(ui, "a5k_ui_set_shutdown_status_v1");
        if (set_shutdown_status) set_shutdown_status(native_shutdown_mechanical_refused);
        int rc = start();
        fprintf(stderr, "  [ui] start returned %d\n", rc);
        shutdown_ui_ready = rc == 0;
        if (shutdown_ui_ready) {
            shutdown_ui_quiesce_fn quiesce =
                (shutdown_ui_quiesce_fn)dlsym(ui, "a5k_ui_quiesce_v1");
            native_shutdown_set_ui_quiesce(quiesce);
            if (!quiesce) fprintf(stderr, "  [ui] legacy UI has no shutdown quiesce export\n");
#ifdef NATIVE_SERVICES
            native_services_set_storage_gate((storage_gate_fn)dlsym(ui, "a5k_ui_usb_storage_gate_v1"));
#endif
        }
    }
#else
        fprintf(stderr, "  [ui] start returned %d\n", start());
#endif
    else
        fprintf(stderr, "  [ui] start export unavailable\n");
    /* Keep the module mapped for its worker's lifetime. */
}
#endif

#if defined(SD_GUARD_STARTUP_TEST) && defined(MEDIA_STACK) && defined(APPFW_INIT) && defined(STLREC_TEST)
#ifdef SD_GUARD_ENROLL_TEST
static int startup_sd_owner_ready;
#endif

static void hand_off_sd_owner(void) {
    typedef int (*media_close_fn)(void *);
    media_close_fn close_media = (media_close_fn)resolve_sym(
        "/usr/lib/libInfraMediaCommon.so", "mcmn_drv_close");
    int i;
    if (!retained_sd_card || !close_media) return;
    for (i = 0; i < 100; i++) {
        if (!access("/android/mnt/sdcard/A5K/SETTING.IMG", R_OK)) {
#ifdef SD_GUARD_ENROLL_TEST
            int result = close_media(retained_sd_card);
            startup_sd_owner_ready = result == 0;
#ifdef NATIVE_MECHANICAL_SHUTDOWN
            shutdown_sd_owner_ready = result == 0;
#endif
            fprintf(stderr, "  [sd-guard] release startup media handle: %d\n", result);
#elif defined(NATIVE_MECHANICAL_SHUTDOWN)
            int rc = close_media(retained_sd_card);
            fprintf(stderr, "  [sd-guard] release startup media handle: %d\n", rc);
            shutdown_sd_owner_ready = rc == 0;
#else
            fprintf(stderr, "  [sd-guard] release startup media handle: %d\n", close_media(retained_sd_card));
#endif
            retained_sd_card = NULL;
            return;
        }
        usleep(100000);
    }
    fprintf(stderr, "  [sd-guard] waiting for native media ownership timed out\n");
}
#endif

#ifdef SD_GUARD_ENROLL_TEST
typedef void (*repair_list_fn)(void *);
typedef int (*repair_model_fn)(const char *, int, void *, const void *);
typedef const void *(*repair_get_fn)(const void *, unsigned long, unsigned long);
typedef int (*repair_open_fn)(const char *, int);
enum {
    REPAIR_PARAM_INT = 1,
    REPAIR_PARAM_BOOL = 5,
    REPAIR_PARAM_VALUE_OFFSET = 12,
};
struct native_repair_api {
    repair_list_fn init;
    repair_list_fn done;
    repair_model_fn model;
    repair_get_fn get;
    repair_open_fn open;
};

static int read_repair_parameter(const struct native_repair_api *api, const char *model, int selector,
                                 unsigned long id, unsigned long type, int *value) {
    uint32_t list[8] = {0};
    api->init(list);
    const unsigned char *entry = api->model(model, selector, list, NULL) ? api->get(list, id, type) : NULL;
    int found = entry != NULL;
    if (found) {
        if (type == REPAIR_PARAM_BOOL)
            *value = entry[REPAIR_PARAM_VALUE_OFFSET];
        else
            memcpy(value, entry + REPAIR_PARAM_VALUE_OFFSET, sizeof(*value));
    }
    api->done(list);
    return found;
}

static int try_native_media_repair(unsigned return_token) {
    if (access("/android/mnt/sdcard/A5K/SETTING.IMG", R_OK) != 0)
        return 0;
    static struct native_repair_api api;
    if (!api.open) {
        const char *lib = "/usr/lib/libObj.so";
        api.init = (repair_list_fn)resolve_sym(lib, "_ZN9ParamListC1Ev");
        api.done = (repair_list_fn)resolve_sym(lib, "_ZN9ParamListD1Ev");
        api.model = (repair_model_fn)resolve_sym(lib, "_ZN13viewManagerIf12getModelInfoEPKciP9ParamListPKS2_");
        api.get = (repair_get_fn)resolve_sym(lib, "_ZNK9ParamList3getEmm");
        api.open = (repair_open_fn)resolve_sym(lib, "_ZN13viewManagerIf8openViewEPKci");
        if (!api.init || !api.done || !api.model || !api.get || !api.open) {
            fprintf(stderr, "  [auto-repair] native repair API unavailable\n");
            return 1;
        }
    }

    int repair = -1, salvage = -1, root = -1;
    int media_read = read_repair_parameter(&api, "model/MEDIA", 0x47, 0x47, REPAIR_PARAM_BOOL, &repair);
    int salvage_read = read_repair_parameter(&api, "model/MEDIA", 0x46, 0x46, REPAIR_PARAM_BOOL, &salvage);
    int root_read = read_repair_parameter(&api, "model/ROOT", 5, 0x103, REPAIR_PARAM_INT, &root);
    if (!media_read || !salvage_read || !root_read)
        return 0;

#ifdef NATIVE_MECHANICAL_SHUTDOWN
    if (return_token) {
        int recovering = -1;
        if (repair != 0 || salvage != 1 || root != 2 ||
            !read_repair_parameter(&api, "model/MEDIA", 0x45, 0x45, REPAIR_PARAM_BOOL, &recovering) ||
            recovering != 0 || native_shutdown_verified_return() != return_token)
            return 0;
        /* Native root state 1 misses the media event's salvage action. Ask
         * the firmware to show its confirmation after the owner verifies return. */
        api.open("view/SALVAGERESTORE", 0);
        fprintf(stderr, "  [salvage] requested native confirmation for card return %u\n", return_token);
        return 1;
    }
#else
    (void)return_token;
#endif
    if (repair != 1 || salvage != 0 || root == 1)
        return 0;

    if (ui_media_repair) {
        ui_media_repair();
        fprintf(stderr, "  [auto-repair] handed to the replacement UI\n");
        return 1;
    }
    int result = api.open("view/AUTOREPAIR", 1);
    fprintf(stderr, "  [auto-repair] requested native confirmation (openView returned %d)\n", result);
    return 1;
}
#endif

static int run_engine(int go) {
    int i;
#if defined(REPLACEMENT_UI_TEST) && defined(STLREC_TEST)
    const char *pending_ui = NULL;
    replacement_mode_fn ui_mode = NULL;
#endif
    int ok_deps = 0, n_deps = 0, resolved = 0, n_init = 0, deferred = 0;

    fprintf(stderr, "engine_host: %s (docs/RE/subsystems/0007)\n", go ? "LIVE --go" : "DRY-RUN");

    /* step 1-2: load the co-located engine stack (RTLD_GLOBAL) */
    fprintf(stderr, "== load engine .so (co-located, RTLD_GLOBAL) ==\n");
    for (i = 0; kDeps[i].path; i++) { n_deps++; if (open_dep(kDeps[i].path, kDeps[i].global)) ok_deps++; }

    /* STEP 2: register the launcher sync-msg-queue cb (im.elf.c:1350) — before odl/MWF/ABT.
     * arbiter PRXY_init, libMWF and most libInfra inits depend on it. Needs LAUNCHER_Q (trace). */
    if (go && LAUNCHER_Q) {
        static unsigned char qbuf[512];
        osal_reg_sync_fn reg = (osal_reg_sync_fn)resolve_sym("/usr/lib/libosal_uipc.so", "osal_reg_sync_msg_queue_cb");
        if (reg) { int rc = reg(LAUNCHER_Q, qbuf, launcher_sync_cb, (void *)(size_t)LAUNCHER_Q);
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

    /* Trace aid (SPEC §7.27): with EH_TRACE_DELAY_MS set, pause here — after all dlopen+inits, before the
     * self-gate/openView cascade — so a5ktrace's ~500 ms fn= reload instruments the cascade's one-shot blocks
     * BEFORE their first (only) execution. No effect unless the env var is present; harmless in production. */
    { const char *d = getenv("EH_TRACE_DELAY_MS");
      if (d) { unsigned ms = (unsigned)strtoul(d, 0, 10);
               fprintf(stderr, "== trace delay %u ms (EH_TRACE_DELAY_MS) ==\n", ms);
               usleep((useconds_t)ms * 1000u); } }

#ifdef VDF_CONNECT
    /* step 10 (SPEC §7.18 recipe): connect/configure the VDF port right after grm_init, BEFORE the
     * gated engine fires a frame into it (the §7.15 unconnected-FIRE crash). openView (step 9) then
     * runs its SET_A/EE_START cascade with the port already connected. UNVALIDATED — see vdf_bringup. */
    if (go) { fprintf(stderr, "== step10: VDF connect/configure (-DVDF_CONNECT) ==\n"); vdf_bringup(); }
#endif

#ifdef SELF_GATE
    /* §7.21 route-2: the engine is still PARKED (liro gated OFF at launch), so the inits + vdf_bringup
     * ran and CONNECTED the VDF port with no engine thread firing into it. NOW release entry_main: the
     * engine's tasks start AFTER the port is connected, so the first FIRE finds a valid completion
     * callback instead of the §7.15 unconnected-FIRE crash. openView (step 9) then drives the view on the
     * now-live engine. Requires launching with liro PARKED (no external `echo go > /proc/liro/start`). */
    if (go) {
        fprintf(stderr, "== self-gate: release engine (entry_main) via /proc/liro/start ==\n");
        FILE *gf = fopen("/proc/liro/start", "w");
        if (gf) { fputs("go\n", gf); fclose(gf); fprintf(stderr, "  [gate] wrote 'go' to /proc/liro/start\n"); }
        else     fprintf(stderr, "  [gate] fopen /proc/liro/start failed (liro not loaded?)\n");
        usleep(400 * 1000);  /* let entry_main spawn the engine tasks before openView */
    }
#endif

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
        osal_rcv_fn  rcv  = (osal_rcv_fn) resolve_sym("/usr/lib/libosal_uipc.so", "osal_rcv_msg_tmo");
        osal_free_fn freem = (osal_free_fn)resolve_sym("/usr/lib/libosal_uipc.so", "osal_free_msg");
        if (!rcv || !freem) { fprintf(stderr, "engine_host: launcher receive or free API unresolved\n"); return 1; }

#ifdef PREAPPFW_INIT
        {   /* SPEC §7.49.8: the IMDB golden order (recovered from libIMDB) runs several infra inits BEFORE
             * Application_System_Init that engine_host's 13-entry kInit omits — chiefly InfraAvbbc_Init
             * (AVBBC = the subcpu engine channel, flagged a prerequisite) and Selector_init, both exported by
             * the already-loaded libObj.so. Hypothesis (§7.49.8): with AVBBC uninitialized the model-manager
             * cannot complete its handshake with the live subcpu engine, so per-model ACTIVATION (FUN_003325dc
             * -> ModelConfig::realize etc.) never dispatches -> MEDIA_CONFIG msgq servicer unregistered (-1020)
             * and no object-create. Stock runs InfraAvbbc_Init in its init group because the subcpu is already
             * live at boot; engine_host keeps the subcpu PARKED until the SELF_GATE release just above, so we
             * call it HERE (engine now live, still before appFw). void(void) per the uniform IMDB .init ABI. */
            /* §7.49.75: §7.49.74 proved loading the media-DETECT libs (SENDERS to queue 0xcf016d) does NOT
             * clear -1020. RE_UI_BRINGUP + §7.49.8 identify the ACTUAL MEDIA_CONFIG servicer as the i1 init group
             * InfraMediaConfig_Init/InfraStillPool_Init/InfraDatabase_Init — all libObj exports (already loaded),
             * and the thing that owns "0xCF016D (MediaConfig GetMediaInfo)". §7.49.9 only tested InfraAvbbc_Init+
             * Selector_init, never this group. In stock these run host-side (im.elf) and satisfy the subcpu's
             * cross-CPU sync-msg — so calling them here is the correctly-targeted test of clearing -1020. void ABI. */
            /* §7.49.76: §7.49.75 cleared -1020 but left "Unknown Attribute:0xA" — the host InfraMediaConfig
             * servicer does not recognize media attribute 0xA. RE_UI_BRINGUP's full i1 init group is
             * InfraMediaConfig, EyeFi, StillPool, Database, CameraStillDate, AdjMedia — test whether completing it
             * (the remaining EyeFi/CameraStillDate/AdjMedia, all libObj exports) populates the media config so
             * attribute 0xA resolves. Order follows the i1 sequence. void ABI. */
            static const char *pre[] = { "InfraAvbbc_Init", "Selector_init",
                                         "InfraMediaConfig_Init", "InfraEyeFiControl_Init",
                                         "InfraStillPool_Init",
#if !defined(MEDIA_STACK) || !defined(MEDIA_SALVAGE_TEST)
                                         "InfraDatabase_Init",
#endif
                                         "CameraStillDate_init", "InfraAdjMedia_Init", 0 };
            int k;
            for (k = 0; pre[k]; k++) {
                init_fn f = (init_fn)resolve_sym("/usr/lib/libObj.so", pre[k]);
                if (f) { fprintf(stderr, "  [pre-appFw] CALL %s (SPEC §7.49.8)\n", pre[k]); f(); }
                else     fprintf(stderr, "  [pre-appFw] %s unresolved\n", pre[k]);
            }
            usleep(300 * 1000);  /* let AVBBC settle its subcpu channel before appFw brings up the model graph */
        }
#endif
#ifdef MEDIA_STACK
        {   /* Start native storage services before appFw. The detect and mount
             * constructors start their worker threads. Calling StartThreads
             * separately creates duplicate media owners. */
            static const struct { const char *lib; const char *sym; } med[] = {
                { "/usr/lib/libInfraMediaCommon.so", "mcmn_init" },
                { "/usr/lib/libInfraFsys.so",        "InfraFsys_Init" },
                { "/usr/lib/libInfraMediaMount.so",  "InfraMediaMount_Init" },
                { "/usr/lib/libInfraMediaDetect.so", "InfraMediaDetect_Init" },
#ifdef MEDIA_SALVAGE_TEST
                { "/usr/lib/libmprctrl.so",          "InfraMprCtrl_Init" },
#ifdef PREAPPFW_INIT
                /* The database's Mpr wrapper needs the native event switcher. */
                { "/usr/lib/libObj.so",              "InfraDatabase_Init" },
#endif
                { "/usr/lib/libObj.so",              "InfraSalvageStatus_Init" },
#if defined(MEDIA_FUSE_TEST) && !defined(SD_GUARD_ENROLL_TEST)
                { "/usr/lib/libInfraFuFsys.so",       "InfraFuFsys_Init" },
#endif
#endif
                { 0, 0 }
            };
            int mi;
            for (mi = 0; med[mi].sym; mi++) {
                init_fn mf = (init_fn)resolve_sym(med[mi].lib, med[mi].sym);
                if (mf) {
                    fprintf(stderr, "  [media] CALL %s\n", med[mi].sym);
                    mf();
                } else {
                    fprintf(stderr, "  [media] %s unresolved\n", med[mi].sym);
                }
            }
        }
#endif
#if defined(SD_GUARD_STARTUP_TEST) && defined(MEDIA_STACK) && defined(APPFW_INIT) && defined(MEDIA_POWER_MANAGER_STARTUP)
        if (!wait_for_sd_guard()) return 1;
#endif
#ifdef NATIVE_MECHANICAL_SHUTDOWN
        int (*hdmi_init)(void) = (int (*)(void))resolve_sym("/usr/lib/libInfraHdmi.so", "HDMI_init");
        int hdmi_result = hdmi_init ? hdmi_init() : -1;
        fprintf(stderr, "[shutdown] HDMI_init=%d\n", hdmi_result);
        if (hdmi_result != 1) return 1;
        init_fn cec_init = (init_fn)resolve_sym("/usr/lib/libObj.so", "CEC_init");
        if (!cec_init) {
            fprintf(stderr, "[shutdown] CEC_init unresolved\n");
            return 1;
        }
        cec_init();
        fprintf(stderr, "[shutdown] CEC_init returned\n");
#endif
#ifdef MEDIA_POWER_MANAGER_STARTUP
        {
            int (*media_power_init)(void) = (int (*)(void))resolve_sym(
                "/usr/lib/libObj.so", "InfraMediaPwrMgr_init");
            if (!media_power_init) return 1;
            fprintf(stderr, "[media-power-test] init=%d\n", media_power_init());
        }
#endif
#ifdef CAMERA_BACKGROUND_STARTUP
        {
            int (*camera_background_init)(void) = (int (*)(void))resolve_sym(
                "/usr/lib/libObj.so", "CameraBackground_init");
            if (!camera_background_init) {
                fprintf(stderr, "  [camera] CameraBackground_init unresolved\n");
                return 1;
            }
            int rc = camera_background_init();
            fprintf(stderr, "  [camera] CameraBackground_init returned %d\n", rc);
        }
#endif
#if defined(SD_GUARD_STARTUP_TEST) && defined(MEDIA_STACK) && defined(APPFW_INIT) && !defined(MEDIA_POWER_MANAGER_STARTUP)
        if (!wait_for_sd_guard()) return 1;
#endif
#ifdef NATIVE_SERVICES
        /* After the guard: these may write settings, which must land on the card. */
        fprintf(stderr, "[service] %d startup services\n", native_services_start());
#endif
#if defined(MEDIA_STACK) && defined(MEDIA_SALVAGE_TEST) && defined(APPFW_INIT)
        {   /* The native playback views need the thumbnail cache service. */
            init_fn f = (init_fn)resolve_sym("/usr/lib/libInfraCacheMgr.so", "InfraCacheMgr_Init");
            if (!f) {
                fprintf(stderr, "  [media] InfraCacheMgr_Init unresolved\n");
                return 1;
            }
            fprintf(stderr, "  [media] CALL InfraCacheMgr_Init\n");
            f();
        }
#endif
#ifdef SD_GUARD_ENROLL_TEST
        {   /* The preparer mounts the partition directly during initial enrollment. */
            init_fn f = (init_fn)resolve_sym("/usr/lib/libInfraFuFsys.so", "InfraFuFsys_Init");
            if (!f) return 1;
            fprintf(stderr, "  [media] CALL InfraFuFsys_Init after SD enrollment\n");
            f();
        }
#endif
#ifdef APPFW_INIT
        {   /* step 9-appFw (SPEC §7.28/§7.29): the viewManagerIf singleton (libObj DAT_00efddd8/dde0) is
             * registered ONLY by the appFw startup path, which stock im.elf drives via
             * Application_System_Init("AppConfig.so") (libObj @0x7029e8). It spawns the appFw thread
             * (FUN_00712978) that dlopens AppConfig.so, builds the view/model graph, registers the
             * ViewManager controller (via FUN_003a4820), and opens the first view. Our 13-init list omits
             * this, so a hand-rolled openView NULL-faults on the unregistered singleton (§7.28). Calling the
             * real appFw init reproduces the stock bring-up im.elf-free — the decisive rung-② render test. */
            typedef void (*appfw_init_fn)(const char *config);
            appfw_init_fn ai = (appfw_init_fn)resolve_sym("/usr/lib/libObj.so", "Application_System_Init");
            if (ai) { fprintf(stderr, "  [step9-appFw] Application_System_Init(\"AppConfig.so\") -> spawns appFw thread (view/model graph + ViewManager register + first view)\n");
                      ai("AppConfig.so");
                      fprintf(stderr, "  [step9-appFw] returned; appFw thread running, entering OSAL loop to service it\n"); }
            else fprintf(stderr, "  [step9-appFw] Application_System_Init symbol unresolved\n");
        }
#ifdef UIVIEW_TEST
        {   /* SPEC §7.44.2 isolation test: engine PARKED → the appFw's first (engine) view activation is
             * DEFERRED (SET_A, gated on EE_START which never completes with the engine parked), so the tiled
             * OSD target stays empty (§7.42). Force Diadem mode (dword_F13D84 = libObj+0xF13D84 = 0) so a
             * NON-engine UI view's activation SKIPS the SET_A deferral and draws immediately — isolating the
             * paint path (widget build→WidgetSystem raster→P3D→tiled→PPF→panel) from the engine live-view. */
            void *aisym = resolve_sym("/usr/lib/libObj.so", "Application_System_Init");
            typedef int (*openview_fn)(const char *name, int variant);
            openview_fn ov = (openview_fn)resolve_sym("/usr/lib/libObj.so", "_ZN13viewManagerIf8openViewEPKci");
            if (aisym && ov) {
                sleep(3);  /* let the appFw thread register the ViewManager + settle its first view */
                uintptr_t base = (uintptr_t)aisym - 0x7029e8;
                volatile unsigned int *gate = (volatile unsigned int *)(base + 0xF13D84);
                fprintf(stderr, "  [uiview] libObj base=%p gate(dword_F13D84)@%p was=%u -> force 0 (Diadem)\n",
                        (void*)base, (void*)gate, *gate);
                *gate = 0;
                int rc = ov("view/BASE_MENU", 0);
                fprintf(stderr, "  [uiview] openView(\"view/BASE_MENU\")=%d (Diadem-forced; expect immediate activate+draw w/o engine)\n", rc);
            } else fprintf(stderr, "  [uiview] symbols unresolved (ai=%p ov=%p)\n", aisym, (void*)ov);
        }
#endif
#ifdef STLREC_TEST
        {   /* SPEC §7.49.3: trace showed the appFw opens its natural BOOT/ROOT view (no model), so
             * ViewBase::requestModel never fires and the engine scenario never runs — even though the
             * ViewManager AND the model path->id table are both registered (modeldb_register fires).
             * Hypothesis: now that both are up (unlike §7.26, which faulted on the NULL ViewManager),
             * EXPLICITLY opening the model-owning shooting view drives requestModel("model/STILL_REC")
             * -> ModelManager -> realize dispatch -> ObjRenderer -> SequencePinConnect on the LIVE engine.
             * Do NOT force Diadem here (that would skip the very model-request path we want to run). */
            typedef int (*openview_fn)(const char *name, int variant);
            openview_fn ov = (openview_fn)resolve_sym("/usr/lib/libObj.so", "_ZN13viewManagerIf8openViewEPKci");
#ifdef OSAL_ENGINE_THREAD
            if (ov && wait_view_manager((void *)ov, rcv, freem)) {
#else
            if (ov) {
                sleep(3);  /* let the appFw settle its boot view + the engine tasks come up */
#endif
                const char *vn = STLREC_TEST;   /* e.g. "view/STLREC" (ViewStlrec owns model/STILL_REC) */
#ifdef STLREC_DIADEM
                {   /* §7.49.5 test: the §7.49.4 stall is the SET_A deferral — the engine-view activation is
                     * STASHED pending EE_START, so FUN_003325dc (obj-create driver) is never invoked. Force
                     * Diadem (dword_F13D84=0) to SKIP the SET_A deferral so the activation runs IMMEDIATELY,
                     * testing whether object-create + SequencePinConnect then run without waiting on EE_START. */
                    void *aisym2 = resolve_sym("/usr/lib/libObj.so", "Application_System_Init");
                    if (aisym2) { volatile unsigned int *g = (volatile unsigned int *)((uintptr_t)aisym2 - 0x7029e8 + 0xF13D84);
                                  fprintf(stderr, "  [stlrec] force Diadem gate@%p was=%u -> 0 (skip SET_A deferral)\n", (void*)g, *g); *g = 0; }
                }
#endif
#ifdef ROOT_POWER_VIEW_TEST
#ifdef NATIVE_MECHANICAL_SHUTDOWN
                int root_view_rc = ov("view/ROOT", 0);
                fprintf(stderr, "[shutdown] native ROOT open returned %d\n", root_view_rc);
                if (root_view_rc != 0) return 1;
                sleep(2);
#endif
                int root_rc = ov("view/ROOT_POWER_SW", 0);
                fprintf(stderr, "[power-test] native ROOT_POWER_SW open returned %d\n", root_rc);
                sleep(2);
#endif
#ifdef REPLACEMENT_UI_TEST
                hold_stock_screen(getenv("A5K_REPLACEMENT_UI"));
#endif
                int rc = ov(vn, 0);
                fprintf(stderr, "  [stlrec] openView(\"%s\")=%d (model-owning engine view; expect requestModel->ModelManager->realize->ObjRenderer->SequencePinConnect)\n", vn, rc);
                sleep(4);  /* give the model-realize + EE_START scenario time to run before the OSAL loop */
#if defined(SD_GUARD_STARTUP_TEST) && defined(MEDIA_STACK) && defined(APPFW_INIT)
                hand_off_sd_owner();
#endif
#ifdef REPLACEMENT_UI_TEST
                const char *ui_path = getenv("A5K_REPLACEMENT_UI");
                if (ui_path && ui_path[0] == '/') {
                    ui_mode = (replacement_mode_fn)resolve_sym(
                        "/usr/lib/libObj.so", "_ZN13viewManagerIf23getCurrentFuncEventModeEv");
                    if (ui_mode) pending_ui = ui_path;
                    else fprintf(stderr, "  [ui] native shooting view unavailable\n");
                }
#endif
            } else if (!ov) fprintf(stderr, "  [stlrec] openView symbol unresolved\n");
        }
#endif
#ifdef REQEXEC_TEST
        {   /* SPEC §7.49.14: §7.49.12/13 proved the object-create scenario SM is CREATED (by ModelConfig::realize,
             * registered UtilityManager utility 0x80, initial state 0xa) but never TICKED — openView drove
             * requestModel (REALIZE) only, not the model EXECUTE that kicks the scenario. viewManagerIf::
             * requestModelExecute(name,m,plist) is a self-contained exported API (resolves the UtilityManager
             * singleton itself, builds a RequestModelExecute Event, pushes it via EventManager::push) — the
             * host-side kick. If the scenario SM then advances 0xa->0xb, FUN_003325dc runs -> objmgr_tick ->
             * ObjCamera/ObjRenderer create -> SequencePinConnect -> ch53. Model name default "model/STILL_REC"
             * (ModelStillRecToInstance exists); m=0, ParamList=NULL (requestModelExecute handles plist==0). */
            typedef void (*rmx_fn)(const char *name, unsigned long m, void *plist);
            rmx_fn rmx = (rmx_fn)resolve_sym("/usr/lib/libObj.so", "_ZN13viewManagerIf19requestModelExecuteEPKcmP9ParamList");
            if (rmx) {
                const char *mn = REQEXEC_TEST;   /* e.g. "model/STILL_REC" */
                sleep(2);
#ifdef REQEXEC_DIADEM
                {   /* SPEC §7.49.16: the appFw event pump FUN_00712e3c DISPATCHES queued events only in Diadem
                     * mode (IsViewModeDiadem()!=0); in non-Diadem it DEQUEUES+DELETES them without dispatch. So a
                     * pushed RequestModelExecute event is destroyed (§7.49.15) unless Diadem is forced. Force
                     * dword_F13D84=0 (=> IsViewModeDiadem()==1) so the pump dispatches our event to utility 0x80. */
                    void *aisym3 = resolve_sym("/usr/lib/libObj.so", "Application_System_Init");
                    if (aisym3) { volatile unsigned int *g = (volatile unsigned int *)((uintptr_t)aisym3 - 0x7029e8 + 0xF13D84);
                                  fprintf(stderr, "  [reqexec] force Diadem gate@%p was=%u -> 0 (pump dispatches, not deletes)\n", (void*)g, *g); *g = 0; }
                }
#endif
                fprintf(stderr, "  [reqexec] viewManagerIf::requestModelExecute(\"%s\", 0, NULL) — kick scenario SM (state 0xa->object-create)\n", mn);
                rmx(mn, 0, (void *)0);
                sleep(4);  /* let the kicked scenario run object-create + SequencePinConnect */
            } else fprintf(stderr, "  [reqexec] requestModelExecute symbol unresolved\n");
        }
#endif
#elif defined(FIRSTVIEW_KEY)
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

        const char *stop_file = "/android/a5k/stop";
#ifdef REPLACEMENT_UI_TEST
        const char *requested_ui = getenv("A5K_REPLACEMENT_UI");
        if (requested_ui && requested_ui[0] == '/')
            stop_file = "/android/a5k/stop-engine-host";
#endif
        fprintf(stderr, "engine_host: OSAL loop on q=%#x (step 8). stop=%s\n",
                (unsigned)LAUNCHER_Q, stop_file);
#if defined(APPFW_INIT) && defined(PUSHEV_TEST)
        /* Read native state after startup without delaying launcher queue service. */
        struct timespec now;
        int report_pending = clock_gettime(CLOCK_MONOTONIC, &now) == 0;
        time_t report_at = report_pending ? now.tv_sec + 15 : 0;
#endif
#ifdef NATIVE_MECHANICAL_SHUTDOWN
        int shutdown_owner = 0;
#endif
#ifdef SD_GUARD_ENROLL_TEST
        int repair_pending = startup_sd_owner_ready;
#ifdef NATIVE_MECHANICAL_SHUTDOWN
        unsigned salvage_return_token = 0;
#endif
        struct timespec repair_started;
        if (repair_pending && clock_gettime(CLOCK_MONOTONIC, &repair_started) != 0) {
            fprintf(stderr, "  [auto-repair] startup timer unavailable\n");
            repair_pending = 0;
        }
#endif
        for (;;) {
            if (access(stop_file, F_OK) == 0) { fprintf(stderr, "engine_host: stop file seen, exiting loop.\n"); break; }
#ifdef NATIVE_MECHANICAL_SHUTDOWN
            if (!shutdown_owner && shutdown_ui_ready && shutdown_sd_owner_ready)
                shutdown_owner = native_shutdown_arm(resolve_sym, freem);
            if (shutdown_owner == 1) {
                native_shutdown_service(rcv, freem);
                /* Native power callbacks still need queue service. Startup repair
                 * and config reads can outlive a lever request during UI startup. */
                if (!native_shutdown_accepts_background_work()) continue;
            } else
#endif
                receive_launcher_message(rcv, freem, 1000);
#ifdef SD_GUARD_ENROLL_TEST
#ifdef NATIVE_MECHANICAL_SHUTDOWN
            unsigned return_token = native_shutdown_verified_return();
            if (return_token && return_token != salvage_return_token &&
                try_native_media_repair(return_token))
                salvage_return_token = return_token;
#endif
            if (repair_pending && !pending_ui) {   /* the UI asks the user, so it comes first */
                struct timespec repair_now;
                if (try_native_media_repair(0)) {
                    repair_pending = 0;
                } else if (clock_gettime(CLOCK_MONOTONIC, &repair_now) != 0 ||
                           repair_now.tv_sec - repair_started.tv_sec >= 15) {
                    fprintf(stderr, "  [auto-repair] native confirmation condition not observed at startup\n");
                    repair_pending = 0;
                }
            }
#endif
#ifdef NATIVE_SERVICES
            native_services_poll_usb();
#endif
#if defined(REPLACEMENT_UI_TEST) && defined(STLREC_TEST)
            if (pending_ui) {
                int mode = ui_mode();
                if (mode >= 3 && mode <= 8) {
                    start_replacement_ui(pending_ui);
                    const char *channel = getenv("A5K_USB_CHANNEL");
                    if (channel && channel[0] == '/' && !dlopen(channel, RTLD_NOW | RTLD_LOCAL))
                        fprintf(stderr, "  [usb] channel not loaded: %s\n", dlerror());
                    pending_ui = NULL;
                }
            }
#endif
#if defined(APPFW_INIT) && defined(PUSHEV_TEST)
            if (report_pending && clock_gettime(CLOCK_MONOTONIC, &now) == 0 && now.tv_sec >= report_at) {
                report_native_config();
                report_pending = 0;
            }
#endif
        }
    } else {
        fprintf(stderr, "engine_host: stack up (--go). OSAL loop skipped (LAUNCHER_Q=0); set -DLAUNCHER_Q=0x94016a.\n");
    }
    return 0;
}

#ifdef OSAL_ENGINE_THREAD
/* Firmware 1.10 ARM descriptor for osal_create_waitable_thread(kind=0).
 * See docs/RE/binaries/0015 and the stock ABT_init caller. */
struct osal_thread_desc {
    const char *name;
    uint32_t scheduling_kind;
    void (*entry)(void *);
    void *arg;
    uint16_t subsystem;
    uint16_t reserved;
    uint32_t scheduling_arg;
};

struct engine_worker {
    uint16_t (*subsystem_id)(void);
    uint16_t expected_subsystem;
    int result;
};

static void run_engine_worker(void *arg) {
    struct engine_worker *worker = arg;
    uint16_t subsystem = worker->subsystem_id();
    fprintf(stderr, "engine_host: OSAL worker subsystem %#x (expected %#x)\n",
            (unsigned)subsystem, (unsigned)worker->expected_subsystem);
    if (subsystem == worker->expected_subsystem)
        worker->result = run_engine(1);
}

static int run_on_osal_worker(void) {
    const char *lib = "/usr/lib/libosal_utm.so";
    typedef int (*create_fn)(const struct osal_thread_desc *, void **);
    typedef int (*join_fn)(void *);
    create_fn create = (create_fn)resolve_sym(lib, "osal_create_waitable_thread");
    join_fn join = (join_fn)resolve_sym(lib, "osal_wait_thread_exit");
    struct engine_worker worker = {
        (uint16_t (*)(void))resolve_sym(lib, "osal_subsystem_id"),
        LAUNCHER_Q >> 16, 1
    };
    if (!create || !join || !worker.subsystem_id) {
        fprintf(stderr, "engine_host: OSAL worker API unavailable\n");
        return 1;
    }

    struct osal_thread_desc desc = {
        .name = "EngineHost",
        .entry = run_engine_worker,
        .arg = &worker,
        .subsystem = worker.expected_subsystem,
    };
    void *handle = NULL;
    int rc = create(&desc, &handle);
    if (rc < 0 || !handle) {
        fprintf(stderr, "engine_host: OSAL worker creation failed (%d)\n", rc);
        return 1;
    }
    rc = join(handle);
    if (rc != 0) {
        fprintf(stderr, "engine_host: OSAL worker join failed (%d)\n", rc);
        return 1;
    }
    return worker.result;
}
#endif

int main(int argc, char **argv) {
    /* Background console I/O can stop the engine's whole thread group (SPEC §7.31, §7.33). */
    signal(SIGTTOU, SIG_IGN);
    signal(SIGTTIN, SIG_IGN);
    signal(SIGTSTP, SIG_IGN);
    signal(SIGHUP, SIG_IGN);

    int go = 0, i;
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--go")) {
            go = 1;
        } else {
            fprintf(stderr, "usage: engine_host [--go]\n"
                    "  default = DRY-RUN: dlopen libs + resolve init symbols, call nothing.\n"
                    "  --go    = actually call the inits in order (EMULATOR ONLY, im.elf NOT running).\n");
            return 2;
        }
    }

#ifdef OSAL_ENGINE_THREAD
    if (go) return run_on_osal_worker();
#endif
    return run_engine(go);
}
