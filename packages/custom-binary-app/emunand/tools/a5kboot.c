/* a5kboot - a5kstore plus the commands the im.elf-free launcher (launcher/REPLACE.SH) needs.
 *
 * Every a5kstore command works unchanged. The launcher installs this binary as
 * /android/a5k/a5kstore, the path the UI's session code expects. It is a separate binary so that
 * the default Card CFW payload keeps its own A5KSTORE.
 *
 *   a5kboot card-open <receipt> <seconds>   power the card through the native media library and hold
 *                                           it until SIGTERM, then close it. A handle that is not
 *                                           closed makes the engine's own open fail later.
 *   a5kboot cat <disk> <path> <out> <max>   read one card file through the raw disk (FAT32/exFAT),
 *                                           fragmented files included; <out> must not exist
 *   a5kboot nonce <disk> <store-lba>        print the session nonce of a verified store header
 *   a5kboot usb-source <image>              USB Connection mode in a FAT12 settings image
 *   a5kboot enroll <disk> <path> <src>      copy <src> into a blank, contiguous overlay file; the
 *                                           header is written only after the data was read back
 *   a5kboot logpad <src> <out> <bytes>      newest part of a log, padded with newlines
 *   a5kboot rawput <disk> <path> <src>      overwrite a preallocated, contiguous REPLACE.LOG in place
 *
 * enroll and rawput write raw sectors. They accept only the SD card's block device (250:10) or a
 * regular file (host tests), and only the extent they resolved themselves. The card must not be
 * mounted: the launcher checks that.
 */
#define A5K_EXFAT_BITMAP_CLUSTERS 16
#define main a5kstore_main
#include "a5kstore.c"
#undef main
#include <dlfcn.h>
#include <signal.h>
#include <sys/sysmacros.h>

#define OVERLAY_SECTORS (USB_SETTINGS_SECTORS + 8u)
#define LOG_LIMIT (1u << 20)
#define OPEN_LIMIT_SECONDS 15

static int number(const char *s, uint64_t *out)
{
    char *end;
    errno = 0;
    if (*s < '0' || *s > '9') return 0;
    *out = strtoull(s, &end, 10);
    return !errno && !*end;
}

static volatile sig_atomic_t stop_requested;
static void on_term(int sig) { (void)sig; stop_requested = 1; }

static int receipt(const char *path, const char *text)
{
    int f = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644), ok;
    if (f < 0) return 0;
    ok = write(f, text, strlen(text)) == (ssize_t)strlen(text);
    return !close(f) && ok;
}

static int cmd_card_open(const char *path, uint64_t seconds)
{
    static const char *const deps[] = {
        "/usr/lib/libosal_uipc.so", "/usr/lib/libosal_utm.so", "/usr/lib/libbackup.so",
        "/usr/lib/libMWF.so", "/usr/lib/libInfraMediaCommon.so" };
    void *lib = NULL, *card = NULL;
    void (*init)(void), (*log_init)(void);
    int (*open_card)(const char *, int, void **);
    int (*close_card)(void *);
    uint64_t end;
    unsigned i;
    int rc;
    for (i = 0; i < sizeof deps / sizeof *deps; i++) {
        lib = dlopen(deps[i], RTLD_LAZY | RTLD_GLOBAL);
        if (!lib) { fprintf(stderr, "%s\n", dlerror()); return 1; }
    }
    log_init = (void (*)(void))dlsym(lib, "MWF_Init");
    init = (void (*)(void))dlsym(lib, "mcmn_init");
    open_card = (int (*)(const char *, int, void **))dlsym(lib, "mcmn_drv_open");
    close_card = (int (*)(void *))dlsym(lib, "mcmn_drv_close");
    if (!log_init || !init || !open_card || !close_card) { fprintf(stderr, "media API missing\n"); return 1; }
    /* The media library logs errors (no card, for one) through libMWF's queue. Without MWF_Init that
     * is a null pointer, and a crashing process stops this kernel in its exception monitor. */
    log_init();
    alarm(OPEN_LIMIT_SECONDS);
    init();
    rc = open_card("/dev/mmca", 0, &card);
    signal(SIGTERM, on_term);
    alarm(0);
    if (rc || !card) { fprintf(stderr, "card open failed (%d)\n", rc); return 1; }
    if (!receipt(path, "open\n")) { close_card(card); return 1; }
    for (end = mono_ms() + seconds * 1000; !stop_requested && mono_ms() < end;) usleep(100000);
    rc = close_card(card);
    printf("card closed (%d)\n", rc);
    fflush(stdout);
    if (rc || !receipt(path, "closed\n")) return 1;
    return stop_requested ? 0 : 1;
}

