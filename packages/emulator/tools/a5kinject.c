/*
 * a5kinject.c - ptrace .so injector for im.elf (Track B route (b)).
 *
 *   a5kinject <pid> <so_path> <dlopen_off_hex> [libc_match]
 *
 * Attaches to the im.elf thread <pid>, hijacks it to call glibc's
 * __libc_dlopen_mode(so_path, RTLD_NOW) at (libc_base + dlopen_off), catches
 * the return via a NULL return address (deliberate SIGSEGV), reads the handle,
 * then restores the saved registers and detaches so im.elf resumes unchanged.
 * libc_base is read from /proc/<pid>/maps (first r-xp mapping of libc_match,
 * default "libc-2.11").  __libc_dlopen_mode on this glibc is a Thumb function,
 * so the call is entered with the CPSR Thumb bit set.
 *
 * RAM-only, no flash writes.  On any ptrace failure it detaches and reports the
 * exact failing step so im.elf (the camera-engine host) is never left stopped.
 *
 * Bounded waits (docs/RE/usb/0004).  The hijacked thread is im.elf's main
 * thread; a dlopen (or a library constructor) that never returns would leave
 * that thread, and with it the camera UI, dead until a battery pull.  So:
 *   - the call has a deadline, A5K_INJ_TIMEOUT seconds (default 30).  When it
 *     passes, the thread is stopped (SIGSTOP, which a tracer receives as a
 *     stop), its registers and stack are logged, the registers saved at attach
 *     are put back and the thread is detached: im.elf continues where it was
 *     interrupted.  Exit status 4.  Before that, the loader lock the aborted
 *     dlopen held is released (see release_loader_lock).  Anything else the
 *     aborted call had done stays done (the library may be mapped, threads it
 *     started keep running) -- the log says where the thread was.
 *     A thread in an UNINTERRUPTIBLE wait cannot be stopped (e.g. a FUSE request
 *     that its server has already taken: the kernel then blocks every signal but
 *     SIGKILL).  The call cannot be aborted then; see the background case below.
 *     docs/RE/usb/0004 has the measured case: a constructor's stat() on the card
 *     (FUSE, served by im.elf's own FuFsys thread) while that thread waits for the
 *     loader lock the constructor's dlopen holds.  The only cure for that class is
 *     a constructor that does not wait for any other thread.
 *   - a fault inside the call (any SIGSEGV/SIGBUS/SIGILL/SIGFPE that is not the
 *     return to address 0) is not delivered (it would kill im.elf): the call is
 *     aborted the same way.  Exit status 3.
 *   - any other signal that arrives during the call is passed on to the thread
 *     (its handler runs on the hijacked stack and returns into the call), a
 *     stop signal that is not ours is dropped, and the wait goes on.
 *   - the attach has a deadline too, A5K_INJ_ATTACH_TIMEOUT seconds (default
 *     10): a thread in an uninterruptible kernel wait does not stop.  Nothing
 *     has been changed at that point; the injector gives up the injection.
 *   - all ptrace work runs in a child process.  The parent returns to the caller
 *     at the latest A5K_INJ_ATTACH_TIMEOUT + A5K_INJ_TIMEOUT + 10 s after the
 *     start (exit status 5) even if the target thread cannot be stopped; the
 *     child then stays behind as the tracer, and as soon as the thread stops (or
 *     the call returns) it restores and detaches it.  Leaving the tracer alive
 *     matters: a tracer that exits while the call is still running lets the
 *     return to address 0 kill im.elf.
 * On success the output and the exit status (0) are what they always were.
 *
 * Exit status: 0 called and returned (a NULL handle is reported, not an error),
 * 1 setup / ptrace failure or target gone, 2 usage, 3 fault in the call (aborted),
 * 4 call timed out (aborted), 5 still waiting in the background, 6 attach timed
 * out (nothing injected).
 *
 * dlopen offset (firmware 1.10): from the guest rootfs libc,
 *   arm-*-readelf -sW lib/libc-2.11.2.so | grep __libc_dlopen_mode
 *   -> st_value 0x000c37cd (LSB=1 -> Thumb) => pass off = c37cc.
 * libc base varies per boot, so it is resolved live from /proc/<pid>/maps.
 *
 * Build (glibc ARM, soft-float; docker image a5k-cross = Ubuntu 12.04
 * arm-linux-gnueabi gcc 4.6):
 *   arm-linux-gnueabi-gcc -std=gnu99 -O2 -static -fno-stack-protector \
 *     -o a5kinject tools/a5kinject.c -lrt
 * Run (emulator guest shell):
 *   P=$(grep -la im.elf /proc/[0-9]+/cmdline ...); a5kinject $P /android/a5k/inj.so c37cc
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>
#include <sys/ptrace.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <sys/types.h>
#include <elf.h>

#ifndef __WALL
#define __WALL 0x40000000
#endif

/* ARM PTRACE_GETREGS/SETREGS: 18 words (r0-15, cpsr, orig_r0) */
#define NREG 18
#define R_SP   13
#define R_LR   14
#define R_PC   15
#define R_CPSR 16
#define CPSR_T 0x20u          /* Thumb execution state bit */
#define RTLD_NOW 2

