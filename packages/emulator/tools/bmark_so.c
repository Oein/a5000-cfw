/* bmark_so.c - minimal FREESTANDING (no-libc) ARM .so to test whether a
 * glibc-toolchain (a5k-cross) payload with NO libc imports can be dlopen'd by
 * the BIONIC linker (do_dlopen @ fixed 0x3f058e4, RE_CAPTURE_TRIGGER §3.11),
 * i.e. the go/no-go for option B's payload path (§3.12).
 *
 * Its constructor (.init_array) only writes a marker file via raw ARM EABI
 * syscalls (r7=nr, svc #0) — no libc, no relocations against any shared lib.
 * If /android/a5k/bmark.txt appears after injecting this into a bionic process,
 * both uncertainties are cleared: freestanding .so loads under bionic AND the
 * 0x3f058e4 do_dlopen injection works.  RAM-only, reverts nothing.
 *
 * Build (glibc cross, but no libc linked):
 *   docker run --rm -v "$PWD":/work -w /work a5k-cross arm-linux-gnueabi-gcc \
 *     -std=gnu99 -O2 -fPIC -shared -nostdlib -ffreestanding -fno-stack-protector \
 *     -Wl,--hash-style=sysv -Wl,-Bsymbolic -o tools/bmark.so tools/bmark_so.c
 */

/* ---- raw ARM EABI syscalls (no libc) ---- */
static inline long sys3(long n, long a, long b, long c){
    register long r7 __asm__("r7") = n;
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    __asm__ volatile("svc #0" : "+r"(r0) : "r"(r7),"r"(r1),"r"(r2) : "memory");
    return r0;
}
#define SYS_openat 322
#define SYS_write  4
#define SYS_close  6
#define AT_FDCWD   (-100)
#define O_WRONLY   1
#define O_CREAT    0100
#define O_TRUNC    01000

static int s_strlen(const char*s){int n=0;while(s[n])n++;return n;}

static long my_openat(const char*path,long flags,long mode){
    /* openat(AT_FDCWD, path, flags, mode) needs 4 args */
    register long r7 __asm__("r7") = SYS_openat;
    register long r0 __asm__("r0") = AT_FDCWD;
    register long r1 __asm__("r1") = (long)path;
    register long r2 __asm__("r2") = flags;
    register long r3 __asm__("r3") = mode;
    __asm__ volatile("svc #0" : "+r"(r0) : "r"(r7),"r"(r1),"r"(r2),"r"(r3) : "memory");
    return r0;
}

__attribute__((constructor))
static void bmark_init(void){
    const char *path = "/android/a5k/bmark.txt";
    const char *msg  = "BIONIC FREESTANDING PAYLOAD RAN (do_dlopen 0x3f058e4 ok)\n";
    long fd = my_openat(path, O_WRONLY|O_CREAT|O_TRUNC, 0644);
    if (fd < 0) return;
    sys3(SYS_write, fd, (long)msg, s_strlen(msg));
    sys3(SYS_close, fd, 0, 0);
}
