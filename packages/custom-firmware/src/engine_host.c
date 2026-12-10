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
#include <signal.h>
#include <stdint.h>
#include <pthread.h>
#include <fcntl.h>
#include <dirent.h>
#include <ucontext.h>

/* §7.49.62 fault catcher: iter14 showed initializeModelConfig does not hang — it CRASHES (a SIGSEGV in the
 * watchdog thread took the whole process down before the 5s dump). Install a SA_SIGINFO handler to log the
 * faulting user PC (minus libObj base = the exact crash offset) + fault address, so the crash site is named. */
static unsigned long g_sig_base = 0;
static void bs_sig_handler(int sig, siginfo_t *si, void *uc) {
    ucontext_t *u = (ucontext_t *)uc;
    unsigned long pc = (unsigned long)u->uc_mcontext.arm_pc;
    unsigned long lr = (unsigned long)u->uc_mcontext.arm_lr;
    unsigned long fa = (unsigned long)si->si_addr;
    char b[256];
    int n = snprintf(b, sizeof b,
        "  [SIG] sig=%d fault=0x%lx pc=0x%lx(libObj+0x%lx) lr=0x%lx(libObj+0x%lx)\n",
        sig, fa, pc, pc - g_sig_base, lr, lr - g_sig_base);
    write(2, b, n);
    _exit(42);
}
static void bs_install_fault_catcher(unsigned long base) {
    g_sig_base = base;
    struct sigaction sa; memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = bs_sig_handler; sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, 0); sigaction(SIGBUS, &sa, 0); sigaction(SIGILL, &sa, 0); sigaction(SIGABRT, &sa, 0);
}

/* §7.49.61 bootstrap watchdog: run a (possibly-hanging) init in a thread and, if it does not
 * return within a timeout, dump every thread's /proc state so the block point is pinpointed.
 * /proc/<tid>/syscall ends with "... SP PC" (user PC) and, for futex, arg0 = the lock address. */
static volatile int g_bs_done = 0;
static void (*g_bs_fn)(void) = 0;
static void *bs_thread(void *a) { (void)a; if (g_bs_fn) g_bs_fn(); g_bs_done = 1; return 0; }
static void bs_dump_threads(unsigned long base) {
    DIR *d = opendir("/proc/self/task");
    if (!d) { fprintf(stderr, "  [boot]   (no /proc/self/task)\n"); return; }
    struct dirent *e; char path[160];
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char comm[64] = {0}, sc[256] = {0}, wc[128] = {0};
        int fd, n;
        snprintf(path, sizeof path, "/proc/self/task/%s/comm", e->d_name);
        fd = open(path, O_RDONLY); if (fd >= 0) { n = read(fd, comm, sizeof comm - 1); if (n > 0 && comm[n-1]=='\n') comm[n-1]=0; close(fd); }
        snprintf(path, sizeof path, "/proc/self/task/%s/syscall", e->d_name);
        fd = open(path, O_RDONLY); if (fd >= 0) { n = read(fd, sc, sizeof sc - 1); if (n > 0) { sc[n]=0; if (sc[n-1]=='\n') sc[n-1]=0; } close(fd); }
        snprintf(path, sizeof path, "/proc/self/task/%s/wchan", e->d_name);
        fd = open(path, O_RDONLY); if (fd >= 0) { n = read(fd, wc, sizeof wc - 1); if (n > 0) wc[n]=0; close(fd); }
        fprintf(stderr, "  [boot]   tid %s comm=%-16s wchan=%-20s syscall=[%s]\n", e->d_name, comm, wc, sc);
    }
    closedir(d);
    fprintf(stderr, "  [boot]   (libObj base=0x%lx; user-PC in syscall minus base = libObj offset; futex arg0 = lock addr)\n", base);
    fflush(stderr);
}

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