/* Leaves fd open and the volume geometry loaded for a cluster walk. */
static int card_file(const char *disk, const char *path, struct res *r)
{
    char err[160];
    rcache_on = 1;
    rc_base = (uint64_t)-1;
    if (resolve_core(disk, path, r, err, sizeof err)) { fprintf(stderr, "%s: %s\n", path, err); return 0; }
    return 1;
}

static int cmd_cat(const char *disk, const char *path, const char *out, uint64_t max)
{
    struct res r;
    uint8_t *buf;
    uint64_t done = 0;
    uint32_t c;
    int o;
    if (!card_file(disk, path, &r)) return 1;
    if (r.len > max || r.bitmap_ok == 0) { fprintf(stderr, "%s: too large or not allocated\n", path); return 1; }
    buf = malloc(spc_bytes);
    o = open(out, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (!buf || o < 0) { perror(out); return 1; }
    for (c = r.c0; done < r.len; ) {
        size_t n = r.len - done > spc_bytes ? spc_bytes : (size_t)(r.len - done);
        if (rd(clus_off(c), buf, n) || write(o, buf, n) != (ssize_t)n) {
            perror(path); close(o); unlink(out); return 1;
        }
        done += n;
        c = r.extents == 1 ? c + 1 : r.fat32 ? fat32_next(c) : fat_next(c);
    }
    free(buf);
    if (close(o)) { perror(out); unlink(out); return 1; }
    printf("cat=ok bytes=%llu extents=%u\n", (unsigned long long)r.len, r.extents);
    return 0;
}

static int cmd_nonce(const char *disk, uint32_t lba)
{
    uint8_t h[512];
    if (open_raw(disk)) return 1;
    if (rd((uint64_t)lba * 512, h, sizeof h) || memcmp(h, "A5KEMUNAND01", 12) || le32(h + 12) != lba) {
        fprintf(stderr, "no store header at lba %u\n", lba); return 1;
    }
    printf("%08x%08x\n", le32(h + 32), le32(h + 36));
    return 0;
}

static int cmd_usb_source(const char *image)
{
    uint32_t length;
    uint8_t *file;
    unsigned mode;
    if ((fd = open(image, O_RDONLY)) < 0) { perror(image); return 1; }
    file = usb_backup_file(0, &length);
    mode = file ? usb_backup_mode(file, length) : 0;
    free(file);
    if (!mode) { fprintf(stderr, "no valid USB Connection value in %s\n", image); return 1; }
    printf("usb_mode=%02u\n", mode);
    return 0;
}

/* A write descriptor for the card, or -1. NAND nodes have another major number. */
static int open_card_rw(const char *disk)
{
    struct stat st;
    int f = open(disk, O_RDWR | O_DIRECT);
    if (f < 0) f = open(disk, O_RDWR);
    if (f < 0) { perror(disk); return -1; }
    if (fstat(f, &st) ||
        !(S_ISREG(st.st_mode) || (S_ISBLK(st.st_mode) && major(st.st_rdev) == 250 && minor(st.st_rdev) == 10))) {
        fprintf(stderr, "%s is not the SD card\n", disk); close(f); return -1;
    }
    return f;
}

static int write_at(int f, uint32_t lba, const uint8_t *data, size_t n)
{
    return lseek64(f, (off64_t)lba * 512, SEEK_SET) == (off64_t)lba * 512 && write(f, data, n) == (ssize_t)n;
}

/* Copies sectors from src to the extent and compares an uncached read of the result. */
static int copy_verified(const char *disk, int out, int src, uint32_t lba, uint32_t sectors)
{
    static uint8_t back[65536];
    static uint8_t data[65536] __attribute__((aligned(4096)));
    uint32_t done, k;
    int pass;
    for (pass = 0; pass < 2; pass++) {
        if (pass && (fsync(out) || (close(fd), open_raw(disk)))) return 0;
        rcache_on = 0;
        if (lseek64(src, 0, SEEK_SET)) return 0;
        for (done = 0; done < sectors; done += k) {
            k = sectors - done > 128 ? 128 : sectors - done;
            if (read(src, data, k * 512) != (ssize_t)(k * 512)) { fprintf(stderr, "source read failed\n"); return 0; }
            if (!pass) { if (!write_at(out, lba + done, data, k * 512)) { perror("card write"); return 0; } }
            else if (rd((uint64_t)(lba + done) * 512, back, k * 512) || memcmp(back, data, k * 512)) {
                fprintf(stderr, "card readback differs at lba %u\n", lba + done); return 0;
            }
        }
    }
    return 1;
}

static int source(const char *path, uint64_t bytes)
{
    int s = open(path, O_RDONLY);
    if (s < 0) { perror(path); return -1; }
    if (lseek64(s, 0, SEEK_END) != (off64_t)bytes) {
        fprintf(stderr, "%s: unexpected size\n", path); close(s); return -1;
    }
    return s;
}

static int cmd_enroll(const char *disk, const char *path, const char *src)
{
    static uint8_t area[4096], head[512] __attribute__((aligned(4096)));
    struct res r;
    unsigned i;
    int s, out;
    if (!card_file(disk, path, &r)) return 1;
    if (r.extents != 1 || r.bitmap_ok == 0 || r.len % 512 || r.sectors < OVERLAY_SECTORS ||
        r.lba + r.sectors > UINT32_MAX) {
        fprintf(stderr, "%s: not one allocated extent of at least %u sectors\n", path, OVERLAY_SECTORS); return 1;
    }
    pbase = rcache_on = 0;
    if (rd(r.lba * 512, area, sizeof area)) { fprintf(stderr, "header area read failed\n"); return 1; }
    for (i = 0; i < sizeof area; i++)
        if (area[i]) { fprintf(stderr, "%s: header area is not blank\n", path); return 1; }
    if ((s = source(src, (uint64_t)USB_SETTINGS_SECTORS * 512)) < 0 || (out = open_card_rw(disk)) < 0) return 1;
    if (!copy_verified(disk, out, s, (uint32_t)r.lba + 8, USB_SETTINGS_SECTORS)) return 1;
    memcpy(head, "A5KLOVL01", 9);
    put32(head + 12, (uint32_t)r.lba);
    put32(head + 16, USB_SETTINGS_START);
    put32(head + 20, USB_SETTINGS_SECTORS);
    if (!write_at(out, (uint32_t)r.lba, head, sizeof head) || fsync(out) || close(out)) { perror("header write"); return 1; }
    printf("enroll=ok lba=%llu sectors=%u\n", (unsigned long long)r.lba, USB_SETTINGS_SECTORS);
    return 0;
}

static int cmd_logpad(const char *src, const char *out, uint64_t bytes)
{
    char *b;
    off64_t len;
    int s, o;
    if (!bytes || bytes > LOG_LIMIT || bytes % 512 || !(b = malloc(bytes))) return 64;
    memset(b, '\n', bytes);
    if ((s = open(src, O_RDONLY)) < 0) { perror(src); return 1; }
    len = lseek64(s, 0, SEEK_END);
    if (len < 0 || lseek64(s, len > (off64_t)bytes ? len - (off64_t)bytes : 0, SEEK_SET) < 0 ||
        read(s, b, bytes) < 0) { perror(src); return 1; }
    o = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (o < 0 || write(o, b, bytes) != (ssize_t)bytes || close(o)) { perror(out); return 1; }
    return 0;
}

static int cmd_rawput(const char *disk, const char *path, const char *src)
{
    const char *base = strrchr(path, '/');
    struct res r;
    int s, out;
    if (strcmp(base ? base + 1 : path, "REPLACE.LOG")) { fprintf(stderr, "rawput writes only REPLACE.LOG\n"); return 64; }
    if (!card_file(disk, path, &r)) return 1;
    if (r.extents != 1 || r.bitmap_ok == 0 || !r.len || r.len % 512 || r.len > LOG_LIMIT || r.lba > UINT32_MAX) {
        fprintf(stderr, "%s: not a small contiguous file\n", path); return 1;
    }
    pbase = rcache_on = 0;
    if ((s = source(src, r.len)) < 0 || (out = open_card_rw(disk)) < 0) return 1;
    if (!copy_verified(disk, out, s, (uint32_t)r.lba, (uint32_t)r.sectors) || close(out)) return 1;
    return 0;
}

int main(int c, char **v)
{
    uint64_t n;
    if (c == 4 && !strcmp(v[1], "card-open")) return number(v[3], &n) && n ? cmd_card_open(v[2], n) : 64;
    if (c == 6 && !strcmp(v[1], "cat")) return number(v[5], &n) ? cmd_cat(v[2], v[3], v[4], n) : 64;
    if (c == 4 && !strcmp(v[1], "nonce")) return number(v[3], &n) && n <= UINT32_MAX ? cmd_nonce(v[2], (uint32_t)n) : 64;
    if (c == 3 && !strcmp(v[1], "usb-source")) return cmd_usb_source(v[2]);
    if (c == 5 && !strcmp(v[1], "enroll")) return cmd_enroll(v[2], v[3], v[4]);
    if (c == 5 && !strcmp(v[1], "logpad")) return number(v[4], &n) ? cmd_logpad(v[2], v[3], n) : 64;
    if (c == 5 && !strcmp(v[1], "rawput")) return cmd_rawput(v[2], v[3], v[4]);
    return a5kstore_main(c, v);
}