static long xptrace(int req, pid_t pid, void *addr, void *data, const char *w)
{
    errno = 0;
    long r = ptrace(req, pid, addr, data);
    if (r == -1 && errno) {
        fprintf(stderr, "a5kinject: ptrace(%s) failed: %s\n", w, strerror(errno));
    }
    return r;
}

static unsigned long libc_base(pid_t pid, const char *match)
{
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/maps", (int)pid);
    FILE *f = fopen(path, "r");
    if (!f) { perror("open maps"); return 0; }
    char line[512];
    unsigned long best = 0;
    while (fgets(line, sizeof line, f)) {
        if (!strstr(line, match)) continue;
        if (!strstr(line, "r-xp")) continue;       /* executable text seg */
        unsigned long s = strtoul(line, 0, 16);
        if (!best || s < best) best = s;            /* lowest = load base */
    }
    fclose(f);
    return best;
}

static long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static int env_secs(const char *name, int def)
{
    const char *v = getenv(name);
    int n = v ? atoi(v) : 0;
    return n > 0 ? n : def;
}

/* "lib+0xoff" for an address, from /proc/<pid>/maps */
static void where(pid_t pid, unsigned long a, char *out, size_t cap)
{
    char path[64], line[512];
    snprintf(out, cap, "?");
    snprintf(path, sizeof path, "/proc/%d/maps", (int)pid);
    FILE *f = fopen(path, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        unsigned long s, e, off; char perm[8]; char name[256] = "";
        if (sscanf(line, "%lx-%lx %7s %lx %*s %*s %255s", &s, &e, perm, &off, name) < 4) continue;
        if (a < s || a >= e) continue;
        const char *b = strrchr(name, '/');
        snprintf(out, cap, "%s+0x%lx", b ? b + 1 : (name[0] ? name : "anon"), a - s + off);
        break;
    }
    fclose(f);
}

/* registers + the top of the stack of the stopped thread, symbolised by mapping */
static void dump_thread(pid_t pid, const unsigned long *r)
{
    char w1[200], w2[200];
    where(pid, r[R_PC], w1, sizeof w1); where(pid, r[R_LR], w2, sizeof w2);
    fprintf(stderr, "a5kinject:   pc=0x%lx (%s) lr=0x%lx (%s) sp=0x%lx cpsr=0x%lx\n",
            r[R_PC], w1, r[R_LR], w2, r[R_SP], r[R_CPSR]);
    fprintf(stderr, "a5kinject:   r0=0x%lx r1=0x%lx r2=0x%lx r3=0x%lx r4=0x%lx r5=0x%lx r6=0x%lx r7=0x%lx orig_r0=0x%lx\n",
            r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7], r[17]);
    /* return addresses on the stack: words that point into an executable mapping */
    int shown = 0;
    for (int i = 0; i < 256 && shown < 12; i++) {
        errno = 0;
        unsigned long v = (unsigned long)ptrace(PTRACE_PEEKDATA, pid, (void *)(r[R_SP] + 4 * i), 0);
        if (errno) break;
        if (v < 0x1000) continue;
        char path[64], line[512]; int x = 0;
        snprintf(path, sizeof path, "/proc/%d/maps", (int)pid);
        FILE *f = fopen(path, "r");
        if (!f) break;
        while (fgets(line, sizeof line, f)) {
            unsigned long s, e;
            if (sscanf(line, "%lx-%lx", &s, &e) == 2 && v >= s && v < e && strstr(line, "r-xp")) { x = 1; break; }
        }
        fclose(f);
        if (!x) continue;
        where(pid, v, w1, sizeof w1);
        fprintf(stderr, "a5kinject:   [sp+0x%03x] 0x%lx %s\n", 4 * i, v, w1);
        shown++;
    }
}

