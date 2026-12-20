// emuNAND card-session state for the UI. See emunand_session.h and docs/RE/settings/0006 s9.
#include "emunand_session.h"
#include "resync.h"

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

namespace a5kinproc {

namespace {

pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
SessionInfo g_cache = { SS_NONE, false, 0, "" };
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
    pthread_mutex_unlock(&g_mu);
}

}  // namespace a5kinproc
