/*
 * a5kusbx.so - a custom USB command channel for the a5000 CFW, as a Sony "ext-cmd" plug-in.
 *
 * Injected into im.elf (a5kinject; the card launcher does it when A5K/A5KUSBX.SO is on the card).
 * In the im.elf-free CFW engine_host loads it after the UI (REPLACE.SH, same card file).
 * It registers ONE new ext-cmd number (A5KX_CMD) with im.elf's ext-cmd dispatcher
 * (libInfraExtCmdSvc, OSAL queue 0xE18246) exactly the way the stock plug-ins do
 * (libInfraScalarExtCmdPlugIn = cmd 5). The stock transports then carry it with no gadget change
 * and no re-enumeration:
 *   MTP / PTP mode  : vendor ops 0x9280 SonyDiExtCmd_write [cmd] + 0x9281 SonyDiExtCmd_read [cmd]
 *   Mass-storage    : SCSI CDB 0x7A <cmd LE32> (write data phase, then read data phase)
 * i.e. the same wire format as Sony-PMCA-RE's sendSonyExtCommand(). Nothing is written to flash;
 * without this library loaded the command number simply does not exist (stock behaviour).
 * RE: docs/RE/usb/0001 (registration), docs/RE/usb/0002 (hardening, emuNAND interplay).
 *
 * Plug-in protocol with ExtCmdSvc (all OSAL sync messages, 84 bytes = 21 words, sender queue id in
 * the word before the payload; an OSAL sync message runs the receiver's callback in the SENDER's
 * thread, docs/RE/usb/0003 s2):
 *   us  -> svc  0x20000001 ATTACH     [2]=our queue [4]=cmd(u16) [5]=in-buffer size [6]=out size
 *                                     reply [1]=0 ok, [3]=handle
 *   svc -> us   0x30000001 START_EVT  (transport activated) -> we arm a receive
 *   us  -> svc  0x20000002 REQ_XFER   [3]=handle [4]=dir (0 host->camera, 0x80 camera->host)
 *                                     [5]=buffer [7]=size [8]=timeout ms (0 = none); reply [1]
 *   svc -> us   0x21000002 XFER_CMP   [4]=dir [9]=status (0 ok) [10]=actual bytes
 *   svc -> us   0x10000002 FINALIZE   only for IMDB-listed plug-ins, so not for us: the end of a
 *                                     session is seen as the svc queue losing its sync receiver
 *                                     (osal_stat_msgq), and we attach again in the next session
 *
 * Timing: the svc exists only during a USB session. ATTACH must land after the transport has
 * registered and before it is activated (START_EVT); a late attach stays inactive until the next
 * plug. The watcher polls every 50 ms (the window measured 130-185 ms in the emulator), waits for
 * the PTP transport's queue (0xE38273) and checks after ATTACH that the transport took our number.
 *
 * Threading rule (docs/RE/usb/0003, the cause of the usb/0002 wedge): every REQ_XFER is sent from
 * inside a callback of the transport thread ("PtpExtCmd"), never from a thread of ours. The
 * transport reports a completion while holding its service semaphore; ExtCmdSvc holds our plug-in
 * lock while it waits for that semaphore. A REQ_XFER from our own thread takes the two in the
 * opposite order and deadlocks the transport thread (and with it USB teardown, auto power-off
 * and the power lever). So the receive callback hands the request to our worker and waits for it
 * at most BUDGET_MS; it posts the response itself. A request that needs longer is answered
 * -115 (EINPROGRESS, "pending"); the host fetches the result later with op 9 RESULT. A worker that is
 * still busy makes new requests answer -16 at once; one that exceeds WATCHDOG_MS is logged with a
 * thread dump and the channel answers -5 until it returns (the stock ext-cmd service has no
 * detach for a non-IMDB plug-in, so "detached" = refuse everything and do not attach again).
 *
 * Constructor rule (docs/RE/usb/0004, the cause of the second-session inject hang): the constructor
 * runs inside a5kinject's dlopen on im.elf's hijacked main thread, with glibc's loader lock held.
 * Any wait there for another im.elf thread can be a deadlock, because that thread may need the
 * loader lock first. Measured: stat() of USBX.KEY on the card is a FUSE request served by im.elf's
 * own FuFsys thread, which was itself waiting for the loader lock (lazy binding of a logging
 * function the first time it logs). So the constructor only starts boot(); all set-up is there.
 *
 * Payload inside the ext-cmd buffers ("A5KX", protocol 3, packages/custom-binary-app/usb/README.md):
 *   request : u32 magic 'A5KX', u16 op, u16 flags, u32 seq, u32 len, len bytes
 *   response: u32 magic 'A5KX', u16 op, s16 status, u32 seq, u32 len, len bytes
 *   open ops (no authentication):
 *     1 PING       echo + "a5kusbx proto=3 key=present|absent auth=0|1"
 *     4 INFO       attach/session counters
 *     5 CHALLENGE  16-byte random nonce (single use, 60 s)
 *     6 AUTH       32-byte HMAC-SHA256(key, "a5kusbx-auth-v2" || nonce) -> authenticated for the
 *                  rest of this USB session (the cable session; a re-plug needs a new AUTH)
 *   authenticated ops (status -13 EACCES without AUTH):
 *     2 READ       u32 off, u32 max, path\0 -- only paths on the allow-list (see path_allowed)
 *     3 EXEC       cmd\0 -- additionally only when /android/a5k/usbx.exec exists (off by default)
 *     7 STATUS     text: guard / card state, launcher result, payload versions, memory
 *     8 LAUNCH     [parts\0] -- run the card launcher after the cable is unplugged (see do_launch)
 *   open, flow control (protocol 3):
 *     9 RESULT     u32 seq of a request answered -115: returns that request's response (its own
 *                  op/seq header) once ready; -115 while still running, -2 when nothing is stored
 *                  (fetched already, another request sent since, or a later USB session)
 *   The key is A5K/USBX.KEY on the card (16..64 bytes), read at every CHALLENGE and never sent.
 *   No key file -> every authenticated op is refused. 5 failed AUTHs end authentication for the
 *   rest of the USB session; after a failed AUTH the next CHALLENGE / AUTH is refused -11 for
 *   0.5 s x failures (no sleeping in a handler).
 *
 * Logs: /android/a5k/usbx.log (tmpfs, rotated to usbx.log.old at 256 KiB). /android/a5k/usbx.dump:
 * create it to get a thread / lock dump in the log (usbx.dumpregs: also stack scans by a signal
 * to every im.elf thread -- diagnostics only). /android/a5k/usbx.online exists while a USB session is up
 * (the LAUNCH wrapper waits for it to go away). Build: see Makefile (docker image a5k-cross).
 */
#define _GNU_SOURCE
#include "remote_panel.h"
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/klog.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

static int g_engine_host;              /* loaded by the im.elf-free host, see is_camera() */

#define A5KX_CMD        0xA5u          /* our ext-cmd number (stock uses 0..6 and 0x23) */
#define A5KX_MAGIC      0x584B3541u    /* "A5KX" little endian */
#define A5KX_PROTO      3
#define EXTCMDSVC_Q     0xE18246u      /* libInfraExtCmdSvc sync queue (ExtCmdSvc ctor) */
#define PTPEXT_Q        0xE38273u      /* libInfraPtpExtCmd ext-cmd side queue (Service ctor, this+96) */
#define IN_SIZE         0x2000u        /* request buffer (host -> camera); requests are small */
#define OUT_SIZE        0x10000u       /* response buffer; MSC transport caps one transfer at 64 KiB */
#define BUDGET_MS       2000u          /* longest the transport thread waits for our worker */
#define WATCHDOG_MS     30000u         /* a handler running longer: dump + refuse everything */
#define ATTACH_WINDOW_MS 1500u         /* attach only this soon after the session came up */
#define OUR_DOMAIN      0x5A           /* OSAL domain of our dynamic queue id */
#define COOKIE          0x41354B58u

#define M_ATTACH        0x20000001
#define M_REQ_XFER      0x20000002
#define M_XFER_CMP      0x21000002
#define M_START_EVT     0x30000001
#define M_PLUGIN_INIT   0x10000001
#define M_FINALIZE      0x10000002

#define OP_PING 1
#define OP_READ 2
#define OP_EXEC 3
#define OP_INFO 4
#define OP_CHALLENGE 5
#define OP_AUTH 6
#define OP_STATUS 7
#define OP_LAUNCH 8
#define OP_RESULT 9
#define OP_PANEL 10

#define RUN       "/android/a5k"
#define CARD      "/android/mnt/sdcard"
#define LOG_PATH  RUN "/usbx.log"
#define EXEC_FLAG RUN "/usbx.exec"
#define STOP_FLAG RUN "/usbx.stop"
#define ONLINE    RUN "/usbx.online"
#define KEY_PATH  CARD "/A5K/USBX.KEY"
#define LAUNCHER  CARD "/A5K/LAUNCH.SH"
#define LAUNCH_OUT RUN "/usbx_launch.out"
#define ARMED_FLAG RUN "/usbx_launch.armed"
#define SHOOTING  RUN "/usbx.shooting"     /* exists while the stock shooting screen is in front */
#define AUTH_TAG  "a5kusbx-auth-v2"
#define MAX_FAILS 5
#define NONCE_TTL 60