/* wait for a stop of the tracee; 1 = stopped/exited (st set), 0 = deadline passed (deadline < 0: none) */
static int wait_stop(pid_t pid, int *st, long deadline)
{
    for (;;) {
        pid_t r = waitpid(pid, st, WNOHANG | __WALL);
        if (r == pid) return 1;
        if (r < 0 && errno != EINTR) return -1;
        if (deadline >= 0 && now_ms() >= deadline) return 0;
        usleep(10000);
    }
}

/* ---- the dynamic loader's lock (abort path) -------------------------------------------------
 * glibc runs a library's constructors with its loader lock GL(dl_load_lock) held (recursive mutex,
 * owner = the thread in dlopen).  A call aborted inside dlopen would leave that lock held by
 * im.elf's main thread for good, and every other thread that later needs it (dlopen, dlsym, the
 * first call through a lazily bound PLT entry of a dlopen'ed library) would wait forever.  So the
 * abort path releases what the aborted call took: it compares the lock before the call and at the
 * abort, and calls pthread_mutex_unlock in the stopped thread once per level the call added.
 * Layout: glibc 2.11 on ARM, DL_NNS 16 -> _rtld_global + 16 * 76 + 4 (_dl_nns); the mutex's kind
 * word must read PTHREAD_MUTEX_RECURSIVE_NP (1) or nothing is touched. */
#define RTLD_LOAD_LOCK_OFF 0x4c4

struct lockst { long lock, count, owner, kind; int ok; };

/* lowest start address of the mappings whose path contains match; the path is returned */
static unsigned long map_base(pid_t pid, const char *match, char *path, size_t cap)
{
    char mp[64], line[512];
    unsigned long best = 0;
    snprintf(mp, sizeof mp, "/proc/%d/maps", (int)pid);
    FILE *f = fopen(mp, "r");
    if (!f) return 0;
    while (fgets(line, sizeof line, f)) {
        char *p = strchr(line, '/');
        if (!p || !strstr(p, match)) continue;
        unsigned long s = strtoul(line, 0, 16);
        if (!best || s < best) {
            best = s;
            snprintf(path, cap, "%s", p);
            path[strcspn(path, "\n")] = 0;
        }
    }
    fclose(f);
    return best;
}

/* st_value of a dynamic symbol in an ELF32 file (0 = not found) */
static unsigned long elf_sym(const char *file, const char *name)
{
    FILE *f = fopen(file, "rb");
    if (!f) return 0;
    unsigned long r = 0;
    Elf32_Ehdr eh;
    Elf32_Shdr *sh = 0;
    char *str = 0; Elf32_Sym *sym = 0;
    if (fread(&eh, sizeof eh, 1, f) != 1 || memcmp(eh.e_ident, ELFMAG, SELFMAG) || eh.e_shentsize != sizeof(Elf32_Shdr)) goto out;
    sh = malloc(eh.e_shnum * sizeof *sh);
    if (!sh || fseek(f, eh.e_shoff, SEEK_SET) || fread(sh, sizeof *sh, eh.e_shnum, f) != eh.e_shnum) goto out;
    for (int i = 0; i < eh.e_shnum && !r; i++) {
        if (sh[i].sh_type != SHT_DYNSYM || sh[i].sh_link >= eh.e_shnum) continue;
        Elf32_Shdr *ss = &sh[sh[i].sh_link];
        sym = malloc(sh[i].sh_size); str = malloc(ss->sh_size + 1);
        if (!sym || !str) goto out;
        if (fseek(f, sh[i].sh_offset, SEEK_SET) || fread(sym, 1, sh[i].sh_size, f) != sh[i].sh_size) goto out;
        if (fseek(f, ss->sh_offset, SEEK_SET) || fread(str, 1, ss->sh_size, f) != ss->sh_size) goto out;
        str[ss->sh_size] = 0;
        for (unsigned k = 0; k < sh[i].sh_size / sizeof *sym; k++)
            if (sym[k].st_name < ss->sh_size && sym[k].st_value && !strcmp(str + sym[k].st_name, name)) { r = sym[k].st_value; break; }
    }
out:
    free(sh); free(sym); free(str); fclose(f);
    return r;
}

static unsigned long loader_lock_addr(pid_t pid)
{
    char path[400];
    unsigned long base = map_base(pid, "/ld-", path, sizeof path);
    unsigned long g = base ? elf_sym(path, "_rtld_global") : 0;
    return g ? base + g + RTLD_LOAD_LOCK_OFF : 0;
}

