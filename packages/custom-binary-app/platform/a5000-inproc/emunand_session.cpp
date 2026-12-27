// emuNAND card-session state for the UI. See emunand_session.h and docs/RE/settings/0006 s9.
#include "emunand_session.h"
#include "resync.h"
#include "engine.h"
#include "msc_gate.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/klog.h>
#include "uicore/log.h"
#include <sys/mman.h>
#include <poll.h>
#include <sys/wait.h>

namespace a5kinproc {

namespace {

pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
pthread_mutex_t g_usbSettingMu = PTHREAD_MUTEX_INITIALIZER;
unsigned long long g_usbSettingRevision = 1;

class UsbSettingLock {
public:
    UsbSettingLock() { pthread_mutex_lock(&g_usbSettingMu); }
    ~UsbSettingLock() { pthread_mutex_unlock(&g_usbSettingMu); }
};
SessionInfo g_cache = { SS_NONE, false, false, 0, "" };
int (*g_readOffRefused)(void) = 0;
unsigned long g_lastMs = 0;
bool g_have = false;
int  g_sticky = SS_NONE;          // DETACHED / LATCHED seen once: terminal for the session
char g_stickyWhy[64] = "";
const char guardNode[] = "/proc/a5k_emunand";

int readGuardLine(char *line, int size) {
    FILE *f = fopen(guardNode, "r");
    if (!f) return -errno;
    bool read = fgets(line, size, f) != 0;
    fclose(f);
    return read ? 0 : -EIO;
}

int watcherPid() {
    FILE *f = fopen("/android/a5k/watch.pid", "r");
    if (!f) return -1;
    char line[32];
    bool read = fgets(line, sizeof line, f) && fgetc(f) == EOF && !ferror(f);
    fclose(f);
    if (!read || line[0] < '0' || line[0] > '9') return -1;
    char *end;
    errno = 0;
    long pid = strtol(line, &end, 10);
    if (errno || pid <= 1 || pid > INT_MAX || (*end && strcmp(end, "\n"))) return -1;
    return (int)pid;
}

unsigned long nowMs() {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (unsigned long)t.tv_sec * 1000UL + (unsigned long)(t.tv_nsec / 1000000L);
}

int stateFromWord(const char *w) {
    if (!strncmp(w, "UP", 2))       return SS_UP;
    if (!strncmp(w, "AWAY", 4))     return SS_AWAY;
    if (!strncmp(w, "DETACHED", 8)) return SS_DETACHED;
    if (!strncmp(w, "LATCHED", 7))  return SS_LATCHED;
    return -1;
}

// 1. the proposed /proc node. Returns the state or -1 when the node is absent / unparsable.
int readProcNode(char *why, int whyLen) {
    char line[512] = "";               // the node's line is ~250 bytes + the reason
    if (readGuardLine(line, sizeof line) != 0) return -1;
    const char *s = strstr(line, "state=");
    if (!s) return -1;
    int st = stateFromWord(s + 6);
    const char *w = strstr(line, "why=");
    if (w && why) {
        snprintf(why, whyLen, "%s", w + 4);
        char *nl = strchr(why, '\n'); if (nl) *nl = 0;
    }
    return st;
}

// Is the guard module loaded? (/proc/modules, name as built: a5k_emunand; a5k_nandguard accepted too)
bool guardLoaded() {
    FILE *f = fopen("/proc/modules", "r");
    if (!f) return false;
    char line[200]; bool hit = false;
    while (!hit && fgets(line, sizeof line, f))
        hit = !strncmp(line, "a5k_emunand ", 12) || !strncmp(line, "a5k_nandguard ", 14);
    fclose(f);
    return hit;
}

const char *lastOf(const char *buf, int n, const char *pat) {
    const char *last = 0, *p = buf, *end = buf + n;
    size_t pl = strlen(pat);
    while (p < end) {
        const char *q = (const char *)memmem(p, end - p, pat, pl);
        if (!q) break;
        last = q; p = q + pl;
    }
    return last;
}

// 2. the kernel log. Returns the state from the guard's last state line, or -1 when there is none.
int readKernelLog(char *why, int whyLen) {
    int sz = klogctl(10 /* SYSLOG_ACTION_SIZE_BUFFER */, 0, 0);
    if (sz <= 0 || sz > (1 << 21)) sz = 1 << 17;
    char *b = (char *)malloc(sz);
    if (!b) return -1;
    int n = klogctl(3 /* SYSLOG_ACTION_READ_ALL: non-destructive */, b, sz);
    int st = -1;
    if (n > 0) {
        const char *det = lastOf(b, n, "a5k_nandguard: *** CARD DETACHED");
        const char *lat = lastOf(b, n, "a5k_nandguard: *** LATCHED");
        const char *away = lastOf(b, n, "a5k_nandguard: CARD AWAY #");
        const char *back = lastOf(b, n, "a5k_nandguard: CARD BACK #");
        if (lat) {
            st = SS_LATCHED;
            const char *r = lat + strlen("a5k_nandguard: *** LATCHED: ");
            if (why) { int k = 0; while (r + k < b + n && r[k] != '*' && r[k] != '\n' && k < whyLen - 1) k++; snprintf(why, whyLen, "%.*s", k, r); }
        } else if (det) {
            st = SS_DETACHED;
            const char *r = det + strlen("a5k_nandguard: *** CARD DETACHED (");
            if (why) { int k = 0; while (r + k < b + n && r[k] != ')' && r[k] != '\n' && k < whyLen - 1) k++; snprintf(why, whyLen, "%.*s", k, r); }
        } else if (away || back) {
            st = (away > back) ? SS_AWAY : SS_UP;
        }
    }
    free(b);
    return st;
}

}  // namespace

bool requestFormatDetach() {
    if (watcherPid() < 0 || resyncPending()) return false;
    int fd = open(guardNode, O_WRONLY);
    if (fd < 0) return false;
    const char request[] = "format-detach";
    const bool accepted = write(fd, request, sizeof request - 1) == sizeof request - 1;
    close(fd);
    return accepted;
}

bool stockFormatReady() {
    char line[512];
    const int rc = readGuardLine(line, sizeof line);
    if (rc == -ENOENT) return !guardLoaded() && access(RESYNC_RELOAD_MARKER, F_OK) != 0;
    if (rc != 0 || strncmp(line, "state=DETACHED ", 15) || !strchr(line, '\n')) return false;
    const char *reason = strstr(line, " why=");
    const char ready[] = " format=ready";
    if (!reason || reason - line < (int)(sizeof ready - 1) ||
        memcmp(reason - (sizeof ready - 1), ready, sizeof ready - 1)) return false;
    const int pid = watcherPid();
    return pid > 1 && kill(pid, 0) < 0 && errno == ESRCH;
}

int writeUsbConnectionSetting(Engine *eng, int value, bool &blocked) {
    UsbSettingLock lock;
    blocked = false;
    if (value != 2 && value != 3) {  // MTP and PC Remote are the guarded modes.
        char line[512];
        blocked = readGuardLine(line, sizeof line) != -ENOENT || guardLoaded();
        if (blocked) return 0;
    }
    // Count the attempt before entering stock code. A refused call can still
    // have posted a change, so it must invalidate older evidence as well.
    if (g_usbSettingRevision != ULLONG_MAX) ++g_usbSettingRevision;
    return eng->cvpdmGroupWrite(138, value);
}

namespace {

// Firmware 1.10 port filter. Its aligned commit instruction and branch
// are replaced together with one Thumb-2 branch. The copied stub performs
// the native store, and only observes accepted port-0 VBUS edges.
const unsigned long usbPortCommit = 0x9d2704;
const unsigned long usbPortResume = 0x9d2716;
const unsigned portCommitCode = 0xe006606b;
unsigned long usbPortTarget;
volatile unsigned *usbPortEpoch;
bool usbPortWatching;

typedef mscgate::StartGadget StartGadget;
StartGadget nativeStartGadget;
StartGadget volatile *startGadgetSlot;
StartGadget savedStartGadget;    // native, lazy, or the resident gate of a5kresync.so
bool tookResidentGate;
bool watchingFirstMscOwner;
bool selectedStorageMode;

typedef int (*SetMediaStatus)(void *, int, int);
SetMediaStatus nativeSetMediaStatus;
SetMediaStatus volatile *setMediaStatusSlot;
SetMediaStatus savedMediaStatus;

bool admitMscStart(int mask);
bool admitMscMedia();

int denyMscStart(void *wrapper, int mask, int option) {
    if ((mask & 1) && !admitMscStart(mask)) {
        uicore::logf("usb-msc-gate: refused native start mask=%d", mask);
        return -EPERM;  // UsbControl sends the normal failed StartGadget completion.
    }
    return nativeStartGadget(wrapper, mask, option);
}

int denyMscMedia(void *server, int lun, int status) {
    if (status == 1 && !admitMscMedia()) {
        uicore::logf("usb-msc-gate: refused native media activation lun=%d", lun);
        // The wait routine's native failure result. No pending wait was posted.
        return 0xffff;
    }
    return nativeSetMediaStatus(server, lun, status);
}

extern "C" const unsigned char a5k_usb_port_stub[], a5k_usb_port_literals[], a5k_usb_port_stub_end[];
asm(
    ".pushsection .rodata.a5k_usb_port, \"a\"\n"
    ".thumb\n"
    ".balign 4\n"
    ".global a5k_usb_port_stub, a5k_usb_port_literals, a5k_usb_port_stub_end\n"
    ".hidden a5k_usb_port_stub, a5k_usb_port_literals, a5k_usb_port_stub_end\n"
    "a5k_usb_port_stub:\n"
    "str r3, [r5, #4]\n"
    "push.w {r0, r1, r12}\n"
    "mrs r12, APSR\n"
    "cmp r8, #0\n"
    "bne 1f\n"
    "movw r0, #0x400a\n"
    "movt r0, #0xa\n"
    "cmp r9, r0\n"
    "beq 2f\n"
    "adds r0, #1\n"
    "cmp r9, r0\n"
    "bne 1f\n"
    "2: ldr r0, 3f\n"
    "ldr r1, [r0]\n"
    "bic r1, r1, #1\n"
    "adds r1, #2\n"
    "orr r1, r1, r3\n"
    "dmb ish\n"
    "str r1, [r0]\n"
    "1: msr APSR_nzcvq, r12\n"
    "pop.w {r0, r1, r12}\n"
    "ldr.w pc, 4f\n"
    ".balign 4\n"
    "a5k_usb_port_literals:\n"
    "3: .word 0\n"
    "4: .word 0\n"
    "a5k_usb_port_stub_end:\n"
    ".popsection\n"
);

bool usbPortBranch(long offset, unsigned *code) {
    if ((offset & 1) || offset < -0x1000000L || offset >= 0x1000000L) return false;
    const unsigned v = (unsigned)offset;
    const unsigned sign = (v >> 24) & 1, i1 = (v >> 23) & 1, i2 = (v >> 22) & 1;
    const unsigned first = 0xf000 | (sign << 10) | ((v >> 12) & 0x3ff);
    const unsigned second = 0x9000 | ((1 ^ i1 ^ sign) << 13) | ((1 ^ i2 ^ sign) << 11) |
                            ((v >> 1) & 0x7ff);
    *code = first | (second << 16);
    return true;
}

// Two pages for the stub. libObj.so leaves eight unused ones between its code and its data
// (program headers: +0xe0e000 to +0xe16000), always within branch range. The loader keeps them
// mapped without access. A copy of this UI that ran earlier may have taken some of them.
unsigned long usbPortStubPlace(unsigned long lib) {
    FILE *maps = fopen("/proc/self/maps", "r");
    if (!maps) return 0;
    char line[256], perms[5];
    unsigned long from, to, place = 0;
    while (!place && fgets(line, sizeof line, maps))
        if (sscanf(line, "%lx-%lx %4s", &from, &to, perms) == 3 && !strcmp(perms, "---p") &&
            from >= lib + 0xe0e000 && to <= lib + 0xe16000 && to - from >= 0x2000)
            place = from;
    fclose(maps);
    return place;
}

void putUsbPortCode(unsigned long target, unsigned code) {
    *(volatile unsigned *)target = code;
    __builtin___clear_cache((char *)target, (char *)target + sizeof code);
}

struct UsbGuard {
    char state[12], sub[8], nonce[17], usb[8], format[8], seq[9];
    unsigned away, back, dirty, odirty, hold, writes;
};

// Accessed by the diagnostic thread, or its stopping caller after join.
struct UsbAttachmentClaim {
    char cancel[48];
    unsigned epoch;
    unsigned long long revision;
};
UsbAttachmentClaim usbClaim = {};

struct MscAttachment {
    char nonce[17], sequence[9];
    unsigned long long revision;
    unsigned epoch, mask, restoreMode;
    bool armed, started;
};
MscAttachment mscAttachment = {};

bool usbGuard(UsbGuard *value) {
    char line[512];
    if (readGuardLine(line, sizeof line) || !strchr(line, '\n')) return false;
    const char *reason = strstr(line, " why=");
    if (!reason) return false;
    int end = 0;
    const int count = sscanf(line, "state=%11s sub=%7s away=%u back=%u dirty=%u odirty=%u "
                             "wr=%u rd=%*u hdrchk=%*u vtok=%*u vok=%*u hold=%u "
                             "watch=%*d opn=%*d base=%*d prb=%*d awayms=%*u "
                             "nonce=%16[0-9a-f] usb=%7s usb_seq=%8[0-9a-f] format=%7s%n",
                             value->state, value->sub, &value->away, &value->back, &value->dirty,
                             &value->odirty, &value->writes, &value->hold, value->nonce, value->usb, value->seq,
                             value->format, &end);
    return count == 12 && line + end == reason && strlen(value->nonce) == 16 &&
           strlen(value->seq) == 8;
}

bool guardCommand(const char *command) {
    int fd = open(guardNode, O_WRONLY);
    if (fd < 0) return false;
    const size_t size = strlen(command);
    const bool written = write(fd, command, size) == (ssize_t)size;
    close(fd);
    return written;
}

bool mscGuardMatches(const char *status) {
    UsbGuard guard;
    return usbGuard(&guard) && !strcmp(guard.state, "DETACHED") &&
           !strcmp(guard.nonce, mscAttachment.nonce) &&
           !strcmp(guard.seq, mscAttachment.sequence) &&
           !strcmp(guard.format, "idle") && !strcmp(guard.usb, status);
}

bool admitMscStart(int mask) {
    {
        UsbSettingLock lock;
        if (!mscAttachment.armed || mscAttachment.started || mask != (int)mscAttachment.mask ||
            g_usbSettingRevision != mscAttachment.revision ||
            !usbPortWatching || *usbPortEpoch != mscAttachment.epoch) return false;
    }
    // The native MSC member is loaded before gadget start. Its gate must
    // be installed before this caller can publish the storage gadget.
    if (!debugInstallMscMediaGate()) return false;
    UsbSettingLock lock;
    if (!mscAttachment.armed || mscAttachment.started ||
        g_usbSettingRevision != mscAttachment.revision ||
        !usbPortWatching || *usbPortEpoch != mscAttachment.epoch || !mscGuardMatches("ready"))
        return false;
    char command[48];
    snprintf(command, sizeof command, "usb-accept %s %s", mscAttachment.nonce, mscAttachment.sequence);
    if (!guardCommand(command) || *usbPortEpoch != mscAttachment.epoch) return false;
    mscAttachment.started = true;
    uicore::logf("usb-msc-gate: accepted native start mask=%d epoch=%u", mask, mscAttachment.epoch);
    return true;
}

bool admitMscMedia() {
    UsbSettingLock lock;
    return mscAttachment.armed && mscAttachment.started && usbPortWatching &&
           g_usbSettingRevision == mscAttachment.revision &&
           *usbPortEpoch == mscAttachment.epoch && mscGuardMatches("claimed");
}

bool extents(char (&out)[4][11]) {
    FILE *file = fopen("/android/a5k/extents", "r");
    if (!file) return false;
    char line[64];
    bool ok = fgets(line, sizeof line, file) && fgetc(file) == EOF && !ferror(file);
    fclose(file);
    int end = 0;
    return ok && sscanf(line, "%10[0-9] %10[0-9] %10[0-9] %10[0-9]%n",
                        out[0], out[1], out[2], out[3], &end) == 4 &&
           !strcmp(line + end, "\n");
}

bool watcherStart(int pid, unsigned long long *start) {
    char path[64], buf[1024];
    const char expected[] = "/android/a5k/a5kstore";
    snprintf(path, sizeof path, "/proc/%d/exe", pid);
    if (readlink(path, buf, sizeof buf) != (ssize_t)(sizeof expected - 1) ||
        memcmp(buf, expected, sizeof expected - 1)) return false;
    snprintf(path, sizeof path, "/proc/%d/stat", pid);
    FILE *file = fopen(path, "r");
    if (!file) return false;
    bool ok = fgets(buf, sizeof buf, file) && strchr(buf, '\n');
    fclose(file);
    char *end = ok ? strrchr(buf, ')') : 0;
    if (!end) return false;
    char *p = end + 1;
    // The name in parentheses is field 2, even when it contains spaces.
    for (int field = 3; field < 22; ++field) {
        while (*p == ' ') ++p;
        p = strchr(p, ' ');
        if (!p) return false;
    }
    while (*p == ' ') ++p;
    if (*p < '0' || *p > '9') return false;
    errno = 0;
    *start = strtoull(p, &end, 10);
    return !errno && *end == ' ';
}

bool sameOwner(const UsbGuard &a, const UsbGuard &b) {
    return !strcmp(a.nonce, b.nonce) && a.away == b.away && a.back == b.back;
}

bool stillUp(const UsbGuard &old, const UsbGuard &current) {
    return sameOwner(old, current) && !strcmp(current.state, "UP") &&
           !strcmp(current.sub, "-") && !current.hold && !strcmp(current.format, "idle") &&
           !strcmp(old.usb, current.usb) && !strcmp(old.seq, current.seq);
}

bool readUsbMode(Engine *eng, unsigned mode) {
    if (!eng || !eng->ok()) return false;
    typedef int (*Read)(int, void *);
    const Read read = (Read)((eng->libObj() + 0x345A5A) | 1);
    unsigned char value[64] = {};
    return read(0x0107001F, value) == 0 && value[0] == mode;
}

bool syncMenuBackup() {
    // Firmware 1.10 libbackup.so, backed by the synchronous Backup service.
    static const unsigned char entry[] = {0x80, 0xb5, 0x84, 0xb0, 0x02, 0xaf, 0x07, 0xf1};
    unsigned long end = 0;
    unsigned long base = find_base("libbackup.so", &end);
    if (!base || end < base || end - base < 0x1498 + sizeof entry ||
        memcmp((const void *)(base + 0x1498), entry, sizeof entry)) return false;
    typedef int (*Sync)(int);
    return ((Sync)((base + 0x1498) | 1))(0x107) == 0;
}

bool readSavedUsb(const UsbGuard &guard, char (&range)[4][11], unsigned mode) {
    int fds[2];
    if (pipe(fds)) return false;
    pid_t child = fork();
    if (child == 0) {
        close(fds[0]);
        if (fds[1] != STDOUT_FILENO) {
            if (dup2(fds[1], STDOUT_FILENO) < 0) _exit(127);
            close(fds[1]);
        }
        // The stock SIGCHLD handler can reap this child before waitpid.
        // Report the reader's status over the same pipe as its proof.
        static const char script[] =
            "/android/a5k/a5kstore usb-backup /dev/mmca \"$1\" \"$2\" \"$3\" \"$4\" \"$5\"; echo reader_rc=$?";
        char *const args[] = { (char *)"ash", (char *)"-c", (char *)script, (char *)"usb-prepare",
                               (char *)guard.nonce, range[0], range[1], range[2], range[3], 0 };
        execv("/bin/ash", args);
        _exit(127);
    }
    close(fds[1]);
    char line[64];
    size_t count = 0;
    const unsigned long start = nowMs();
    bool done = false;
    // Several hundred card reads: 6 s in the emulator.
    while (child > 0 && nowMs() - start < 20000 && count < sizeof line - 1) {
        uicore::beat();
        struct pollfd watch = { fds[0], POLLIN, 0 };
        const int event = poll(&watch, 1, 50);
        if (event > 0) {
            const ssize_t n = read(fds[0], line + count, sizeof line - 1 - count);
            if (n < 0) break;
            count += n;
            if (!n) { done = true; break; }
        } else if (event < 0 && errno != EINTR) break;
    }
    close(fds[0]);
    if (child > 0) waitpid(child, 0, WNOHANG);
    char expected[64];
    snprintf(expected, sizeof expected, "usb_mode=%02u nonce=%s\nreader_rc=0\n", mode, guard.nonce);
    const size_t expectedLength = strlen(expected);
    return done && count == expectedLength && !memcmp(line, expected, expectedLength);
}

}  // namespace

bool debugWatchUsbPort(Engine *eng) {
    UsbSettingLock lock;
    if (usbPortWatching) return true;
    if (!eng || !eng->ok() || usbPortEpoch) return false;
    unsigned long end = 0;
    const unsigned long lib = find_base("libObj.so", &end);
    if (!lib || lib != eng->libObj() || end < lib || end - lib <= usbPortResume) {
        uicore::logf("usb-watch: libObj mapping check failed");
        return false;
    }
    const unsigned long target = lib + usbPortCommit;
    if (*(const unsigned *)target != portCommitCode) {
        uicore::logf("usb-watch: unexpected port filter instructions");
        return false;
    }
    const unsigned long page = target & ~0xfffUL;
    unsigned code = 0;
    void *stub = MAP_FAILED;
    const unsigned long at = usbPortStubPlace(lib);
    if (at && usbPortBranch((long)at - (long)(target + 4), &code))
        stub = mmap((void *)at, 0x2000, PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (stub == MAP_FAILED) {
        uicore::logf("usb-watch: no room for the trampoline");
        return false;
    }
    const size_t stubSize = a5k_usb_port_stub_end - a5k_usb_port_stub;
    memcpy(stub, a5k_usb_port_stub, stubSize);
    unsigned char *bytes = (unsigned char *)stub;
    unsigned *literals = (unsigned *)(bytes + (a5k_usb_port_literals - a5k_usb_port_stub));
    literals[0] = (unsigned)(bytes + 0x1000);
    literals[1] = (unsigned)(lib + usbPortResume) | 1;
    __builtin___clear_cache((char *)stub, (char *)stub + stubSize);
    if (mprotect(stub, 0x1000, PROT_READ | PROT_EXEC) ||
        mprotect((void *)page, 0x1000, PROT_READ | PROT_WRITE | PROT_EXEC)) {
        uicore::logf("usb-watch: trampoline protection failed (%d)", errno);
        munmap(stub, 0x2000);
        return false;
    }
    usbPortTarget = target;
    usbPortEpoch = (volatile unsigned *)(bytes + 0x1000);
    putUsbPortCode(target, code);
    usbPortWatching = true;
    mprotect((void *)page, 0x1000, PROT_READ | PROT_EXEC);
    return true;
}

unsigned debugUsbPortEpoch() {
    UsbSettingLock lock;
    return usbPortWatching ? *usbPortEpoch : 0;
}

void debugStopWatchingUsbPort() {
    UsbSettingLock lock;
    if (!usbPortWatching) return;
    const unsigned long page = usbPortTarget & ~0xfffUL;
    if (mprotect((void *)page, 0x1000, PROT_READ | PROT_WRITE | PROT_EXEC)) return;
    putUsbPortCode(usbPortTarget, portCommitCode);
    mprotect((void *)page, 0x1000, PROT_READ | PROT_EXEC);
    usbPortWatching = false;
    // Native work could still be running inside the stub. It only references
    // this mapping and libObj, so keep the mapping until this process exits.
}

unsigned long long debugUsbSettingRevision() {
    UsbSettingLock lock;
    return g_usbSettingRevision;
}

void debugRevokeUsbClaim(bool force) {
    if (!usbClaim.cancel[0]) return;
    if (!force && debugUsbPortEpoch() == usbClaim.epoch &&
        debugUsbSettingRevision() == usbClaim.revision) return;
    if (!guardCommand(usbClaim.cancel))
        uicore::logf("usb-prepare: claim cancellation was not accepted");
    usbClaim.cancel[0] = '\0';
}

// The resident gate of a5kresync.so (msc_gate.h): a slot value inside that library's mapping.
static bool residentStartGate(StartGadget value) {
    unsigned long end = 0;
    const unsigned long base = find_base("a5kresync.so", &end);
    const unsigned long address = (unsigned long)value;
    return base && address >= base && address < end;
}

bool debugInstallMscStartGate() {
    UsbSettingLock lock;
    if (startGadgetSlot) return true;
    if (!guardLoaded()) return false;
    unsigned long end = 0;
    const unsigned long base = find_base("libUsbControl.so", &end);
    mscgate::StartSlot native;
    if (!mscgate::findStartSlot(base, end, &native)) return false;
    StartGadget current = *native.slot;
    // Take the slot over from the resident refuse-all gate (it goes back on stop), so that
    // only one of the two gates is ever installed.
    const bool resident = current != native.native && current != native.lazy &&
                          residentStartGate(current);
    if (current != native.native && current != native.lazy && !resident) return false;
    nativeStartGadget = native.native;
    if (!__sync_bool_compare_and_swap(native.slot, current, &denyMscStart)) return false;
    savedStartGadget = current;
    startGadgetSlot = native.slot;
    tookResidentGate = resident;
    return true;
}

bool usbStorageGateHeld() {
    UsbSettingLock lock;
    return startGadgetSlot && *startGadgetSlot == &denyMscStart;
}

void debugRemoveMscStartGate() {
    UsbSettingLock lock;
    if (!startGadgetSlot) return;
    const bool restored = __sync_bool_compare_and_swap(startGadgetSlot, &denyMscStart, savedStartGadget);
    if (tookResidentGate)
        uicore::logf("usb-storage: storage start gate %s", restored ? "handed back to the resident gate"
                                                                     : "NOT handed back (slot changed)");
    startGadgetSlot = 0;
    tookResidentGate = false;
    watchingFirstMscOwner = false;
}

bool debugInstallMscMediaGate() {
    UsbSettingLock lock;
    if (setMediaStatusSlot) return true;
    if (!guardLoaded()) return false;
    unsigned long end = 0;
    const unsigned long base = find_base("libInfraMscServer.so", &end);
    const unsigned long gotOffset = 0x12a60;
    if (!base || end < base || end - base < gotOffset + sizeof(SetMediaStatus)) return false;
    static const unsigned char checkedEntry[] = {0x2d, 0xe9, 0xf0, 0x4f, 0x02, 0x2a, 0x83, 0xb0};
    if (memcmp((const void *)(base + 0x48d0), checkedEntry, sizeof checkedEntry)) return false;
    SetMediaStatus volatile *slot = (SetMediaStatus volatile *)(base + gotOffset);
    SetMediaStatus expected = (SetMediaStatus)(base + 0x48d1);
    SetMediaStatus current = *slot;
    const SetMediaStatus lazy = (SetMediaStatus)(base + 0x3ac8);
    if (current != expected && current != lazy) return false;
    nativeSetMediaStatus = expected;
    if (!__sync_bool_compare_and_swap(slot, current, &denyMscMedia)) return false;
    savedMediaStatus = current;
    setMediaStatusSlot = slot;
    return true;
}

void debugRemoveMscMediaGate() {
    UsbSettingLock lock;
    if (!setMediaStatusSlot) return;
    __sync_bool_compare_and_swap(setMediaStatusSlot, &denyMscMedia, savedMediaStatus);
    setMediaStatusSlot = 0;
}

static const char drained[] = "guard drained; USB export disabled";

static const char *prepareUsb(Engine *eng, unsigned mode, unsigned long long expectedRevision,
                              unsigned epoch, bool claim, UsbGuard *receipt) {
    if (mode != 3 && mode != 4) return "rejected: use safe Backup byte 03 or 04";
    if (epoch && debugUsbPortEpoch() != epoch) return "rejected: USB attachment changed";
    const unsigned long long revision = debugUsbSettingRevision();
    if (revision == ULLONG_MAX || (expectedRevision && expectedRevision != revision))
        return "rejected: USB setting revision changed";
    UsbGuard original, current;
    char range[4][11] = {}, recheck[4][11] = {};
    const int pid = watcherPid();
    unsigned long long stamp, verifyStamp;
    if (access(RESYNC_DONE_MARKER, F_OK) || pid <= 1 || !watcherStart(pid, &stamp) ||
        !extents(range) || !usbGuard(&original) || !stillUp(original, original) ||
        (strcmp(original.usb, "idle") && strcmp(original.usb, "failed")) ||
        !readUsbMode(eng, mode))
        return "rejected: active guarded settings or watcher mismatch";
    if (!syncMenuBackup()) return "rejected: native scoped Backup save failed";
    const unsigned long start = nowMs();
    for (;;) {
        if (!usbGuard(&current) || !stillUp(original, current))
            return "rejected: card changed during save";
        if (!current.dirty && !current.odirty) break;
        if (nowMs() - start >= 5000) return "rejected: pending card writes";
        uicore::beat();
        usleep(100 * 1000);
    }
    const unsigned savedWrites = current.writes;
    // The reader announces its own open to the guard and takes turns with the ownership checker.
    // A "probe end" from here could end the checker's turn: the guard then takes its open for a
    // USB hand-over.
    if (!readSavedUsb(original, range, mode)) return "rejected: durable USB reader failed";
    if (!usbGuard(&current) || !stillUp(original, current) ||
        current.dirty || current.odirty || current.writes != savedWrites || !readUsbMode(eng, mode) ||
        !extents(recheck) || memcmp(range, recheck, sizeof range) ||
        watcherPid() != pid || !watcherStart(pid, &verifyStamp) || verifyStamp != stamp)
        return "rejected: saved USB byte or card ownership changed";
    const unsigned long seq = strtoul(original.seq, 0, 16);
    if (seq >= 0xffffffffUL) return "rejected: request sequence exhausted";
    char sequence[9], command[48];
    snprintf(sequence, sizeof sequence, "%08lx", seq + 1);
    snprintf(command, sizeof command, "usb-detach %s %s", original.nonce, sequence);
    // The guard answers EBUSY while the ownership checker has the card open. The checker waits for
    // the reader's turn and runs right after it, so that is likely here: ask again.
    for (const unsigned long asked = nowMs();;) {
        {
            UsbSettingLock lock;
            if (g_usbSettingRevision != revision)
                return "rejected: USB setting revision changed";
            if (epoch && (!usbPortWatching || *usbPortEpoch != epoch))
                return "rejected: USB attachment changed before drain";
            if (guardCommand(command)) {
                if (nowMs() - asked >= 100) uicore::logf("usb-prepare: card busy for %lu ms", nowMs() - asked);
                break;
            }
        }
        if (errno != EBUSY || nowMs() - asked >= 20000) return "rejected: kernel request refused";
        uicore::beat();
        usleep(100 * 1000);
    }
    const unsigned long queued = nowMs();
    const char *failure = "rejected: drain or watcher exit unconfirmed";
    while (nowMs() - queued < 5000) {
        if (epoch && debugUsbPortEpoch() != epoch) {
            failure = "rejected: USB attachment changed during drain";
            break;
        }
        if (!usbGuard(&current) || !sameOwner(original, current) || strcmp(sequence, current.seq) ||
            strcmp(current.format, "idle") || !strcmp(current.usb, "failed")) {
            failure = "rejected: kernel did not acknowledge the drain";
            break;
        }
        if (debugUsbSettingRevision() != revision) {
            failure = "rejected: USB setting revision changed during drain";
            break;
        }
        if (!strcmp(current.state, "DETACHED") && !strcmp(current.usb, "ready") &&
            !current.dirty && !current.odirty && watcherPid() == pid &&
            kill(pid, 0) < 0 && errno == ESRCH) {
            if (!claim) {
                if (receipt) *receipt = current;
                return drained;
            }
            UsbSettingLock lock;
            if (!usbPortWatching || *usbPortEpoch != epoch || g_usbSettingRevision != revision) {
                failure = "rejected: USB attachment or setting changed before claim";
                break;
            }
            snprintf(command, sizeof command, "usb-accept %s %s", original.nonce, sequence);
            if (!guardCommand(command)) {
                failure = "rejected: USB drain claim refused";
                break;
            }
            if (*usbPortEpoch != epoch) {
                failure = "rejected: USB attachment changed during claim";
                break;
            }
            snprintf(usbClaim.cancel, sizeof usbClaim.cancel, "usb-cancel %s %s", original.nonce, sequence);
            usbClaim.epoch = epoch;
            usbClaim.revision = revision;
            return "guard drain claimed; USB export disabled";
        }
        uicore::beat();
        usleep(100 * 1000);
    }
    snprintf(command, sizeof command, "usb-cancel %s %s", original.nonce, sequence);
    if (!guardCommand(command))
        return "rejected: drain unconfirmed and cancellation not accepted";
    return failure;
}

#ifdef A5K_DEBUG
const char *debugUsbPrepare(Engine *eng, unsigned mode, unsigned long long revision,
                            bool requireAttached) {
    const unsigned epoch = requireAttached ? debugUsbPortEpoch() : 0;
    if (requireAttached && !(epoch & 1)) return "rejected: no observed USB attachment";
    return prepareUsb(eng, mode, revision, epoch, requireAttached, 0);
}
#endif

static void cancelUsb(const char *nonce, const char *seq) {
    char command[48];
    snprintf(command, sizeof command, "usb-cancel %s %s", nonce, seq);
    if (!guardCommand(command)) uicore::logf("usb-msc-gate: storage cancellation was not accepted");
}

static const char armed[] = "armed for next USB attachment";

// The port observer only sees changes, so before the first cable of a session it knows nothing.
// Take the level UsbControl holds for port 0 instead. Its 0 also stands for "nothing reported yet".
// That is safe here: storage only ever starts on the next attachment the observer sees.
static void seedUsbPort() {
    // Firmware 1.10 libUsbControl.so: UsbControl::GetJackStatus and the singleton GetInstance returns.
    static const unsigned char entry[] = {0xb0, 0xb5, 0x82, 0xb0, 0x04, 0x46, 0x00, 0xaf};
    unsigned long end = 0;
    const unsigned long base = find_base("libUsbControl.so", &end);
    if (!base || end < base || end - base < 0x1eaac ||
        memcmp((const void *)(base + 0x12518), entry, sizeof entry)) return;
    void *const control = *(void *volatile *)(base + 0x1eaa8);
    if (!control) return;
    const int level = ((int (*)(void *, unsigned))((base + 0x12518) | 1))(control, 1);
    UsbSettingLock lock;
    // A change seen meanwhile wins.
    if (usbPortWatching) __sync_bool_compare_and_swap(usbPortEpoch, 0, level ? 3 : 2);
}

static const char *armMscStorage(Engine *eng, unsigned mode, bool selectMode) {
    if (mode != 1 && mode != 2) return "rejected: select Auto or Mass Storage";
    if (!debugUsbPortEpoch()) seedUsbPort();
    unsigned epoch;
    unsigned long long revision;
    {
        UsbSettingLock lock;
        if (!watchingFirstMscOwner || !startGadgetSlot || *startGadgetSlot != &denyMscStart)
            return "rejected: native USB storage history unverified";
        if (mscAttachment.armed || mscAttachment.started || selectedStorageMode)
            return "rejected: this process already used a storage hand-off";
        epoch = usbPortWatching ? *usbPortEpoch : 0;
        revision = g_usbSettingRevision;
    }
    if (!epoch || (epoch & 1) || epoch > UINT_MAX - 3)
        return "rejected: no observed disconnected port";
    if (revision >= ULLONG_MAX - 1) return "rejected: USB setting revision exhausted";
    const unsigned saved = readUsbMode(eng, 3) ? 3 : 4;
    UsbGuard receipt, guard;
    const char *prepared = prepareUsb(eng, saved, revision, epoch, false, &receipt);
    if (prepared != drained) return prepared;
    UsbSettingLock lock;
    if (!usbGuard(&guard) || !sameOwner(receipt, guard) || strcmp(receipt.seq, guard.seq) ||
        strcmp(guard.state, "DETACHED") || strcmp(guard.usb, "ready") || strcmp(guard.format, "idle") ||
        !watchingFirstMscOwner || !startGadgetSlot || *startGadgetSlot != &denyMscStart ||
        !usbPortWatching || *usbPortEpoch != epoch || mscAttachment.armed ||
        mscAttachment.started || selectedStorageMode ||
        g_usbSettingRevision != revision || !readUsbMode(eng, saved)) {
        cancelUsb(receipt.nonce, receipt.seq);
        return "rejected: USB attachment, settings or native owner changed while arming";
    }
    if (selectMode) {
        // The card already contains the safe value. Do not perform a Backup
        // save after this temporary stock menu change.
        selectedStorageMode = true;
        mscAttachment.restoreMode = saved;
        ++g_usbSettingRevision;
        const int changed = eng->cvpdmGroupWrite(138, mode - 1);
        if (!changed || !readUsbMode(eng, mode) || *usbPortEpoch != epoch) {
            cancelUsb(receipt.nonce, receipt.seq);
            return "rejected: native USB mode selection unconfirmed";
        }
    }
    strcpy(mscAttachment.nonce, receipt.nonce);
    strcpy(mscAttachment.sequence, receipt.seq);
    mscAttachment.revision = g_usbSettingRevision;
    mscAttachment.epoch = epoch + 3;  // Next accepted port-0 ON after this OFF.
    mscAttachment.mask = mode == 1 ? 3 : 1;
    mscAttachment.started = false;
    mscAttachment.armed = true;
    return armed;
}

#ifdef A5K_DEBUG
const char *debugArmMscStorage(Engine *eng, unsigned mode) {
    return armMscStorage(eng, mode, false);
}
#endif

bool requestUsbStorage(Engine *eng, unsigned mode) {
    const char *result = armMscStorage(eng, mode, true);
    uicore::logf("usb-storage: %s", result);
    if (result != armed) pollUsbStorage(eng);
    return result == armed;
}

bool debugWatchFirstMscOwner() {
    {
        UsbSettingLock lock;
        if (watchingFirstMscOwner) return true;
    }
    const unsigned epoch = debugUsbPortEpoch();
    if ((epoch & 1) || find_base("libInfraMscServer.so") || !debugInstallMscStartGate())
        return false;
    UsbSettingLock lock;
    if (!usbPortWatching || *usbPortEpoch != epoch || find_base("libInfraMscServer.so"))
        return false;
    watchingFirstMscOwner = true;
    return true;
}

void pollUsbStorage(Engine *eng, bool force) {
    UsbSettingLock lock;
    if (mscAttachment.armed) {
        const unsigned epoch = usbPortWatching ? *usbPortEpoch : 0;
        if (!force && g_usbSettingRevision == mscAttachment.revision &&
            (epoch == mscAttachment.epoch ||
             (!mscAttachment.started && epoch == mscAttachment.epoch - 3))) return;
        cancelUsb(mscAttachment.nonce, mscAttachment.sequence);
        mscAttachment.armed = false;
    }
    if (!mscAttachment.restoreMode || !eng) return;
    if (!readUsbMode(eng, 3) && !readUsbMode(eng, 4)) {
        eng->cvpdmGroupWrite(138, mscAttachment.restoreMode - 1);
        if (!readUsbMode(eng, mscAttachment.restoreMode)) return;
    }
    mscAttachment.restoreMode = 0;
    uicore::logf("usb-storage: safe live mode restored");
}

void startUsbStorage(Engine *eng) {
    if (!guardLoaded()) return;
    if (debugWatchUsbPort(eng))
        uicore::logf("usb-storage: first owner watch %s",
                     debugWatchFirstMscOwner() ? "active" : "unavailable");
    // The stock menu writes USB Connection without our setting adapter.
    // Refuse every unarmed storage start even when the one-time hand-off
    // is unavailable (no port observer, or a storage owner older than this
    // UI). Otherwise the card is exported while the guard owns it.
    // a5kresync.so keeps a refuse-all gate in the same slot for the whole session; this UI
    // takes it over while it runs (msc_gate.h).
    const bool start = debugInstallMscStartGate();
    const bool media = find_base("libInfraMscServer.so") && debugInstallMscMediaGate();
    bool resident;
    {
        UsbSettingLock lock;
        resident = tookResidentGate;
    }
    uicore::logf("usb-storage: storage start gate %s%s, media gate %s",
                 start ? "installed" : "UNAVAILABLE", resident ? " (taken over from the resident gate)" : "",
                 media ? "installed" : "deferred");
}

void stopUsbStorage(Engine *eng) {
    pollUsbStorage(eng, true);
    {
        UsbSettingLock lock;
        // The stock gadget can still finish work after the UI stops.
        // Keep both gates for the life of this process once a release
        // hand-off has selected storage.
        if (selectedStorageMode) return;
    }
    debugRemoveMscStartGate();
    debugRemoveMscMediaGate();
    debugStopWatchingUsbPort();
}

const char *sessionStateName(int s) {
    switch (s) {
        case SS_UP: return "UP"; case SS_AWAY: return "AWAY"; case SS_DETACHED: return "DETACHED";
        case SS_LATCHED: return "LATCHED"; default: return "NONE";
    }
}

void emunandSession(SessionInfo *out) {
    pthread_mutex_lock(&g_mu);
    unsigned long t = nowMs();
    if (!g_have || t - g_lastMs >= 2000) {
        SessionInfo s; memset(&s, 0, sizeof s);
        s.resyncPending = resyncPending();
        char why[64] = "";
        int st = readProcNode(why, sizeof why);
        if (st >= 0) s.source = 1;
        else {
            bool reloaded = access(RESYNC_RELOAD_MARKER, F_OK) == 0;
            if (guardLoaded() || reloaded) {
                st = readKernelLog(why, sizeof why);
                if (st >= 0) s.source = 2;
                else if (g_have && g_cache.source == 2) {   // the line scrolled out of the ring (measured:
                    st = g_cache.state; s.source = 2;      // ~50 s in the emulator): keep the last state seen
                    snprintf(why, sizeof why, "%s", g_cache.why);
                } else { st = SS_UP; s.source = 3; }     // loaded, no trouble line ever seen
            } else st = SS_NONE;
        }
        if (st == SS_DETACHED || st == SS_LATCHED) {
            if (g_sticky != SS_LATCHED) { g_sticky = st; snprintf(g_stickyWhy, sizeof g_stickyWhy, "%s", why); }
        }
        if (g_sticky != SS_NONE && (st == SS_UP || st == SS_AWAY || st == SS_NONE || st < 0)) {
            st = g_sticky; snprintf(why, sizeof why, "%s", g_stickyWhy);   // the log wrapped: keep the terminal state
        }
        s.state = st < 0 ? SS_NONE : st;
        snprintf(s.why, sizeof s.why, "%s", why);
        g_cache = s; g_lastMs = t; g_have = true;
    }
    *out = g_cache;
    out->mechanicalOffRefused = g_readOffRefused && g_readOffRefused() == 1;
    pthread_mutex_unlock(&g_mu);
}

// The replacement host binds its reporting callback before starting the UI.
extern "C" __attribute__((visibility("default")))
void a5k_ui_set_shutdown_status_v1(int (*readOffRefused)(void)) {
    pthread_mutex_lock(&g_mu);
    g_readOffRefused = readOffRefused;
    pthread_mutex_unlock(&g_mu);
}

}  // namespace a5kinproc