typedef void (*osal_cb_t)(void *msg, void *user, void *q);
static int (*p_dynamic_id)(int, int, unsigned *);
static int (*p_reg_sync_cb)(unsigned, void **, osal_cb_t, void *);
static int (*p_valloc)(unsigned, void **, unsigned, int);
static int (*p_snd_sync)(unsigned, void *);
static int (*p_free)(unsigned, void *);
static int (*p_stat)(unsigned, uint32_t *);

/* osal_stat_msgq out[3] = 1 when a sync receiver is registered on the queue: a silent way to see
   whether ExtCmdSvc (created per USB session) is alive. */
static int svc_alive(void)
{
    uint32_t st[4] = { 0, 0, 0, 0 };
    return p_stat(EXTCMDSVC_Q, st) == 0 && st[3] == 1;
}

/* ---- the stock screen in front (for LAUNCH) ------------------------------------------------
 * The stock getters the Track B engine uses (platform/a5000-inproc/engine.h, pinned in libObj.so):
 *   ScalarAppfwIF::IsViewModeDiadem @+0x7098B8      != 0 = Sony UI in front (not an Android app)
 *   viewManagerIf::getCurrentFuncEventMode @+0x394924 = the top view's mode (3-8, 12, 14-17, 20 =
 *     shooting screens, the set resync.cpp accepts; 21 = playback; 23 = menu).
 * Both ignore `this`, read libObj globals and run constantly in the engine itself. Called while a
 * LAUNCH is armed and the cable is out, and for STATUS. */
static unsigned long g_libobj;

static unsigned long lib_base(const char *name)
{
    FILE *fp = fopen("/proc/self/maps", "r");
    char l[512]; unsigned long base = 0;
    if (!fp) return 0;
    while (fgets(l, sizeof l, fp)) {
        if (!strstr(l, name) || !strstr(l, "r-xp")) continue;
        unsigned long st = strtoul(l, 0, 16);
        if (!base || st < base) base = st;
    }
    fclose(fp);
    return base;
}

static int shooting_mode_ok(int m)
{
    switch (m) {
    case 3: case 4: case 5: case 6: case 7: case 8: case 12: case 14: case 15: case 16: case 17: case 20: return 1;
    default: return 0;
    }
}

/* funcMode of the stock top view, or -1 (unresolved) / -2 (an Android app is in front) */
static int stock_funcmode(void)
{
    typedef int (*fn)(const void *);
    if (!g_libobj) g_libobj = lib_base("libObj.so");
    if (!g_libobj) return -1;
    if (((fn)((g_libobj + 0x7098B8) | 1))((const void *)g_libobj) == 0) return -2;
    return ((fn)((g_libobj + 0x394924) | 1))((const void *)g_libobj);
}

static unsigned g_q;                 /* our queue id */
static void *g_rec;
static volatile int g_attached;      /* 1 while ExtCmdSvc knows our cmd */
static volatile uint32_t g_handle;
/* buffers: g_in = armed receive (written by the transport), g_req = the worker's copy of the
   request, g_out = the worker's response, g_alt = responses the transport thread builds itself,
   g_late = a response that missed BUDGET_MS (op 9 RESULT); allocated on first use */
static unsigned char *g_in, *g_req, *g_out, *g_alt, *g_late;
static volatile unsigned g_nattach, g_nstart, g_nreq, g_nfinal, g_nsess;

/* the job hand-off between the transport thread's callback and our worker (all under g_mu) */
enum { J_IDLE, J_QUEUED, J_RUNNING, J_DONE };
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cv_job = PTHREAD_COND_INITIALIZER;   /* -> worker */
static pthread_cond_t g_cv_done;                              /* -> callback (CLOCK_MONOTONIC) */
static int g_job;                    /* J_* */
static int g_job_late;               /* the callback stopped waiting: keep the result in g_late */
static unsigned g_job_len, g_job_sess, g_resp_len;
static uint32_t g_job_seq;
static uint64_t g_job_t0;            /* ms, when the worker took it */
static unsigned g_late_len, g_late_sess;
static uint32_t g_late_seq;
static int g_late_ok;
static unsigned g_nnotaken;          /* plugs on which the transport refused our first receive */
static volatile int g_disabled;      /* the watchdog fired: refuse everything until the worker returns */
static volatile unsigned g_nlate, g_nbusy, g_nwd;

/* authentication state: per USB session, touched by the worker thread only (the watcher resets it
   through g_auth_reset, read by the worker before every request) */
static int g_auth, g_fails;
static volatile int g_auth_reset;
static unsigned char g_nonce[16];
static int g_nonce_ok;
static time_t g_nonce_t;
static uint64_t g_auth_block;        /* ms: CHALLENGE / AUTH refused (-11) until then */

static void ulog(const char *fmt, ...)
{
    char b[720];
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    int n = snprintf(b, sizeof b, "%5ld.%03ld ", (long)ts.tv_sec, ts.tv_nsec / 1000000L);
    va_list ap; va_start(ap, fmt); n += vsnprintf(b + n, sizeof b - n - 1, fmt, ap); va_end(ap);
    if (n > (int)sizeof b - 2) n = sizeof b - 2;
    b[n++] = '\n';
    struct stat st;                           /* tmpfs is RAM: keep at most ~2 x 256 KiB */
    if (stat(LOG_PATH, &st) == 0 && st.st_size > 256 * 1024) rename(LOG_PATH, LOG_PATH ".old");
    int fd = open(LOG_PATH, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd >= 0) { (void)!write(fd, b, n); close(fd); }
}

static int exists(const char *p) { struct stat st; return stat(p, &st) == 0; }

static void msleep(unsigned ms) { struct timespec t = { ms / 1000, (ms % 1000) * 1000000L }; nanosleep(&t, 0); }

static time_t now_s(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec; }
static uint64_t now_ms(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000; }
static int gettid_(void) { return (int)syscall(__NR_gettid); }

/* ---- SHA-256 / HMAC-SHA256 (FIPS 180-4, RFC 2104), small and self-contained ---- */
typedef struct { uint32_t h[8]; uint64_t n; unsigned char b[64]; unsigned bl; } sha256_t;
static const uint32_t K256[64] = {
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
    0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
    0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
    0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
    0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
    0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
    0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
    0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2 };