static struct lockst read_lock(pid_t pid, unsigned long a)
{
    struct lockst l = { 0, 0, 0, 0, 0 };
    if (!a) return l;
    long *w[4] = { &l.lock, &l.count, &l.owner, &l.kind };
    for (int i = 0; i < 4; i++) {
        errno = 0;
        *w[i] = ptrace(PTRACE_PEEKDATA, pid, (void *)(a + 4 * i), 0);
        if (errno) return l;
    }
    l.ok = (l.kind == 1);                      /* PTHREAD_MUTEX_RECURSIVE_NP */
    return l;
}

/* call fn(a0) in the stopped thread, starting from regs base (stack below its sp); 0 = returned */
static int remote_call(pid_t pid, unsigned long fn, unsigned long a0, const unsigned long *base, long *ret)
{
    unsigned long r[NREG];
    int st;
    memcpy(r, base, sizeof r);
    r[0] = a0;
    r[R_SP] = (base[R_SP] - 0x200) & ~7UL;
    r[R_LR] = 0;
    r[R_PC] = fn & ~1UL;
    r[R_CPSR] = (base[R_CPSR] & ~0x0600FC00UL) | ((fn & 1) ? CPSR_T : 0);   /* IT state cleared */
    if (xptrace(PTRACE_SETREGS, pid, 0, r, "SETREGS unlock") == -1) return -1;
    if (xptrace(PTRACE_CONT, pid, 0, 0, "CONT unlock") == -1) return -1;
    if (wait_stop(pid, &st, now_ms() + 3000) != 1 || !WIFSTOPPED(st)) return -1;
    unsigned long rr[NREG];
    if (xptrace(PTRACE_GETREGS, pid, 0, rr, "GETREGS unlock") == -1) return -1;
    if (WSTOPSIG(st) != SIGSEGV || rr[R_PC] > 1) return -1;
    *ret = (long)rr[0];
    return 0;
}

/* release the loader-lock levels the aborted call added (thread stopped, inside the call) */
static void release_loader_lock(pid_t pid, unsigned long la, struct lockst before, const unsigned long *cur)
{
    struct lockst now = read_lock(pid, la);
    if (!la || !now.ok) {
        fprintf(stderr, "a5kinject: loader lock not checked (glibc layout not recognised)\n");
        return;
    }
    long added = now.owner == pid ? now.count - (before.ok && before.owner == pid ? before.count : 0) : 0;
    fprintf(stderr, "a5kinject: loader lock before the call owner %ld count %ld; at the abort owner %ld count %ld\n",
            before.owner, before.count, now.owner, now.count);
    if (added <= 0) return;
    char path[400];
    unsigned long pb = map_base(pid, "libpthread", path, sizeof path);
    unsigned long fu = pb ? elf_sym(path, "pthread_mutex_unlock") : 0;
    if (!fu) { fprintf(stderr, "a5kinject: pthread_mutex_unlock not found: loader lock LEFT HELD by pid %d\n", (int)pid); return; }
    for (long i = 0; i < added; i++) {
        long rv = -1;
        if (remote_call(pid, pb + fu, la, cur, &rv) || rv != 0) {
            fprintf(stderr, "a5kinject: unlock %ld/%ld failed (%ld): loader lock LEFT HELD by pid %d\n", i + 1, added, rv, (int)pid);
            return;
        }
    }
    now = read_lock(pid, la);
    fprintf(stderr, "a5kinject: loader lock released %ld level%s: owner %ld count %ld\n",
            added, added == 1 ? "" : "s", now.owner, now.count);
}

static int restore_detach(pid_t pid, const unsigned long *saved)
{
    xptrace(PTRACE_SETREGS, pid, 0, (void *)saved, "SETREGS restore");
    xptrace(PTRACE_DETACH, pid, 0, 0, "DETACH");
    printf("a5kinject: detached\n");
    return 0;
}

/* our SIGSTOP was sent but the thread stopped for another reason first: consume that SIGSTOP
 * (with the saved registers in place) before detaching, or it would stop all of im.elf later */