int main(int argc, char **argv) {
    int go = 0, i;
    int ok_deps = 0, n_deps = 0, resolved = 0, n_init = 0, deferred = 0;

    /* SPEC §7.31: the appFw thread writes log lines to the serial console; run as a background job (`… &`)
     * its tty writes raise SIGTTOU and job-control STOPs 15+ engine-host threads (observed: state T,
     * wchan do_signal_stop), freezing the appFw bring-up. Ignore the tty job-control signals so the engine
     * threads are never stopped by background console I/O. Harmless on a real device (no controlling tty). */
    signal(SIGTTOU, SIG_IGN);
    signal(SIGTTIN, SIG_IGN);
    signal(SIGTSTP, SIG_IGN);
    signal(SIGHUP,  SIG_IGN);   /* §7.33: survive setsid/orphaned-session SIGHUP when detached from the tty */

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
        static unsigned char mbuf[512];
        osal_rcv_fn  rcv  = (osal_rcv_fn) resolve_sym("/usr/lib/libosal_uipc.so", "osal_rcv_msg_tmo");
        osal_free_fn freem = (osal_free_fn)resolve_sym("/usr/lib/libosal_uipc.so", "osal_free_msg");
        if (!rcv) { fprintf(stderr, "engine_host: osal_rcv_msg_tmo unresolved — cannot run OSAL loop.\n"); return 1; }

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
                                         "InfraStillPool_Init", "InfraDatabase_Init",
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
        {   /* SPEC §7.49.70-71: bring up the media stack so the MEDIA_CONFIG channel (queue 0xcf016d) gets an
             * owning servicer and the persistent -1020 ("no servicer") can clear. Golden order (§7.49.8): the
             * media group runs after the pre-appFw infra inits, before Application_System_Init.
             *   mcmn_init            (libInfraMediaCommon) — void, self-contained (mon/mem/mmap/buf/log/param/
             *                          drv/dmm/mcmd sub-inits), the low driver layer the detect/mount threads sit on
             *   InfraMediaDetect_Init (libInfraMediaDetect) — new InfraMediaDetect + ctor + RegisterCommand
             *   InfraMediaMount_Init  (libInfraMediaMount)  — likewise
             * NB (§7.49.71): these _Init fns create the objects + register command handlers but do NOT call
             * StartThreads (which actually spawns the receive-loop threads that register the osal queue callback).
             * This first MEDIA_STACK test registers the servicer objects and relies on the LIVE engine subcpu
             * (§7.49.6, already issuing media sync-msgs) + the OSAL loop to drive the start commands. If -1020
             * persists, the follow-up drives InfraMediaDetect::StartThreads / InfraMediaMount::StartThreads
             * (exported: _ZN16InfraMediaDetect12StartThreadsEv / _ZN15InfraMediaMount12StartThreadsEv) explicitly.
             * All brick-0, emulator-only, opt-in via -DMEDIA_STACK. */
            static const struct { const char *lib; const char *sym; } med[] = {
                { "/usr/lib/libInfraMediaCommon.so", "mcmn_init" },
                { "/usr/lib/libInfraMediaDetect.so", "InfraMediaDetect_Init" },
                { "/usr/lib/libInfraMediaMount.so",  "InfraMediaMount_Init" },
                { 0, 0 }
            };
            int mi;
            for (mi = 0; med[mi].sym; mi++) {
                init_fn mf = (init_fn)resolve_sym(med[mi].lib, med[mi].sym);
                if (mf) { fprintf(stderr, "  [media] CALL %-22s (%s) (SPEC §7.49.71)\n", med[mi].sym, med[mi].lib); mf(); }
                else      fprintf(stderr, "  [media] %-22s unresolved (%s)\n", med[mi].sym, med[mi].lib);
            }
            usleep(300 * 1000);  /* let the media threads/commands settle before appFw */
            /* SPEC §7.49.72/73: the _Init fns above created the servicer objects but did NOT start their
             * receive-loop threads — and it is those threads' Main that calls osal_reg_msg_queue_cb to register
             * the HOST-side servicer for queue 0xcf016d (the §7.49.72 run proved -1020 persists without this).
             * So drive InfraMediaDetect::StartThreads + InfraMediaMount::StartThreads. StartThreads takes only
             * `this`; each _Init stored `this` in a .bss slot (static RE §7.49.73): InfraMediaDetect @ +0x2ac10,
             * InfraMediaMount @ +0x188b0. dladdr(init_sym) -> dli_fbase gives the lib's runtime load base. */
            {
                static const struct { const char *lib; const char *initsym; const char *startsym; unsigned long slot; } st2[] = {
                    /* SLOT RVA corrected (§7.49.74): Ghidra loads these at image base 0x10000, so real ELF
                     * RVA = Ghidra addr - 0x10000 (re-tools rule). Detect: Ghidra 0x2ac10 -> 0x1ac10 (.bss
                     * 0x1ac0c-0x1ac30); Mount: Ghidra 0x188b0 -> 0x88b0 (.bss 0x88ac-0x88d0). The first run
                     * (§7.49.73) used the Ghidra addrs uncorrected and faulted at base+0x2ac10 (past RW seg). */
                    { "/usr/lib/libInfraMediaDetect.so", "InfraMediaDetect_Init", "_ZN16InfraMediaDetect12StartThreadsEv", 0x1ac10 },
                    { "/usr/lib/libInfraMediaMount.so",  "InfraMediaMount_Init",  "_ZN15InfraMediaMount12StartThreadsEv",  0x88b0 },
                    { 0, 0, 0, 0 }
                };
                typedef void (*startthreads_fn)(void *self);
                int si;
                for (si = 0; st2[si].lib; si++) {
                    void *isym = resolve_sym(st2[si].lib, st2[si].initsym);
                    startthreads_fn sf = (startthreads_fn)resolve_sym(st2[si].lib, st2[si].startsym);
                    Dl_info di;
                    if (isym && sf && dladdr(isym, &di) && di.dli_fbase) {
                        void *slotp = (void *)((char *)di.dli_fbase + st2[si].slot);
                        fprintf(stderr, "  [media] %s base=%p slot=%p (reading this...)\n", st2[si].startsym, di.dli_fbase, slotp); fflush(stderr);
                        void *self = *(void **)slotp;
                        fprintf(stderr, "  [media]   this=%p\n", self); fflush(stderr);
                        if (self) { fprintf(stderr, "  [media]   -> StartThreads(%p)\n", self); fflush(stderr);
                                    sf(self);
                                    fprintf(stderr, "  [media]   StartThreads returned OK\n"); fflush(stderr); }
                        else fprintf(stderr, "  [media]   this slot NULL — _Init did not store (skip)\n");
                    } else fprintf(stderr, "  [media] StartThreads resolve/dladdr failed for %s (isym=%p sf=%p)\n", st2[si].startsym, isym, (void*)sf);
                    fflush(stderr);
                }
                usleep(400 * 1000);  /* let the servicer threads register the osal queue callback before the subcpu queries */
            }
            fprintf(stderr, "  [media] media stack init+StartThreads done (SPEC §7.49.73); -1020 cleared? -> check WRPPR_MEDIA_CONFIG in log\n");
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
            if (ov) {
                const char *vn = STLREC_TEST;   /* e.g. "view/STLREC" (ViewStlrec owns model/STILL_REC) */
                sleep(3);  /* let the appFw settle its boot view + the engine tasks come up */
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
                int rc = ov(vn, 0);
                fprintf(stderr, "  [stlrec] openView(\"%s\")=%d (model-owning engine view; expect requestModel->ModelManager->realize->ObjRenderer->SequencePinConnect)\n", vn, rc);
                sleep(4);  /* give the model-realize + EE_START scenario time to run before the OSAL loop */
            } else fprintf(stderr, "  [stlrec] openView symbol unresolved\n");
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
#ifdef PUSHEV_TEST
        {   /* SPEC §7.49.27-41: EVENT REPLAY. The object-create scenario (utility 0x80) is created+registered and
             * the delivery path works (FUN_003a0cc8 broadcast + scn_sm fire, §7.49.35), but the orchestration
             * never posts the create->connect->start LIFECYCLE events (§7.49.39), so object-create (and ch53) never
             * run. Inject that lifecycle directly: read the global event manager g_pEvtMgr (libObj+0xF13B1C, the
             * broadcast front, §7.49.40/41), construct each lifecycle Event (Event::Event(id,size,flag) @0x7042d5)
             * and deliver it via AbstractUtilityManager::pushEvent (@0x702849). Event id <-> case: case N == id
             * N+0x16060005 (§7.49.39) => 0x16060006 create (case1 -> objmgr_tick FUN_003099b0), 0x16060008 connect
             * (case3), 0x1606000a start (case5). Diadem forced (dword_F13D84=0) so the pump dispatches (§7.49.16),
             * not deletes. First-attempt caveats (to read against the trace): pushEvent's `this` may be g_pEvtMgr or
             * hold the utilmgr at an offset; create (case1) no-ops unless the scenario sub-state *(scn+8)==1 and its
             * pending list (+0x6c) is staged by the two 0x17001001 setup events engine_host does receive (§7.49.36).
             * brick-0: wrong `this` only crashes this emulator boot. */
            void *aisym5 = resolve_sym("/usr/lib/libObj.so", "Application_System_Init");
            typedef void (*evtctor_fn)(void *self, unsigned long id, unsigned char sz, unsigned char fl);
            /* §7.49.43 fix: pushEvent(utilmgr,ev) is just EventManager::push(*(utilmgr+4),ev,true). g_pEvtMgr IS the
             * EventManager, so call EventManager::push(g_pEvtMgr, ev, true) DIRECTLY (my earlier pushEvent(g_pEvtMgr)
             * mis-read *(g_pEvtMgr+4) as the EventManager and delivered nowhere). */
            typedef void (*empush_fn)(void *evtmgr, void *evt, int broadcast);
            evtctor_fn evctor = (evtctor_fn)resolve_sym("/usr/lib/libObj.so", "_ZN5EventC1Emhh");
            empush_fn  empush = (empush_fn) resolve_sym("/usr/lib/libObj.so", "_ZN12EventManager4pushEP5Eventb");
            if (aisym5 && evctor && empush) {
                sleep(15); /* §7.49.51: the natural scenario setup reaches state 0xa only ~12.6s in (iter8: my
                            * 0x1606000b still landed ~3.6s BEFORE the natural 0x17000004). Wait past that. */
                /* resolve_sym returns the Thumb-bit-set address (odd); MASK it before offsetting, else
                 * base is off-by-1 and base+OFF reads are misaligned (g_pEvtMgr came back 0xbb4 garbage). */
                uintptr_t base = ((uintptr_t)aisym5 & ~(uintptr_t)1) - 0x7029e8;
                volatile unsigned int *gate = (volatile unsigned int *)(base + 0xF13D84);
                *gate = 0;  /* Diadem: pump dispatches queued events (does not delete) */
                void *evtmgr = *(void **)(base + 0xF13B1C);  /* g_pEvtMgr (EventManager) */
                /* §7.49.47: the broadcast path (0xefdddc) was dead — that viewManagerIf/utilmgr singleton is NULL in
                 * the re-host (appFw init is incomplete, §7.28). Go back to EventManager::push(g_pEvtMgr,ev,true),
                 * which iter-4 PROVED delivers to the scenario. The miss was the event CLASS: the classifier is
                 * FUN_0071405c(ev)=*(uint8*)(ev+9), and Event::Event(id,b2,b3) stores b2 at +8 and b3 at +9 — so my
                 * Event(id,8,0) made every event CLASS-0, and push's class-0 branch only enqueues (no dispatch/wake),
                 * leaving them for an appFw pump thread that does not loop in the re-host. Construct them CLASS-1
                 * (Event(id,8,1) -> ev+9==1): push's class-1 branch, with bool=true, calls the dispatch vtable
                 * (**(code**)(g_pEvtMgr+4))() IMMEDIATELY (exactly as stock does), delivering synchronously without
                 * the pump thread. Keep the utilmgr read only as a sanity log. */
                void *utilmgr = *(void **)(base + 0xefdddc);   /* expected NULL in re-host; logged for the record */
                fprintf(stderr, "  [pushev] base=%p g_pEvtMgr=%p utilmgr=%p(expect nil) evctor=%p empush=%p (Diadem forced, CLASS-1)\n",
                        (void*)base, evtmgr, utilmgr, (void*)evctor, (void*)empush);
                if ((uintptr_t)evtmgr < 0x10000) {   /* guard: EventManager not up -> retry once, do not crash */
                    fprintf(stderr, "  [pushev] g_pEvtMgr=%p invalid (<0x10000); EventManager not up. Retry read +3s...\n", evtmgr);
                    sleep(3);
                    evtmgr = *(void **)(base + 0xF13B1C);
                    fprintf(stderr, "  [pushev] re-read g_pEvtMgr=%p\n", evtmgr);
                }
                if ((uintptr_t)evtmgr >= 0x10000) {
                    /* §7.49.54 DIRECT WALK: §7.49.53 proved bare events cannot pass case1's keyed-ParamList gate, so
                     * instead replicate case1's object-create BODY directly (handler FUN_00332d34), bypassing the
                     * ParamList/sub-state/event machinery entirely. case1 does: scn = *(0xefd56c) (the scenario
                     * singleton, = *DAT_003325d8); set *(scn+0x10)=0xb; FUN_003320be(scn+0x78, scn+0x6c); then walk
                     * the vector at scn+0x6c (object ptrs populated by ModelConfig::realize) calling FUN_003099b0
                     * (objmgr_tick) per entry -> FUN_00308728 (node_realize) = engine object creation. */
                    typedef void (*tick_fn)(void *obj);
                    typedef void (*move_fn)(void *dst, void *src);
                    tick_fn objmgr_tick = (tick_fn)(base + 0x3099b0 + 1);   /* FUN_003099b0 (Thumb) */
                    move_fn stage       = (move_fn)(base + 0x3320be + 1);   /* FUN_003320be (case1 pre-walk) */
                    /* §7.49.56 RECON: the scenario-ctrl slot *(0xefd56c) was NULL in iter10. Its ONLY creator is
                     * FUN_00330dfc (sole caller of the ctor FUN_00330ca8), itself called ONLY from FUN_003122e0 —
                     * the ModelConfig/IMDB model bring-up, which has NO static xref (vtable-dispatched, §7.28) and
                     * is the init step the re-host skips. Before risking a call into that 14-sub-init function,
                     * log the ModelConfig singleton (*(0xf100c0), from getModelConfig) and its +4 framework ctx:
                     * if ModelConfig is populated, calling FUN_003122e0(ModelConfig) becomes viable (next iter). */
                    void *modelcfg = *(void **)(base + 0xf100c0);           /* getModelConfig() singleton */
                    void *mc4 = ((uintptr_t)modelcfg >= 0x10000) ? *(void **)((char*)modelcfg + 4) : (void*)0;
                    fprintf(stderr, "  [recon] ModelConfig(*0xf100c0)=%p  ModelConfig+4(fwctx)=%p  scn-ctrl slot *(0xefd56c)=%p\n",
                            modelcfg, mc4, *(void **)(base + 0xefd56c));
                    /* §7.49.59 BOOTSTRAP: build the model layer the re-host's appFw init skipped (§7.49.57-58).
                     * initializeModelConfig (@0x312260, exported) creates the ModelConfig singleton at *(0xf100c0);
                     * wire ModelConfig+4 = g_pEvtMgr (the candidate UtilityManager the pump dispatches through —
                     * regist stores to this+0x14, §7.49.58); FUN_003122e0 (@0x3122e0) runs the 14 sub-inits +
                     * FUN_00330dfc (scenario-ctrl create -> UtilityManager::regist(*(scn+4),0x80,scn)) + realize.
                     * If *(0xefd56c) populates afterwards, the DIRECT WALK below has a real object graph to walk.
                     * Each step is logged so a fault localizes. brick-0 (a wrong UtilityManager only crashes this boot). */
                    {
                        typedef void (*init_mc_fn)(void);
                        typedef void (*bringup_fn)(void *mc);
                        init_mc_fn init_mc = (init_mc_fn)(base + 0x312260 + 1);   /* initializeModelConfig (Thumb) */
                        bringup_fn bringup = (bringup_fn)(base + 0x3122e0 + 1);   /* FUN_003122e0 (Thumb) */
                        if ((uintptr_t)modelcfg < 0x10000) {
                            /* §7.49.61: iter13 showed initializeModelConfig HANGS. Run it in a watchdog thread;
                             * if it does not return in 5s, dump every thread's /proc state to pinpoint the block
                             * (which thread/lock the init is stuck on, and where the appFw thread is). */
                            bs_install_fault_catcher((unsigned long)base);  /* §7.49.62: name the crash site */
                            /* §7.49.63 WARM-UP: iter9's event loop called evctor many times (-> operator_new, PLT
                             * 0xeb34c, the SAME PLT initializeModelConfig uses) and worked; the DIRECT WALK replaced
                             * that loop, so now NOTHING exercises evctor before the bootstrap. If the re-host's lazy
                             * PLT resolver is broken for a symbol the appFw thread never bound, initializeModelConfig's
                             * operator_new is the FIRST use -> crash. Force-resolve it first by constructing one
                             * throwaway heap Event (evctor internally does operator_new via 0xeb34c). If this succeeds
                             * and then step1 succeeds, the lazy PLT was the cause; if this itself crashes, the resolver
                             * is broken even for evctor now (names the real re-host limit). */
                            /* §7.49.65 GOT PATCH: iter17 (main thread) showed operator_new's PLT jumps to 0x138368
                             * (garbage) via its GOT slot — the re-host's lazy PLT resolver never bound it (lr was
                             * libObj+0x312269 = right after initializeModelConfig's blx operator_new). The PLT stub
                             * @0xeb34c loads pc from GOT slot base+0xe80320 (the "00e80320" ref). Patch that slot to
                             * libc malloc (void*(size_t), ABI-identical to `operator new(size_t)`) so libObj's
                             * operator_new resolves to a working allocator; then initializeModelConfig + FUN_003122e0
                             * can run. Also patch the sibling ref slot (0xf272d8) if it too holds a non-libObj value. */
                            {
                                /* §7.49.66: iter18 showed operator_new GOT (+0xe80320) = base+0xb0f68c = libObj's OWN
                                 * internal operator_new, which is valid code but crashes mid-execution (it chains into
                                 * a further-unresolved slot). (+0xf272d8 is unrelated data — do not touch it.) Bypass
                                 * libObj's internal operator_new entirely: force its GOT slot to engine_host's own
                                 * malloc (ABI-identical to operator new(size_t)). Every libObj allocation then uses a
                                 * known-good allocator in the same address space. */
                                void **got_new = (void **)(base + 0xe80320);
                                void *old = *got_new;
                                *got_new = (void *)(uintptr_t)malloc;
                                fprintf(stderr, "  [gotfix] operator_new GOT +0xe80320: %p (libObj+0x%lx) -> malloc %p\n",
                                        old, (unsigned long)((uintptr_t)old - (uintptr_t)base), (void*)(uintptr_t)malloc); fflush(stderr);
                            }
                            fprintf(stderr, "  [boot] step1: ModelConfig NULL -> initializeModelConfig() on MAIN thread\n"); fflush(stderr);
                            (void)bs_thread; (void)g_bs_fn; (void)g_bs_done; (void)bs_dump_threads;
                            init_mc();
                            modelcfg = *(void **)(base + 0xf100c0);
                            fprintf(stderr, "  [boot] step1 OK: ModelConfig=%p\n", modelcfg); fflush(stderr);
                        }
                        if ((uintptr_t)modelcfg >= 0x10000) {
                            void *um = *(void **)(base + 0xF13B1C);   /* g_pEvtMgr = candidate UtilityManager */
                            *(void **)((char*)modelcfg + 4) = um;     /* wire framework ctx (§7.49.58) */
                            fprintf(stderr, "  [boot] step2 OK: wired ModelConfig+4=g_pEvtMgr=%p\n", um); fflush(stderr);
                            fprintf(stderr, "  [boot] step3: calling FUN_003122e0(mc)\n"); fflush(stderr);
                            bringup(modelcfg);
                            fprintf(stderr, "  [boot] step3 OK: FUN_003122e0 returned; scn-ctrl slot *(0xefd56c)=%p (non-nil => graph up)\n",
                                    *(void **)(base + 0xefd56c)); fflush(stderr);
                        } else { fprintf(stderr, "  [boot] step1 FAILED: ModelConfig still NULL; abort bootstrap\n"); fflush(stderr); }
                    }
                    void *scn = *(void **)(base + 0xefd56c);                /* scenario singleton (*DAT_003325d8) */
                    fprintf(stderr, "  [dwalk] scn=%p objmgr_tick=%p stage=%p\n", scn, (void*)objmgr_tick, (void*)stage);
                    if ((uintptr_t)scn >= 0x10000) {
                        int **list = (int **)((char*)scn + 0x6c);   /* std::vector<void*>: [0]=begin [1]=end */
                        char *begin = (char*)list[0], *end = (char*)list[1];
                        int n = (begin && end && end >= begin) ? (int)((end - begin) >> 2) : -1;
                        fprintf(stderr, "  [dwalk] pending @scn+0x6c: begin=%p end=%p count=%d\n", (void*)begin, (void*)end, n);
                        if (n > 0 && n < 256) {
                            *(volatile int *)((char*)scn + 0x10) = 0xb;      /* case1: scenario state -> 0xb */
                            stage((char*)scn + 0x78, (char*)scn + 0x6c);     /* case1 pre-walk staging */
                            begin = (char*)list[0]; end = (char*)list[1];    /* re-read (stage may move it) */
                            n = (begin && end && end >= begin) ? (int)((end - begin) >> 2) : 0;
                            fprintf(stderr, "  [dwalk] after stage: count=%d; walking objmgr_tick each\n", n);
                            int i;
                            for (i = 0; i < n && i < 256; i++) {
                                void *obj = ((void **)list[0])[i];
                                fprintf(stderr, "  [dwalk] objmgr_tick(obj[%d]=%p)\n", i, obj);
                                if ((uintptr_t)obj >= 0x10000) objmgr_tick(obj);
                                usleep(100000);
                            }
                            fprintf(stderr, "  [dwalk] walk done (%d objects ticked)\n", n);
                        } else fprintf(stderr, "  [dwalk] pending list empty/insane (n=%d) — realize did not stage it; topology events needed\n", n);
                    } else fprintf(stderr, "  [dwalk] scenario singleton (*0xefd56c) invalid=%p\n", scn);
                    (void)evctor; (void)empush;
                    sleep(3);  /* let node_realize -> Obj*_Create -> ch53 settle */
                } else fprintf(stderr, "  [dwalk] g_pEvtMgr/libObj still invalid (%p) after retry\n", evtmgr);
            } else fprintf(stderr, "  [pushev] unresolved ai=%p evctor=%p empush=%p\n", aisym5, (void*)evctor, (void*)empush);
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