#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))
static void sha_block(sha256_t *s, const unsigned char *p)
{
    uint32_t w[64], a, b, c, d, e, f, g, h, t1, t2; int i;
    for (i = 0; i < 16; i++) w[i] = (uint32_t)p[4*i] << 24 | (uint32_t)p[4*i+1] << 16 | (uint32_t)p[4*i+2] << 8 | p[4*i+3];
    for (; i < 64; i++) w[i] = (ROR(w[i-2],17) ^ ROR(w[i-2],19) ^ (w[i-2] >> 10)) + w[i-7] + (ROR(w[i-15],7) ^ ROR(w[i-15],18) ^ (w[i-15] >> 3)) + w[i-16];
    a = s->h[0]; b = s->h[1]; c = s->h[2]; d = s->h[3]; e = s->h[4]; f = s->h[5]; g = s->h[6]; h = s->h[7];
    for (i = 0; i < 64; i++) {
        t1 = h + (ROR(e,6) ^ ROR(e,11) ^ ROR(e,25)) + ((e & f) ^ (~e & g)) + K256[i] + w[i];
        t2 = (ROR(a,2) ^ ROR(a,13) ^ ROR(a,22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d; s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
}
static void sha_init(sha256_t *s)
{
    static const uint32_t iv[8] = { 0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19 };
    memcpy(s->h, iv, sizeof iv); s->n = 0; s->bl = 0;
}
static void sha_upd(sha256_t *s, const void *d, size_t n)
{
    const unsigned char *p = d;
    s->n += n;
    while (n) {
        unsigned k = 64 - s->bl; if (k > n) k = n;
        memcpy(s->b + s->bl, p, k); s->bl += k; p += k; n -= k;
        if (s->bl == 64) { sha_block(s, s->b); s->bl = 0; }
    }
}
static void sha_fin(sha256_t *s, unsigned char out[32])
{
    uint64_t bits = s->n * 8; unsigned char z = 0x80; int i;
    sha_upd(s, &z, 1); z = 0;
    while (s->bl != 56) sha_upd(s, &z, 1);
    unsigned char L[8]; for (i = 0; i < 8; i++) L[i] = (unsigned char)(bits >> (56 - 8 * i));
    sha_upd(s, L, 8);
    for (i = 0; i < 8; i++) { out[4*i] = s->h[i] >> 24; out[4*i+1] = s->h[i] >> 16; out[4*i+2] = s->h[i] >> 8; out[4*i+3] = s->h[i]; }
}
static void hmac_sha256(const unsigned char *key, size_t kl, const void *m1, size_t l1, const void *m2, size_t l2, unsigned char out[32])
{
    unsigned char k[64], pad[64], ih[32]; sha256_t s; int i;
    memset(k, 0, sizeof k);
    if (kl > 64) { sha_init(&s); sha_upd(&s, key, kl); sha_fin(&s, k); } else memcpy(k, key, kl);
    for (i = 0; i < 64; i++) pad[i] = k[i] ^ 0x36;
    sha_init(&s); sha_upd(&s, pad, 64); sha_upd(&s, m1, l1); sha_upd(&s, m2, l2); sha_fin(&s, ih);
    for (i = 0; i < 64; i++) pad[i] = k[i] ^ 0x5c;
    sha_init(&s); sha_upd(&s, pad, 64); sha_upd(&s, ih, 32); sha_fin(&s, out);
    memset(k, 0, sizeof k); memset(pad, 0, sizeof pad);
}

/* the shared secret: A5K/USBX.KEY, 16..64 bytes (a trailing newline is not part of it). 0 = none */
static int read_key(unsigned char *k)
{
    int fd = open(KEY_PATH, O_RDONLY);
    if (fd < 0) return 0;
    int n = read(fd, k, 65); close(fd);
    while (n > 0 && (k[n - 1] == '\n' || k[n - 1] == '\r')) n--;
    if (n < 16 || n > 64) { memset(k, 0, 65); return 0; }
    return n;
}

/* ---- file read allow-list --------------------------------------------------------------------
 * After realpath() (no "..", no symlink escapes) a path must be
 *   - under /android/a5k/ (tmpfs: our logs, launcher output), or
 *   - a file directly in the card's A5K/ folder whose name ends in .LOG or .OLD (launcher logs),
 * and never the key file. Everything else -> -EACCES. */
static int allowed_name(const char *p)
{
    if (!strncmp(p, RUN "/", sizeof RUN)) return 1;
    if (!strncmp(p, CARD "/A5K/", sizeof CARD + 4)) {
        const char *name = p + sizeof CARD + 4;
        size_t n = strlen(name);
        if (strchr(name, '/') || n < 5) return 0;
        if (!strcasecmp(name, "USBX.KEY")) return 0;
        if (!strcasecmp(name + n - 4, ".LOG") || !strcasecmp(name + n - 4, ".OLD")) return 1;
    }
    return 0;
}

/* 1 = allowed (out = resolved path), 0 = refused, -1 = allowed name but not there (errno set).
   The name as given must pass first, so that a refused path does not reveal whether it exists. */
static int path_allowed(const char *in, char *out, size_t outsz)
{
    char rp[PATH_MAX];
    out[0] = 0;
    if (in[0] != '/' || strstr(in, "/../") || strstr(in, "/./") || strstr(in, "//")) return 0;
    if (!allowed_name(in)) return 0;
    if (!realpath(in, rp)) return -1;                 /* errno set */
    snprintf(out, outsz, "%s", rp);
    return allowed_name(rp);                          /* symlinks must not lead out either */
}


/* ---- diagnostics: thread / lock dump (watchdog, or /android/a5k/usbx.dump) -------------------
 * Our plug-in object in ExtCmdSvc (= the ATTACH handle, ExtCmdSvc_PlugIn, 0x78 bytes): +104 state
 * (4 attached, 0 may receive, 1 transfer pending, 2 data received, 3 finalizing), +108 transport
 * queue, +112 / +116 MWF::ObjLock* (pthread mutex at +4: glibc lock word, count, owner tid).
 * PtpExtCmd::Service singleton: libInfraPtpExtCmd.so .data +0xFF84; +28 UFW::Sem "ptpExt.map"
 * (OSAL semaphore id at Sem+4; osal_stat_sem -> locked, owner thread pointer, waiters), +40 the
 * transport thread's OSAL id. /proc/<pid>/syscall does not exist on this kernel: with
 * /android/a5k/usbx.dumpregs a signal to each thread records pc / lr / sp / thread pointer and the
 * stack above sp is scanned for code addresses (lib+offset). Read-only otherwise. */
#define DIAG_SIG 54
static int (*p_stat_sem)(int, uint32_t *);
static volatile unsigned long g_cap_pc, g_cap_sp, g_cap_lr, g_cap_tp;
static volatile int g_cap_done;
static unsigned long g_tx_lo[64], g_tx_hi[64];
static char g_tx_nm[64][40];
static int g_ntx;

static void cap_handler(int sig, siginfo_t *si, void *uc)
{
    ucontext_t *u = (ucontext_t *)uc; unsigned long tp;
    (void)sig; (void)si;
    __asm__ volatile("mrc p15, 0, %0, c13, c0, 3" : "=r"(tp));
    g_cap_pc = u->uc_mcontext.arm_pc; g_cap_sp = u->uc_mcontext.arm_sp; g_cap_lr = u->uc_mcontext.arm_lr; g_cap_tp = tp;
    __sync_synchronize(); g_cap_done = 1;
}

static int capture_regs(int tid)
{
    static int inst;
    if (!inst) {
        struct sigaction sa; memset(&sa, 0, sizeof sa);
        sa.sa_sigaction = cap_handler; sa.sa_flags = SA_SIGINFO | SA_RESTART;
        sigaction(DIAG_SIG, &sa, 0); inst = 1;
    }
    g_cap_done = 0;
    if (syscall(__NR_tgkill, getpid(), tid, DIAG_SIG)) return 0;
    for (int i = 0; i < 100 && !g_cap_done; i++) msleep(10);
    return g_cap_done;
}

static void load_text_maps(void)
{
    FILE *fp = fopen("/proc/self/maps", "r"); char l[512]; g_ntx = 0;
    if (!fp) return;
    while (fgets(l, sizeof l, fp) && g_ntx < 64) {
        unsigned long a, b; char perm[8], path[400] = "";
        if (sscanf(l, "%lx-%lx %7s %*s %*s %*s %399s", &a, &b, perm, path) < 3 || perm[2] != 'x') continue;
        char *sl = strrchr(path, '/');
        g_tx_lo[g_ntx] = a; g_tx_hi[g_ntx] = b; snprintf(g_tx_nm[g_ntx], sizeof g_tx_nm[0], "%s", sl ? sl + 1 : path);
        g_ntx++;
    }
    fclose(fp);
}

static int sym_of(unsigned long a, char *o, size_t n)
{
    for (int i = 0; i < g_ntx; i++) if (a >= g_tx_lo[i] && a < g_tx_hi[i]) {
        unsigned long base = g_tx_lo[i];
        for (int j = 0; j < g_ntx; j++) if (!strcmp(g_tx_nm[j], g_tx_nm[i]) && g_tx_lo[j] < base) base = g_tx_lo[j];
        snprintf(o, n, "%s+%lx", g_tx_nm[i], a - base); return 1;
    }
    return 0;
}

static unsigned long map_end(unsigned long a)          /* end of the mapping that holds a, 0 = none */
{
    FILE *fp = fopen("/proc/self/maps", "r"); char l[512]; unsigned long r = 0;
    if (!fp) return 0;
    while (fgets(l, sizeof l, fp)) { unsigned long x, y; if (sscanf(l, "%lx-%lx", &x, &y) == 2 && a >= x && a < y) { r = y; break; } }
    fclose(fp); return r;
}

static void rd_small(const char *p, char *o, size_t n)
{
    int fd = open(p, O_RDONLY); o[0] = 0; if (fd < 0) return;
    int r = read(fd, o, n - 1); close(fd); if (r < 0) r = 0; o[r] = 0;
    while (r > 0 && (o[r - 1] == '\n' || o[r - 1] == ' ')) o[--r] = 0;
}

static void mutex_desc(const char *tag, uint32_t objlock, char *o, size_t n)
{
    if (!objlock || !map_end(objlock)) { snprintf(o, n, "%s=none", tag); return; }
    const uint32_t *m = (const uint32_t *)(uintptr_t)(objlock + 4);
    snprintf(o, n, "%s@%08x lock=%x owner=%d", tag, objlock + 4, m[0], (int)m[2]);
}

static void diag_dump(const char *why)
{
    char l[700], p[96], a[120], b[120];
    int regs = exists(RUN "/usbx.dumpregs");
    uint32_t h = g_handle;
    ulog("DIAG begin (%s): job=%d late=%d disabled=%d handle=%08x", why, g_job, g_job_late, g_disabled, h);
    if (h && map_end(h)) {
        const uint32_t *pl = (const uint32_t *)(uintptr_t)h;
        mutex_desc("lock112", pl[28], a, sizeof a); mutex_desc("lock116", pl[29], b, sizeof b);
        ulog("DIAG plug-in state=%u transport=%08x %s %s", pl[26], pl[27], a, b);
    }
    {
        unsigned long base = lib_base("libInfraPtpExtCmd.so");
        if (base && p_stat_sem) {
            uint32_t svc = *(const uint32_t *)(base + 0xFF84);
            if (svc && map_end(svc)) {
                const uint32_t *sv = (const uint32_t *)(uintptr_t)svc; uint32_t st[3] = { 0, 0, 0 };
                int rc = p_stat_sem((int)sv[8], st);           /* Sem object at +28, id at Sem+4 = word 8 */
                ulog("DIAG PtpExtCmd service %08x thread-osal-id %u sem %08x stat rc=%d locked=%u owner-tp=%08x waiters=%u",
                     svc, sv[10], sv[8], rc, st[0], st[1], st[2]);
            }
        }
    }
    load_text_maps();
    DIR *d = opendir("/proc/self/task"); struct dirent *e;
    if (!d) return;
    while ((e = readdir(d)) != 0) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        char comm[32], st[400], wch[64];
        snprintf(p, sizeof p, "/proc/self/task/%s/comm", e->d_name); rd_small(p, comm, sizeof comm);
        snprintf(p, sizeof p, "/proc/self/task/%s/stat", e->d_name); rd_small(p, st, sizeof st);
        snprintf(p, sizeof p, "/proc/self/task/%s/wchan", e->d_name); rd_small(p, wch, sizeof wch);
        char *rp = strrchr(st, ')'); char state = rp && rp[1] ? rp[2] : '?';
        if (!regs && strcmp(comm, "PtpExtCmd") && strcmp(comm, "UsbControl") && strncmp(comm, "Mtp", 3)
            && strcmp(comm, "im.elf") && strcmp(comm, "ObjMediaServer") && strcmp(comm, "MassStorageServ")) continue;
        int n = snprintf(l, sizeof l, "DIAG tid %s %-16s %c wchan=%s", e->d_name, comm, state, wch);
        int tid = atoi(e->d_name);
        if (regs && tid != gettid_() && capture_regs(tid)) {
            unsigned long sp = g_cap_sp; char sy[64];
            n += snprintf(l + n, sizeof l - n, " tp=%08lx", g_cap_tp);
            if (sym_of(g_cap_pc, sy, sizeof sy)) n += snprintf(l + n, sizeof l - n, " pc=%s", sy);
            if (sym_of(g_cap_lr & ~1ul, sy, sizeof sy)) n += snprintf(l + n, sizeof l - n, " lr=%s", sy);
            unsigned long end = map_end(sp); int lim = end > sp ? (int)((end - sp) / 4) : 0, got = 0;
            if (lim > 512) lim = 512;
            for (int i = 0; i < lim && got < 14 && n < (int)sizeof l - 50; i++) {
                unsigned long w = ((const unsigned long *)sp)[i];
                if (sym_of(w & ~1ul, sy, sizeof sy) && !strstr(sy, "libc-") && !strstr(sy, "libpthread"))
                    { n += snprintf(l + n, sizeof l - n, " <%s", sy); got++; }
            }
        }
        ulog("%s", l);
    }
    closedir(d);
    ulog("DIAG end");
}

/* One synchronous message to ExtCmdSvc. Copies the reply back into w[]. */
static int svc_send(uint32_t w[21])
{
    void *m = 0;
    int rc = p_valloc(EXTCMDSVC_Q, &m, 84, 1);
    if (rc || !m) return rc ? rc : -1;
    memcpy(m, w, 84);
    ((uint32_t *)m)[-1] = g_q;               /* sender id (what the stock plug-ins put there) */
    rc = p_snd_sync(EXTCMDSVC_Q, m);
    memcpy(w, m, 84);
    p_free(EXTCMDSVC_Q, m);
    return rc;
}

static int req_xfer(int dir, void *buf, unsigned size, unsigned tmo_ms)
{
    uint32_t w[21]; memset(w, 0, sizeof w);
    w[0] = M_REQ_XFER; w[2] = g_q; w[3] = g_handle; w[4] = dir;
    w[5] = (uint32_t)(uintptr_t)buf; w[7] = size; w[8] = tmo_ms; w[20] = COOKIE;
    int rc = svc_send(w);
    g_nreq++;
    if (rc || w[1]) { ulog("REQ_XFER dir=0x%x size=%u: osal rc=%d status=%d", dir, size, rc, (int)w[1]); return -1; }
    return 0;
}

/* both run only in the transport thread (inside one of its callbacks) or before activation */
static int arm_receive(void) { memset(g_in, 0, 32); return req_xfer(0, g_in, IN_SIZE, 0); }

/* ---- the A5KX request handlers (run in our worker thread) ---- */
static unsigned put_resp_to(unsigned char *buf, uint16_t op, int16_t st, uint32_t seq, unsigned len)
{
    uint32_t *h = (uint32_t *)buf;
    h[0] = A5KX_MAGIC; h[1] = op | ((uint32_t)(uint16_t)st << 16); h[2] = seq; h[3] = len;
    return 16 + len;
}
static unsigned put_resp(uint16_t op, int16_t st, uint32_t seq, unsigned len) { return put_resp_to(g_out, op, st, seq, len); }

/* run sh -c cmd, collect at most cap bytes of output, 8 s cap (*capped = 1 when it hit the cap) */
static unsigned do_exec(const char *cmd, unsigned char *out, unsigned cap, int *capped)
{
    *capped = 0;
    int p[2];
    if (pipe(p)) return snprintf((char *)out, cap, "pipe: %s", strerror(errno));
    pid_t pid = vfork();
    if (pid == 0) {
        dup2(p[1], 1); dup2(p[1], 2);
        for (int fd = 3; fd < 1024; fd++) close(fd);    /* no im.elf descriptors in the shell */
        execl("/bin/sh", "sh", "-c", cmd, (char *)0);
        _exit(127);
    }
    close(p[1]);
    if (pid < 0) { close(p[0]); return snprintf((char *)out, cap, "vfork: %s", strerror(errno)); }
    unsigned n = 0;
    struct timespec t0; clock_gettime(CLOCK_MONOTONIC, &t0);
    fcntl(p[0], F_SETFL, O_NONBLOCK);
    for (;;) {
        ssize_t r = read(p[0], out + n, cap - n);
        if (r > 0) { n += r; if (n >= cap) break; continue; }
        if (r == 0) break;
        struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
        if (t.tv_sec - t0.tv_sec > 8) { kill(pid, SIGKILL); *capped = 1; break; }
        msleep(20);
    }
    close(p[0]);
    waitpid(pid, 0, WNOHANG);                 /* im.elf may reap it itself; ignore ECHILD */
    return n;
}

/* append "key: value" text; returns new length */
static unsigned addf(char *b, unsigned n, unsigned cap, const char *fmt, ...)
{
    if (n >= cap) return n;
    va_list ap; va_start(ap, fmt); int r = vsnprintf(b + n, cap - n, fmt, ap); va_end(ap);
    if (r < 0) return n;
    return n + r < cap ? n + r : cap - 1;
}

/* last line of file f that contains s (or starts with s if prefix) -> out; 1 = found */
static int last_line(const char *f, const char *s, char *out, size_t outsz)
{
    FILE *fp = fopen(f, "r");
    char l[512]; int found = 0;
    if (!fp) return 0;
    while (fgets(l, sizeof l, fp)) {
        if (strstr(l, s)) { snprintf(out, outsz, "%s", l); found = 1; }
    }
    fclose(fp);
    if (found) { size_t n = strlen(out); while (n && (out[n-1] == '\n' || out[n-1] == '\r')) out[--n] = 0; }
    return found;
}

/* last kernel-log line containing s (klogctl READ_ALL; the ring buffer may have rotated it out) */
static int last_klog(const char *s, char *out, size_t outsz)
{
    int len = klogctl(10, 0, 0);              /* SYSLOG_ACTION_SIZE_BUFFER */
    if (len <= 0 || len > (1 << 20)) len = 1 << 17;
    char *b = malloc(len + 1);
    if (!b) return 0;
    int n = klogctl(3, b, len);               /* SYSLOG_ACTION_READ_ALL */
    int found = 0;
    if (n > 0) {
        b[n] = 0;
        char *p = b, *e;
        while ((e = strchr(p, '\n')) != 0 || *p) {
            if (e) *e = 0;
            if (strstr(p, s)) { snprintf(out, outsz, "%s", p); found = 1; }
            if (!e) break;
            p = e + 1;
        }
    }
    free(b);
    return found;
}

static unsigned do_status(char *b, unsigned cap)
{
    char l[512]; unsigned n = 0; int guard = 0;
    n = addf(b, n, cap, "a5kusbx proto=%d pid=%d session=%u auth=%d\n", A5KX_PROTO, (int)getpid(), g_nsess, g_auth);
    if (last_line("/proc/uptime", "", l, sizeof l)) n = addf(b, n, cap, "uptime: %s\n", l);
    if (last_line("/proc/meminfo", "MemFree:", l, sizeof l)) n = addf(b, n, cap, "%s\n", l);
    if (last_line("/proc/modules", "a5k_nandguard ", l, sizeof l)) { guard = 1; n = addf(b, n, cap, "guard: loaded (%s)\n", l); }
    else n = addf(b, n, cap, "guard: not loaded (camera on its internal NAND)\n");
    if (guard) {
        if (last_klog("a5k_nandguard: HB sd", l, sizeof l)) {
            char *c = strstr(l, "| card ");
            n = addf(b, n, cap, "card state (last guard heartbeat): %s\n", c ? c + 2 : l);
        } else n = addf(b, n, cap, "card state: no guard heartbeat in the kernel log (none yet, or rotated out; "
                        "the guard has no state file)\n");
        if (last_klog("CARD DETACHED", l, sizeof l)) n = addf(b, n, cap, "detached: %s\n", l);
        if (last_klog("NOHOT armed", l, sizeof l)) n = addf(b, n, cap, "nohot: armed (kernel log)\n");
        else if (last_line(CARD "/A5K/LAUNCH.LOG", "NOHOT armed", l, sizeof l))
            n = addf(b, n, cap, "nohot: kernel log rotated; last launcher log line: %.120s\n", l);
        else n = addf(b, n, cap, "nohot: no 'NOHOT armed' line found\n");
    }
    {
        int fm = stock_funcmode();
        n = addf(b, n, cap, "stock screen: funcMode %d (%s)\n", fm, fm == -2 ? "Android app in front" : fm == -1 ? "unresolved"
                 : shooting_mode_ok(fm) ? "shooting" : fm == 21 ? "playback" : fm == 23 ? "menu" : "other");
    }
    n = addf(b, n, cap, "markers: bkreload.done=%d resync.done=%d launch.lock=%d stop=%d\n",
             exists(RUN "/bkreload.done"), exists(RUN "/resync.done"), exists(RUN "/launch.lock"), exists(RUN "/stop"));
    {   /* our own address space: what is injected */
        FILE *fp = fopen("/proc/self/maps", "r"); int ui = 0, rs = 0, ux = 0;
        if (fp) { while (fgets(l, sizeof l, fp)) { if (strstr(l, "a5kinproc")) ui = 1; if (strstr(l, "a5kresync")) rs = 1; if (strstr(l, "a5kusbx")) ux = 1; } fclose(fp); }
        n = addf(b, n, cap, "im.elf maps: a5kinproc=%d a5kresync=%d a5kusbx=%d\n", ui, rs, ux);
    }
    if (last_line(RUN "/ui.log", "uicore UI running", l, sizeof l)) n = addf(b, n, cap, "ui: %s\n", l);
    if (last_line(RUN "/ui.log", "loop ended", l, sizeof l)) n = addf(b, n, cap, "ui: %s\n", l);
    if (last_line(CARD "/A5K/LAUNCH.LOG", "result: ", l, sizeof l)) n = addf(b, n, cap, "launcher (card log): %s\n", l);
    if (last_line(CARD "/A5K/LAUNCH.LOG", "FAIL", l, sizeof l)) n = addf(b, n, cap, "launcher last FAIL line: %s\n", l);
    if (g_engine_host && last_line(RUN "/replace.log", "RUNNING", l, sizeof l)) n = addf(b, n, cap, "im.elf-free start: %s\n", l);
    if (last_line(LAUNCH_OUT, "", l, sizeof l)) n = addf(b, n, cap, "usbx launch: %s\n", l);
    if (last_line(RUN "/b2e.out", "", l, sizeof l)) n = addf(b, n, cap, "app start: %s\n", l);
    {   /* payload versions: MD5SUMS on the card */
        FILE *fp = fopen(CARD "/A5K/MD5SUMS", "r");
        if (fp) { while (fgets(l, sizeof l, fp)) { size_t k = strlen(l); while (k && (l[k-1] == '\n' || l[k-1] == '\r')) l[--k] = 0; n = addf(b, n, cap, "md5sums: %s\n", l); } fclose(fp); }
        else n = addf(b, n, cap, "md5sums: card A5K/MD5SUMS not readable (%s)\n", strerror(errno));
    }
    return n;
}

/* LAUNCH: the card launcher must start with the shooting screen in front (engine resync,
 * custom UI; docs/RE/boot/0023 s3). While a USB cable is in, the camera shows its "USB mode"
 * screen, and after the unplug it goes to PLAYBACK (measured, docs/RE/usb/0002), not to the
 * shooting screen. So the request only ARMS the start: a detached shell (reparented to init, not
 * a child of im.elf once its sh -c exits) waits until /android/a5k/usbx.online is gone (cable
 * unplugged, at most 10 min), then until /android/a5k/usbx.shooting exists (kept by the watcher
 * while the stock shooting screen is in front; the user leaves playback, e.g. with PLAY; at most
 * 10 min), then 2 s, then runs LAUNCH.SH with the requested parts.
 * Output and "exit=N" go to /android/a5k/usbx_launch.out. */
static int do_launch(const char *parts, char *msg, unsigned cap)
{
    if (g_engine_host) { snprintf(msg, cap, "refused: the im.elf-free CFW is running"); return -16; }
    if (!exists(LAUNCHER)) { snprintf(msg, cap, "refused: %s not on the card", LAUNCHER); return -2; }
    if (exists(RUN "/launch.lock")) { snprintf(msg, cap, "refused: a launcher run is in progress (launch.lock)"); return -16; }
    if (exists(ARMED_FLAG)) { snprintf(msg, cap, "refused: a start is already armed (waits for the cable to be unplugged)"); return -16; }
    for (const char *p = parts; *p; p++)               /* parts go into a shell line: whitelist */
        if (!((*p >= 'a' && *p <= 'z') || *p == ',')) { snprintf(msg, cap, "refused: bad parts '%s'", parts); return -22; }
    char cmd[1100];
    snprintf(cmd, sizeof cmd,
        "PATH=/bin:/sbin:/usr/bin:/usr/sbin; export PATH; ( echo armed > " ARMED_FLAG "; i=0; "
        "while [ -e " ONLINE " ] && [ $i -lt 600 ]; do busybox sleep 1; i=$((i+1)); done; "
        "if [ -e " ONLINE " ]; then echo 'usbx-launch: cable still in after 600 s -- launcher not started' > " LAUNCH_OUT "; "
        "else echo \"usbx-launch: cable out after ~${i} s; waiting for the shooting screen\" > " LAUNCH_OUT "; "
        "j=0; while [ ! -e " SHOOTING " ] && [ $j -lt 600 ]; do busybox sleep 1; j=$((j+1)); done; "
        "if [ ! -e " SHOOTING " ]; then echo 'usbx-launch: no shooting screen after 600 s -- launcher not started' >> " LAUNCH_OUT "; "
        "else busybox sleep 2; echo \"usbx-launch: shooting screen after ~${j} s; starting the launcher (parts %s)\" >> " LAUNCH_OUT "; "
        "%s%s%s sh " LAUNCHER " >> " LAUNCH_OUT " 2>&1; echo \"exit=$?\" >> " LAUNCH_OUT "; fi; fi; "
        "busybox rm -f " ARMED_FLAG " ) </dev/null >/dev/null 2>&1 &",
        parts[0] ? parts : "default", parts[0] ? "A5K_PARTS=" : "", parts, parts[0] ? "" : "");
    pid_t pid = fork();                        /* rare: fork (not vfork) keeps the caller's state simple */
    if (pid == 0) {
        for (int fd = 3; fd < 1024; fd++) close(fd);    /* no im.elf descriptors in the shell */
        execl("/bin/sh", "sh", "-c", cmd, (char *)0);
        _exit(127);
    }
    if (pid < 0) { snprintf(msg, cap, "fork: %s", strerror(errno)); return -errno; }
    waitpid(pid, 0, 0);                        /* sh -c returns at once (the work is backgrounded) */
    snprintf(msg, cap, "armed: unplug the cable, then bring the camera to its shooting screen (it shows playback "
             "after USB); the launcher starts ~2 s later "
             "(parts %s); result in %s and A5K/LAUNCH.LOG", parts[0] ? parts : "default", LAUNCH_OUT);
    return 0;
}

static unsigned handle_request(unsigned rxlen)
{
    const uint32_t *h = (const uint32_t *)g_req;
    unsigned char *pl = g_out + 16;
    unsigned cap = OUT_SIZE - 16;
    if (g_auth_reset) { g_auth_reset = 0; g_auth = 0; g_fails = 0; g_nonce_ok = 0; g_auth_block = 0; }
    if (rxlen < 16 || h[0] != A5KX_MAGIC) {
        ulog("bad request: rxlen=%u magic=%08x", rxlen, rxlen >= 4 ? h[0] : 0);
        return put_resp(0, -1, 0, 0);
    }
    uint16_t op = h[1] & 0xffff;
    uint32_t seq = h[2], len = h[3];
    if (len > rxlen - 16) len = rxlen - 16;
    const unsigned char *rq = g_req + 16;
    unsigned char key[65];
    int needs_auth = op == OP_READ || op == OP_EXEC || op == OP_STATUS || op == OP_LAUNCH || op == OP_PANEL;
    if (needs_auth && !g_auth) {
        ulog("op %u refused: not authenticated", op);
        int n = snprintf((char *)pl, cap, "refused: authenticate first (CHALLENGE + AUTH with the key in A5K/USBX.KEY)");
        return put_resp(op, -13, seq, n);
    }
    switch (op) {
    case OP_PING: {                           /* PING: echo the payload after an identity line */
        int kl = read_key(key); memset(key, 0, sizeof key);
        int n = snprintf((char *)pl, cap, "a5kusbx proto=%d key=%s auth=%d attach=%u start=%u echo=",
                         A5KX_PROTO, kl ? "present" : "absent", g_auth, g_nattach, g_nstart);
        if (len > cap - n) len = cap - n;
        memcpy(pl + n, rq, len);
        ulog("PING seq=%u len=%u", seq, len);
        return put_resp(op, 0, seq, n + len);
    }
    case OP_CHALLENGE: {
        if (now_ms() < g_auth_block) return put_resp(op, -11, seq, snprintf((char *)pl, cap, "slow down: retry in %u ms", (unsigned)(g_auth_block - now_ms())));
        int kl = read_key(key); memset(key, 0, sizeof key);
        if (!kl) { ulog("CHALLENGE: no usable key (%s, 16..64 bytes)", KEY_PATH); return put_resp(op, -2, seq, snprintf((char *)pl, cap, "no key: put 16..64 secret bytes into A5K/USBX.KEY on the card")); }
        if (g_fails >= MAX_FAILS) { ulog("CHALLENGE refused: %d failed AUTHs in this USB session", g_fails); return put_resp(op, -1, seq, snprintf((char *)pl, cap, "locked: too many failed AUTHs, re-plug the cable")); }
        int fd = open("/dev/urandom", O_RDONLY), r = fd >= 0 ? read(fd, g_nonce, 16) : -1;
        if (fd >= 0) close(fd);
        if (r != 16) return put_resp(op, -5, seq, 0);
        g_nonce_ok = 1; g_nonce_t = now_s();
        memcpy(pl, g_nonce, 16);
        ulog("CHALLENGE issued");
        return put_resp(op, 0, seq, 16);
    }
    case OP_AUTH: {
        unsigned char mac[32];
        if (now_ms() < g_auth_block) { g_nonce_ok = 0; return put_resp(op, -11, seq, snprintf((char *)pl, cap, "slow down: retry in %u ms", (unsigned)(g_auth_block - now_ms()))); }
        int kl = read_key(key);
        int ok = 0;
        if (kl && g_nonce_ok && now_s() - g_nonce_t <= NONCE_TTL && len == 32 && g_fails < MAX_FAILS) {
            hmac_sha256(key, kl, AUTH_TAG, sizeof AUTH_TAG - 1, g_nonce, 16, mac);
            unsigned char d = 0; for (int i = 0; i < 32; i++) d |= mac[i] ^ rq[i];   /* constant time */
            ok = d == 0;
        }
        memset(key, 0, sizeof key); memset(mac, 0, sizeof mac);
        g_nonce_ok = 0;                        /* single use, also after a failure */
        if (ok) { g_auth = 1; ulog("AUTH ok"); return put_resp(op, 0, seq, snprintf((char *)pl, cap, "authenticated for this USB session")); }
        g_fails++;
        ulog("AUTH failed (%d/%d)", g_fails, MAX_FAILS);
        g_auth_block = now_ms() + 500u * g_fails;   /* slow down guessing (no sleeping here) */
        return put_resp(op, -13, seq, snprintf((char *)pl, cap, "authentication failed (%d/%d)", g_fails, MAX_FAILS));
    }
    case OP_READ: {                           /* READ: u32 offset, u32 max, path */
        if (len < 9) return put_resp(op, -22, seq, 0);
        uint32_t off = ((const uint32_t *)rq)[0], max = ((const uint32_t *)rq)[1];
        char path[256], real[PATH_MAX]; unsigned pl_len = len - 8 < sizeof path - 1 ? len - 8 : sizeof path - 1;
        memcpy(path, rq + 8, pl_len); path[pl_len] = 0;
        real[0] = 0;
        int a = path_allowed(path, real, sizeof real);
        if (a < 0) { int e = errno; ulog("READ %s: %s", path, strerror(e)); return put_resp(op, -e, seq, 0); }
        if (a == 0) { ulog("READ %s (%s) refused: not on the allow-list", path, real); return put_resp(op, -13, seq, snprintf((char *)pl, cap, "refused: %s is not on the read allow-list", path)); }
        if (max > cap) max = cap;
        int fd = open(real, O_RDONLY);
        if (fd < 0) { ulog("READ %s: %s", real, strerror(errno)); return put_resp(op, -errno, seq, 0); }
        ssize_t r = pread(fd, pl, max, off);
        int e = errno; close(fd);
        ulog("READ %s off=%u max=%u -> %d", real, off, max, (int)r);
        if (r < 0) return put_resp(op, -e, seq, 0);
        return put_resp(op, 0, seq, (unsigned)r);
    }
    case OP_EXEC: {                           /* EXEC (opt-in) */
        if (!exists(EXEC_FLAG)) { ulog("EXEC refused (no %s)", EXEC_FLAG); return put_resp(op, -1, seq, snprintf((char *)pl, cap, "refused: shell exec is off (no %s)", EXEC_FLAG)); }
        char cmd[1024]; unsigned cl = len < sizeof cmd - 1 ? len : sizeof cmd - 1;
        memcpy(cmd, rq, cl); cmd[cl] = 0;
        int capped;
        unsigned n = do_exec(cmd, pl, cap, &capped);
        ulog("EXEC '%s' -> %u bytes%s", cmd, n, capped ? " (killed at the 8 s cap)" : "");
        return put_resp(op, capped ? -62 : 0, seq, n);          /* -62 ETIME: output so far */
    }
    case OP_INFO: {
        int n = snprintf((char *)pl, cap, "attached=%d handle=%08x queue=%08x attach=%u start=%u req=%u final=%u session=%u late=%u busy=%u watchdog=%u not-taken=%u",
                         g_attached, g_handle, g_q, g_nattach, g_nstart, g_nreq, g_nfinal, g_nsess, g_nlate, g_nbusy, g_nwd, g_nnotaken);
        return put_resp(op, 0, seq, n);
    }
    case OP_PANEL: {
        if (len != 1 || rq[0] >= A5K_PANEL_INPUT_COUNT)
            return put_resp(op, -EINVAL, seq, 0);
        void *ui = dlopen(RUN "/a5kinproc.so", RTLD_NOW | RTLD_NOLOAD);
        if (!ui) ui = dlopen(RUN "/ui.so", RTLD_NOW | RTLD_NOLOAD);      /* im.elf-free CFW */
        if (!ui) return put_resp(op, -ENODEV, seq, 0);
        int (*panel)(unsigned) = (int (*)(unsigned))dlsym(ui, "a5k_remote_panel");
        int rc = panel ? panel(rq[0]) : -ENOSYS;
        dlclose(ui);
        // A new PPM at the fixed tmpfs path is available only on success.
        return put_resp(op, rc, seq, 0);
    }
    case OP_STATUS: {
        unsigned n = do_status((char *)pl, cap);
        ulog("STATUS -> %u bytes", n);
        return put_resp(op, 0, seq, n);
    }
    case OP_LAUNCH: {
        char parts[64]; unsigned pl_len = len < sizeof parts - 1 ? len : sizeof parts - 1;
        memcpy(parts, rq, pl_len); parts[pl_len] = 0;
        int rc = do_launch(parts, (char *)pl, cap);
        ulog("LAUNCH '%s' -> %d: %s", parts, rc, (char *)pl);
        return put_resp(op, rc, seq, strlen((char *)pl));
    }
    default:
        return put_resp(op, -38, seq, 0);
    }
}

/* ---- the transport-thread side --------------------------------------------------------------
 * on_msg runs inside ExtCmdSvc's SndMsgToUpperSync, in the thread that sent the message to
 * ExtCmdSvc: the PTP transport thread "PtpExtCmd" for START_EVT and XFER_CMP. That thread holds the
 * transport's service semaphore and our plug-in lock +116 here; ExtCmdSvc has released lock +112.
 * A REQ_XFER from here is the stock pattern (ScalarExtCmdPlugIn::ReqTranserCmp): the semaphore is
 * re-entrant for its owner thread. Everything below therefore posts REQ_XFER only from here, and
 * never waits longer than BUDGET_MS. */
static unsigned quick_resp(uint16_t op, int16_t st, uint32_t seq, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    int n = vsnprintf((char *)g_alt + 16, 240, fmt, ap); va_end(ap);
    if (n < 0) n = 0;
    if (n > 239) n = 239;
    return put_resp_to(g_alt, op, st, seq, (unsigned)n);
}

static void send_resp(const unsigned char *buf, unsigned n)
{
    if (req_xfer(0x80, (void *)buf, n, 10000) != 0) arm_receive();   /* refused: back to receiving */
}

static void on_request(unsigned rxlen)
{
    const uint32_t *h = (const uint32_t *)g_in;
    uint16_t op = rxlen >= 16 && h[0] == A5KX_MAGIC ? (uint16_t)(h[1] & 0xffff) : 0;
    uint32_t seq = rxlen >= 16 ? h[2] : 0;
    if (rxlen > IN_SIZE) rxlen = IN_SIZE;
    if (g_disabled) { send_resp(g_alt, quick_resp(op, -5, seq, "channel disabled: a request handler exceeded %u s (see usbx.log); reboot the camera", WATCHDOG_MS / 1000)); return; }
    pthread_mutex_lock(&g_mu);
    if (op == OP_RESULT) {                    /* answered here, without the worker */
        uint32_t want = rxlen >= 20 ? ((const uint32_t *)(g_in + 16))[0] : 0;
        if (g_job != J_IDLE && g_job_late && g_job_seq == want) {
            pthread_mutex_unlock(&g_mu);
            send_resp(g_alt, quick_resp(op, -115, seq, "pending: request %u still running", want)); return;
        }
        if (g_late && g_late_ok && g_late_seq == want && g_late_sess == g_nsess) {
            g_late_ok = 0;                    /* single fetch */
            unsigned n = g_late_len;
            pthread_mutex_unlock(&g_mu);
            send_resp(g_late, n); return;
        }
        pthread_mutex_unlock(&g_mu);
        send_resp(g_alt, quick_resp(op, -2, seq, "no stored result for request %u", want)); return;
    }
    if (g_job != J_IDLE) {                    /* an earlier request is still running (answered -115) */
        g_nbusy++;
        uint32_t busy = g_job_seq;
        pthread_mutex_unlock(&g_mu);
        send_resp(g_alt, quick_resp(op, -16, seq, "busy: request %u still running; retry, or fetch it with RESULT", busy)); return;
    }
    memcpy(g_req, g_in, rxlen);
    g_late_ok = 0;                            /* a new request: an unfetched late result is dropped, so
                                                 g_late is never rewritten while a RESULT sends it */
    g_job_len = rxlen; g_job_seq = seq; g_job_sess = g_nsess; g_job_late = 0; g_job = J_QUEUED;
    pthread_cond_signal(&g_cv_job);
    struct timespec dl; clock_gettime(CLOCK_MONOTONIC, &dl);
    dl.tv_sec += BUDGET_MS / 1000; dl.tv_nsec += (long)(BUDGET_MS % 1000) * 1000000L;
    if (dl.tv_nsec >= 1000000000L) { dl.tv_sec++; dl.tv_nsec -= 1000000000L; }
    while (g_job != J_DONE)
        if (pthread_cond_timedwait(&g_cv_done, &g_mu, &dl) == ETIMEDOUT) break;
    if (g_job == J_DONE) {
        unsigned n = g_resp_len;
        g_job = J_IDLE;
        pthread_mutex_unlock(&g_mu);
        send_resp(g_out, n); return;
    }
    g_job_late = 1; g_nlate++;                /* the worker keeps going; its result goes to g_late */
    pthread_mutex_unlock(&g_mu);
    ulog("request seq=%u op=%u not done in %u ms: answered -115 (pending, fetch with RESULT)", seq, op, BUDGET_MS);
    send_resp(g_alt, quick_resp(op, -115, seq, "pending: not done in %u ms; fetch the result with RESULT %u", BUDGET_MS, seq));
}

static void on_msg(void *msg, void *user, void *q)
{
    uint32_t *m = (uint32_t *)msg;
    (void)user; (void)q;
    switch (m[0]) {
    case M_START_EVT:
        g_nstart++;
        ulog("START_EVT handle=%08x -> arm receive", m[3]);
        if (m[3]) g_handle = m[3];
        if (arm_receive() != 0) {             /* rare (1 of 133 soak plugs): the PTP transport does not
                                                 know our number (stock attach / transport
                                                 registration race, usb/0003 s5) */
            g_nnotaken++;
            ulog("START_EVT: the transport refused the receive: the host gets 0x2006 for 0x%x on this plug; re-plug the cable", A5KX_CMD);
        }
        break;
    case M_XFER_CMP:
        if (m[4] == 0) {                      /* host -> camera data arrived */
            ulog("XFER_CMP rx status=%d actual=%u", (int)m[9], m[10]);
            if ((int)m[9] != 0) { arm_receive(); break; }
            on_request(m[10]);
        } else {                              /* response sent (or timed out / cancelled): re-arm */
            ulog("XFER_CMP tx status=%d actual=%u", (int)m[9], m[10]);
            arm_receive();
        }
        break;
    case M_FINALIZE:                          /* not sent to non-IMDB plug-ins; kept for safety */
        g_nfinal++;
        ulog("FINALIZE received");
        g_attached = 0; g_handle = 0; g_auth_reset = 1;
        break;
    case M_PLUGIN_INIT:
        ulog("PLUGIN_INIT (unexpected for a non-IMDB plug-in)");
        m[1] = 0;
        break;
    default:
        ulog("msg %08x ignored", m[0]);
    }
}

/* ATTACH runs in the watcher thread (like the stock IMDB plug-ins' own threads), before the
   transport is activated: no transfer is in flight then. ExtCmdSvc::AttachCmd holds its list lock
   (+20) while it sends the attach to the transport, which takes the transport's semaphore; the
   transport thread takes them in the opposite order when it reports a completion, so an ATTACH
   while transfers run could deadlock in Sony's own code. Hence the attach window (watcher). */
static int attach(int quiet)
{
    uint32_t w[21]; memset(w, 0, sizeof w);
    w[0] = M_ATTACH; w[2] = g_q; w[4] = A5KX_CMD; w[5] = IN_SIZE; w[6] = OUT_SIZE; w[20] = COOKIE;
    int rc = svc_send(w);
    if (rc == -1020) {                         /* 0xfffffc04: ExtCmdSvc queue has no receiver = no USB session */
        if (!quiet) ulog("ATTACH: ext-cmd service not running (osal %d); polling", rc);
        return 1;
    }
    ulog("ATTACH cmd=0x%x: osal rc=%d status=%d handle=%08x", A5KX_CMD, rc, (int)w[1], w[3]);
    if (rc || w[1]) return -1;
    g_handle = w[3]; g_attached = 1; g_nattach++;
    /* ExtCmdSvc_PlugIn +96: first transport the attach reached (0 = none registered yet: the host
       would get 0x2006 for our number in this whole session) */
    if (map_end(g_handle) && ((const uint32_t *)(uintptr_t)g_handle)[24] == 0)
        ulog("ATTACH reached no transport (attached before the PTP transport registered): unusable until the next plug");
    /* No receive is armed here: before activation it is refused (state 4), and START_EVT arms it
       from the transport thread. An attach after activation stays inactive (state 4) until the
       next plug. */
    return 0;
}

static void online(int on)
{
    if (on) { int fd = open(ONLINE, O_WRONLY | O_CREAT | O_TRUNC, 0644); if (fd >= 0) close(fd); }
    else unlink(ONLINE);
}

static int ptp_transport_alive(void)
{
    uint32_t st[4] = { 0, 0, 0, 0 };
    return p_stat(PTPEXT_Q, st) == 0 && st[3] == 1;
}

/* The ext-cmd service (libInfraExtCmdSvc) is created per USB session: its sync queue has no
   receiver while the cable is out. Poll every 50 ms so that we attach in the window between
   the transport's registration and its activation. The same edge ends the authentication and
   drops what belongs to the session (a stored late result; a running job's result). The watcher
   is also the watchdog of the worker. */
static void *watcher(void *arg)
{
    (void)arg;
    int quiet = 0, fails = 0, was = 0, skipped = 0;
    uint64_t up_at = 0;
    ulog("watcher tid %d", gettid_());
    for (;;) {
        if (exists(STOP_FLAG)) { ulog("stop flag: watcher idle"); online(0); g_auth_reset = 1; return 0; }
        if (exists(RUN "/usbx.dump")) { unlink(RUN "/usbx.dump"); diag_dump("requested"); }
        int alive = svc_alive();
        if (alive && !was) { g_nsess++; online(1); up_at = now_ms(); skipped = 0; ulog("USB session %u: ext-cmd service up", g_nsess); }
        if (!alive && was) {
            online(0); g_auth_reset = 1;
            pthread_mutex_lock(&g_mu);
            g_late_ok = 0;                    /* a stored result does not outlive its session (a job
                                                 still running stores its result under its own
                                                 session number, which RESULT then refuses) */
            pthread_mutex_unlock(&g_mu);
        }
        was = alive;
        /* watchdog */
        {
            pthread_mutex_lock(&g_mu);
            int run = g_job == J_RUNNING; uint64_t t0 = g_job_t0; uint32_t sq = g_job_seq;
            pthread_mutex_unlock(&g_mu);
            if (run && !g_disabled && now_ms() - t0 > WATCHDOG_MS) {
                g_disabled = 1; g_nwd++;
                ulog("WATCHDOG: request seq=%u has run %u s: channel disabled (every request answered -5, no new attach) until it returns", sq, (unsigned)((now_ms() - t0) / 1000));
                diag_dump("watchdog");
            }
        }
        static unsigned tick;
        if (!alive && (++tick % 10) == 0 && exists(ARMED_FLAG)) {  /* a LAUNCH waits: every 0.5 s */
            static int last = -100;
            int fm = stock_funcmode(), ok = fm >= 0 && shooting_mode_ok(fm);
            if (fm != last) { ulog("stock screen funcMode %d (%s)", fm, ok ? "shooting" : "not shooting"); last = fm; }
            if (ok) { int fd = open(SHOOTING, O_WRONLY | O_CREAT | O_TRUNC, 0644); if (fd >= 0) close(fd); }
            else unlink(SHOOTING);
        } else if ((alive || !exists(ARMED_FLAG)) && exists(SHOOTING)) unlink(SHOOTING);
        if (!g_attached && alive && !g_disabled && !skipped) {
            if (now_ms() - up_at > ATTACH_WINDOW_MS) {
                skipped = 1;
                ulog("USB session %u: no attach (the session is up for more than %u ms, the transport may be active already); re-plug the cable", g_nsess, ATTACH_WINDOW_MS);
            } else if (ptp_transport_alive()) {
                int r = attach(quiet);
                if (r == 1) quiet = 1;
                else if (r < 0) { if (++fails > 20) msleep(2000); }
                else { quiet = 0; fails = 0; }
            }
        } else if (g_attached && !alive) {
            ulog("ext-cmd service gone (USB session over)");
            g_attached = 0; g_handle = 0; quiet = 0; fails = 0;
        }
        msleep(alive && g_attached ? 200 : 50);
    }
}

/* the worker: runs the handlers. It never calls into ExtCmdSvc or the transport. */
static void *worker(void *arg)
{
    (void)arg;
    ulog("worker tid %d", gettid_());
    for (;;) {
        pthread_mutex_lock(&g_mu);
        while (g_job != J_QUEUED) pthread_cond_wait(&g_cv_job, &g_mu);
        g_job = J_RUNNING; g_job_t0 = now_ms();
        unsigned len = g_job_len;
        pthread_mutex_unlock(&g_mu);
        unsigned n = handle_request(len);
        pthread_mutex_lock(&g_mu);
        uint64_t took = now_ms() - g_job_t0;
        if (!g_job_late) {
            g_resp_len = n; g_job = J_DONE;
            pthread_cond_signal(&g_cv_done);
        } else {                              /* the callback gave up waiting: keep it for RESULT */
            if (!g_late) g_late = malloc(OUT_SIZE);
            if (g_late && g_job_sess == g_nsess) {
                memcpy(g_late, g_out, n); g_late_len = n; g_late_seq = g_job_seq; g_late_sess = g_job_sess; g_late_ok = 1;
            }
            g_job = J_IDLE;
        }
        int late = g_job_late;
        pthread_mutex_unlock(&g_mu);
        if (late) ulog("request seq=%u finished after %u ms (late): %s", g_job_seq, (unsigned)took,
                       g_late_ok ? "stored for RESULT" : "dropped (session over)");
        if (g_disabled) { g_disabled = 0; ulog("WATCHDOG: the request returned after %u ms: channel enabled again", (unsigned)took); }
    }
    return 0;
}

/* The camera process: stock im.elf, or engine_host of the im.elf-free CFW. */
static int is_camera(void)
{
    char c[32] = ""; int fd = open("/proc/self/comm", O_RDONLY);
    if (fd < 0) return 0;
    int r = read(fd, c, sizeof c - 1); close(fd);
    while (r > 0 && (c[r - 1] == '\n' || c[r - 1] == ' ')) r--;
    c[r > 0 ? r : 0] = 0;
    g_engine_host = !strcmp(c, "engine_host");
    return g_engine_host || !strcmp(c, "im.elf");
}

/* SHA-256 self-test (FIPS 180-2 "abc") and HMAC-SHA256 RFC 4231 case 2; failure = no auth at all */
static int crypto_selftest(void)
{
    static const unsigned char abc[32] = { 0xba,0x78,0x16,0xbf,0x8f,0x01,0xcf,0xea,0x41,0x41,0x40,0xde,0x5d,0xae,0x22,0x23,
        0xb0,0x03,0x61,0xa3,0x96,0x17,0x7a,0x9c,0xb4,0x10,0xff,0x61,0xf2,0x00,0x15,0xad };
    static const unsigned char rfc2[32] = { 0x5b,0xdc,0xc1,0x46,0xbf,0x60,0x75,0x4e,0x6a,0x04,0x24,0x26,0x08,0x95,0x75,0xc7,
        0x5a,0x00,0x3f,0x08,0x9d,0x27,0x39,0x83,0x9d,0xec,0x58,0xb9,0x64,0xec,0x38,0x43 };
    unsigned char o[32]; sha256_t s;
    sha_init(&s); sha_upd(&s, "abc", 3); sha_fin(&s, o);
    if (memcmp(o, abc, 32)) return 0;
    hmac_sha256((const unsigned char *)"Jefe", 4, "what do ya want ", 16, "for nothing?", 12, o);
    return !memcmp(o, rfc2, 32);
}

/* Everything the channel needs is set up here, on a thread of ours, never in the constructor
 * (docs/RE/usb/0004): the constructor runs inside a5kinject's dlopen on im.elf's main thread with
 * glibc's loader lock held, so a wait there for another im.elf thread (a card file is a FUSE request
 * to FuFsys; an OSAL call can be a sync message) can wait for a thread that waits for that lock.
 * Here, dlsym() and the card stat() simply wait until the dlopen has finished. */
static void *boot(void *arg)
{
    p_dynamic_id  = dlsym(RTLD_DEFAULT, "osal_dynamic_id");
    p_reg_sync_cb = dlsym(RTLD_DEFAULT, "osal_reg_sync_msg_queue_cb");
    p_valloc      = dlsym(RTLD_DEFAULT, "osal_valloc_msg_wait");
    p_snd_sync    = dlsym(RTLD_DEFAULT, "osal_snd_sync_msg");
    p_free        = dlsym(RTLD_DEFAULT, "osal_free_msg");
    p_stat        = dlsym(RTLD_DEFAULT, "osal_stat_msgq");
    if (!p_dynamic_id || !p_reg_sync_cb || !p_valloc || !p_snd_sync || !p_free || !p_stat) { ulog("OSAL symbols missing"); return 0; }
    p_stat_sem    = dlsym(RTLD_DEFAULT, "osal_stat_sem");          /* diagnostics only, may be absent */
    if (!crypto_selftest()) { ulog("SHA-256/HMAC self-test FAILED: not starting (no channel)"); return 0; }
    g_in = malloc(IN_SIZE); g_req = malloc(IN_SIZE); g_out = malloc(OUT_SIZE); g_alt = malloc(256);
    if (!g_in || !g_req || !g_out || !g_alt) { ulog("no memory"); return 0; }
    {
        pthread_condattr_t ca; pthread_condattr_init(&ca);
        pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
        pthread_cond_init(&g_cv_done, &ca);
    }
    int rc = p_dynamic_id(0x29, OUR_DOMAIN, &g_q);          /* same op ExtCmdSvc uses for a local queue */
    if (rc) { ulog("osal_dynamic_id rc=%d", rc); return 0; }
    rc = p_reg_sync_cb(g_q, &g_rec, on_msg, 0);
    ulog("a5kusbx proto %d loaded in %s pid %d: queue %08x reg rc=%d, cmd 0x%x, key %s, exec %s",
         A5KX_PROTO, g_engine_host ? "engine_host" : "im.elf", (int)getpid(), g_q, rc, A5KX_CMD, exists(KEY_PATH) ? "file present" : "ABSENT (authenticated ops refused)",
         exists(EXEC_FLAG) ? "ON" : "off");
    if (rc) return 0;
    pthread_t t; pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    pthread_create(&t, &a, worker, 0);
    pthread_create(&t, &a, watcher, 0);
    return 0;
}

/* The constructor only starts boot(): no OSAL, no dlsym, no allocation of ours on the hijacked thread. */
__attribute__((constructor)) static void a5kusbx_init(void)
{
    if (!is_camera()) return;
    pthread_t t; pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&t, &a, boot, 0)) ulog("pthread_create failed: not starting (no channel)");
    pthread_attr_destroy(&a);
}