static void drain_stop(pid_t pid, const unsigned long *saved)
{
    int st;
    xptrace(PTRACE_SETREGS, pid, 0, (void *)saved, "SETREGS restore");
    for (int i = 0; i < 8; i++) {
        if (xptrace(PTRACE_CONT, pid, 0, 0, "CONT drain") == -1) return;
        if (wait_stop(pid, &st, now_ms() + 5000) != 1 || !WIFSTOPPED(st)) return;
        int sig = WSTOPSIG(st);
        if (sig == SIGSTOP) return;
        if (sig != SIGSEGV && sig != SIGBUS && sig != SIGILL && sig != SIGFPE) {
            if (xptrace(PTRACE_CONT, pid, 0, (void *)(long)sig, "CONT signal") == -1) return;
            if (wait_stop(pid, &st, now_ms() + 5000) != 1 || !WIFSTOPPED(st)) return;
            if (WSTOPSIG(st) == SIGSTOP) return;
        }
    }
}

static int inject(pid_t pid, const char *so, unsigned long target, int attach_s, int call_s)
{
    if (xptrace(PTRACE_ATTACH, pid, 0, 0, "ATTACH") == -1) return 1;
    int st;
    int w = wait_stop(pid, &st, now_ms() + 1000L * attach_s);
    if (w < 0) { perror("waitpid attach"); return 1; }
    if (w == 0) {
        /* nothing changed yet: the thread is in an uninterruptible wait.  Stay its tracer
         * until it stops (the parent has returned to the caller), then let it go. */
        fprintf(stderr, "a5kinject: ATTACH TIMEOUT: pid %d did not stop within %d s; not injecting "
                "(the thread is released as soon as it stops)\n", (int)pid, attach_s);
        fflush(stderr);
        if (wait_stop(pid, &st, -1) == 1 && WIFSTOPPED(st))
            xptrace(PTRACE_DETACH, pid, 0, 0, "DETACH");
        return 6;
    }
    if (!WIFSTOPPED(st)) { fprintf(stderr, "not stopped after attach\n"); return 1; }

    unsigned long regs[NREG], saved[NREG];
    if (xptrace(PTRACE_GETREGS, pid, 0, regs, "GETREGS") == -1) goto detach;
    memcpy(saved, regs, sizeof regs);
    unsigned long la = loader_lock_addr(pid);          /* for the abort path only */
    struct lockst lk0 = read_lock(pid, la);

    /* scratch on the remote stack: string well above the new sp */
    unsigned long sp = regs[R_SP];
    unsigned long str = (sp - 0x400) & ~7UL;
    unsigned long newsp = (sp - 0x800) & ~7UL;

    size_t n = strlen(so) + 1;
    for (size_t i = 0; i < n; i += 4) {
        unsigned long wd = 0;
        memcpy(&wd, so + i, (n - i >= 4) ? 4 : (n - i));
        if (xptrace(PTRACE_POKETEXT, pid, (void *)(str + i), (void *)wd,
                    "POKETEXT str") == -1) goto restore;
    }

    regs[0] = str;                 /* arg1: so path            */
    regs[1] = RTLD_NOW;            /* arg2: mode               */
    regs[R_SP] = newsp;
    regs[R_LR] = 0;                /* return to NULL -> SIGSEGV */
    regs[R_PC] = target & ~1UL;    /* Thumb entry, bit0 cleared */
    regs[R_CPSR] = saved[R_CPSR] | CPSR_T;
    if (xptrace(PTRACE_SETREGS, pid, 0, regs, "SETREGS call") == -1) goto restore;
    if (xptrace(PTRACE_CONT, pid, 0, 0, "CONT call") == -1) goto restore;

    long t0 = now_ms(), deadline = t0 + 1000L * call_s;
    int stop_sent = 0;
    for (;;) {
        w = wait_stop(pid, &st, stop_sent ? -1 : deadline);
        if (w < 0) { perror("waitpid call"); goto restore; }
        if (w == 0) {
            char wp[64], wc[64] = "?";
            snprintf(wp, sizeof wp, "/proc/%d/task/%d/wchan", (int)pid, (int)pid);
            FILE *wf = fopen(wp, "r");
            if (wf) { if (!fgets(wc, sizeof wc, wf)) wc[0] = 0; fclose(wf); }
            fprintf(stderr, "a5kinject: TIMEOUT: the call did not return within %d s (thread waits in %s); "
                    "stopping it to put its registers back\n", call_s, wc);
            fflush(stderr);
            syscall(SYS_tgkill, (int)pid, (int)pid, SIGSTOP);   /* reported to us as a stop */
            stop_sent = 1;
            continue;
        }
        if (WIFEXITED(st)) {
            fprintf(stderr, "a5kinject: TARGET EXITED (code %d) during call!\n", WEXITSTATUS(st));
            return 1;
        }
        if (WIFSIGNALED(st)) {
            fprintf(stderr, "a5kinject: TARGET KILLED by signal %d during call!\n", WTERMSIG(st));
            return 1;
        }
        if (!WIFSTOPPED(st)) continue;
        int sig = WSTOPSIG(st);
        unsigned long rr[NREG];
        if (xptrace(PTRACE_GETREGS, pid, 0, rr, "GETREGS result") == -1) goto restore;
        if (sig == SIGSEGV && rr[R_PC] <= 1) {                  /* the return to address 0 */
            printf("a5kinject: returned, stopsig=%d pc=0x%lx handle=0x%lx\n", sig, rr[R_PC], rr[0]);
            printf("a5kinject: call took %ld ms\n", now_ms() - t0);
            if (rr[0] == 0)
                fprintf(stderr, "a5kinject: WARNING dlopen returned NULL\n");
            if (stop_sent) drain_stop(pid, saved);
            goto restore;
        }
        if (sig == SIGSTOP && stop_sent) {
            fprintf(stderr, "a5kinject: call ABORTED after %ld ms; the thread was here:\n", now_ms() - t0);
            dump_thread(pid, rr);
            release_loader_lock(pid, la, lk0, rr);
            fflush(stderr);
            restore_detach(pid, saved);
            fprintf(stderr, "a5kinject: registers restored; pid %d continues where it was interrupted\n", (int)pid);
            return 4;
        }
        if (sig == SIGSEGV || sig == SIGBUS || sig == SIGILL || sig == SIGFPE) {
            fprintf(stderr, "a5kinject: FAULT (signal %d) inside the call after %ld ms; not delivered, call aborted:\n",
                    sig, now_ms() - t0);
            dump_thread(pid, rr);
            release_loader_lock(pid, la, lk0, rr);
            fflush(stderr);
            if (stop_sent) drain_stop(pid, saved);
            restore_detach(pid, saved);
            fprintf(stderr, "a5kinject: registers restored; pid %d continues where it was interrupted\n", (int)pid);
            return 3;
        }
        /* a signal for the thread while it runs the call: drop stray stops, pass the rest on */
        int pass = (sig == SIGSTOP || sig == SIGTSTP || sig == SIGTTIN || sig == SIGTTOU) ? 0 : sig;
        if (xptrace(PTRACE_CONT, pid, 0, (void *)(long)pass, "CONT signal") == -1) goto restore;
    }

restore:
    xptrace(PTRACE_SETREGS, pid, 0, saved, "SETREGS restore");
detach:
    xptrace(PTRACE_DETACH, pid, 0, 0, "DETACH");
    printf("a5kinject: detached\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 4) {
        fprintf(stderr, "usage: %s <pid> <so_path> <dlopen_off_hex> [libc_match]\n",
                argv[0]);
        return 2;
    }
    pid_t pid = (pid_t)atoi(argv[1]);
    const char *so = argv[2];
    unsigned long off = strtoul(argv[3], 0, 16);
    const char *match = argc > 4 ? argv[4] : "libc-2.11";
    int attach_s = env_secs("A5K_INJ_ATTACH_TIMEOUT", 10);
    int call_s = env_secs("A5K_INJ_TIMEOUT", 30);

    setvbuf(stdout, 0, _IOLBF, 0);                 /* the caller's log sees each line as it happens */
    unsigned long base = libc_base(pid, match);
    if (!base) { fprintf(stderr, "a5kinject: libc base not found\n"); return 1; }
    unsigned long target = base + off;             /* Thumb entry */
    printf("a5kinject: pid=%d libc_base=0x%lx dlopen=0x%lx so=%s\n",
           (int)pid, base, target, so);

    pid_t c = fork();
    if (c < 0) { perror("fork"); return 1; }
    if (c == 0) _exit(inject(pid, so, target, attach_s, call_s));

    long deadline = now_ms() + 1000L * (attach_s + call_s + 10);
    for (;;) {
        int st;
        pid_t r = waitpid(c, &st, WNOHANG);
        if (r == c) return WIFEXITED(st) ? WEXITSTATUS(st) : 1;
        if (r < 0 && errno != EINTR) { perror("waitpid injector"); return 1; }
        if (now_ms() >= deadline) break;
        usleep(20000);
    }
    fprintf(stderr, "a5kinject: GAVE UP WAITING: pid %d could not be stopped; injector pid %d stays its "
            "tracer in the background and releases it when it stops\n", (int)pid, (int)c);
    return 5;
}
