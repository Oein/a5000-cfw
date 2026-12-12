/* a5k_bkreload -- one-shot: reload backup.ko's RAM settings image from /setting/Backup.bin.
 *
 * Why (docs/RE/boot/0020): the bootloader preloads the settings image ("Backup") into RAM
 * from PHYSICAL NAND. Once the emuNAND logical overlay is on, /setting/Backup.bin is the
 * card image's copy, but backup.ko still holds the physical one and every save path
 * (backup_shutdown, Backup_sync_subsystem, ...) would write that stale image over the card
 * copy. This module redoes what stock Backup_protect() does at its tail: take all 256
 * backup_rwlock write locks, call backupfile_load(1) (file -> RAM), release.
 *
 * Boot-time state is kept: the RAM image is not only "the file". The bootloader patches
 * loader-owned values into it (e.g. the boot mode, 0x0051000F) and the camera writes values
 * that are not saved yet. Before the overlay is switched on, the launcher copies the PHYSICAL
 * /setting/Backup.bin to tmpfs (BASELINE below). Every byte where the live RAM image differs
 * from that baseline is boot-time state; after the reload those bytes are put back and the
 * header byte-sum (+0x20) is adjusted by the delta. Without a baseline file the reload is
 * plain (logged).
 *
 * Load it AFTER the overlay is on and /setting is mounted again. init always returns an
 * error (-EAGAIN) so the module never stays loaded; the result is in the kernel log.
 * RAM only: no file or flash write is issued by this module. */
typedef unsigned long ulong; typedef unsigned int u32; typedef unsigned char u8;
extern ulong kallsyms_lookup_name(const char *name);
extern int printk(const char *fmt, ...);

#define BASELINE "/android/a5k/bkphys.bin"
#define CKSUM_OFF 0x20u             /* header checksum: byte sum of the image (LE u32) */
#define NLOCK 256
#define LOCK_STRIDE 0x1c            /* backup_rwlock[7 * i] (ints) */
#define COOKIE 0xAAAAAAAAu          /* Data_GetCookie() of a valid image (-1431655766) */

static u32 img_sum(const u8 *p, u32 n) { u32 s = 0, i; for (i = 0; i < n; i++) s = s * 31 + p[i]; return s; }

int init_module(void);
int init_module(void)
{
    int  (*load)(int)          = (void *)kallsyms_lookup_name("backupfile_load");
    void (*down_w)(void *)     = (void *)kallsyms_lookup_name("rt_down_write");
    void (*up_w)(void *)       = (void *)kallsyms_lookup_name("rt_up_write");
    u32  (*cookie)(const u8 *) = (void *)kallsyms_lookup_name("Data_GetCookie");
    u32  *prot                 = (u32 *)kallsyms_lookup_name("Backup_protect");
    u32  *shut                 = (u32 *)kallsyms_lookup_name("backup_shutdown");
    u8   *locks = 0; u8 **pstart = 0; u32 *psize = 0;
    void *(*k_vmalloc)(ulong)  = (void *)kallsyms_lookup_name("vmalloc");
    void  (*k_vfree)(void *)   = (void *)kallsyms_lookup_name("vfree");
    void *(*k_open)(const char *, int, int)            = (void *)kallsyms_lookup_name("filp_open");
    int   (*k_read)(void *, long long, char *, ulong)  = (void *)kallsyms_lookup_name("kernel_read");
    int   (*k_close)(void *, void *)                   = (void *)kallsyms_lookup_name("filp_close");
    u8 *old_start, *base = 0, *keep = 0; u32 old_size, before, after, n, nvol = 0, nfix = 0; int i, rc, have_base = 0;

    /* The kernel has no KALLSYMS_ALL: data symbols are not resolvable by name. Take the
     * addresses from the (relocated) literal pools of two functions that are, after
     * checking the instructions that load them:
     *   Backup_protect+0x34   ldr r3,[pc,#72]  -> +0x84 = &backup_rwlock
     *   backup_shutdown+0x0c  ldr r3,[pc,#16]  -> +0x24 = &Backup_bin_start; size = start+4 */
    if (prot && shut && prot[0x34 / 4] == 0xe59f3048u && shut[0x0c / 4] == 0xe59f3010u) {
        locks  = (u8 *)(ulong)prot[0x84 / 4];
        pstart = (u8 **)(ulong)shut[0x24 / 4];
        psize  = (u32 *)((u8 *)pstart + 4);
    }
    if (!load || !down_w || !up_w || !cookie || !locks || !pstart || !psize) {
        printk("a5k_bkreload: symbol missing or code mismatch (%p %p %p %p %p %p %p) -- nothing done\n",
               load, down_w, up_w, cookie, locks, pstart, psize);
        return -2;
    }
    old_start = *pstart; old_size = *psize;
    if (!old_start || !old_size || old_size > (4u << 20) || cookie(old_start) != COOKIE) {
        printk("a5k_bkreload: live image not sane (start %p size %u) -- nothing done\n", old_start, old_size);
        return -22;
    }
    /* baseline (physical file as it was at boot) and a copy of the live image */
    if (k_vmalloc && k_vfree && k_open && k_read && k_close) {
        base = k_vmalloc(old_size); keep = k_vmalloc(old_size);
        if (base && keep) {
            void *f = k_open(BASELINE, 0 /* O_RDONLY */, 0);
            if ((ulong)f < (ulong)-4095L) {
                if (k_read(f, 0LL, (char *)base, old_size) == (int)old_size) have_base = 1;
                k_close(f, 0);
            }
        }
    }
    for (i = 0; i < NLOCK; i++) down_w(locks + i * LOCK_STRIDE);
    before = img_sum(old_start, old_size);
    if (have_base) for (n = 0; n < old_size; n++) keep[n] = old_start[n];
    rc = load(1);
    if (rc != 0 || !*pstart) {                 /* stock zeroes the pointers on failure: put them back */
        *pstart = old_start; *psize = old_size;
        if (have_base) for (n = 0; n < old_size; n++) old_start[n] = keep[n];   /* and the content */
        after = img_sum(old_start, old_size);
        for (i = NLOCK - 1; i >= 0; i--) up_w(locks + i * LOCK_STRIDE);
        printk("a5k_bkreload: *** RELOAD FAILED rc=%d; image restored (sum %08x -> %08x)\n", rc, before, after);
        if (base) k_vfree(base);
        if (keep) k_vfree(keep);
        return -5;
    }
    if (have_base && *pstart == old_start && *psize == old_size) {
        u8 *img = old_start; u32 ck = img[CKSUM_OFF] | img[CKSUM_OFF + 1] << 8 | img[CKSUM_OFF + 2] << 16 | (u32)img[CKSUM_OFF + 3] << 24;
        for (n = 0; n < old_size; n++) {
            if (n >= CKSUM_OFF && n < CKSUM_OFF + 4) continue;
            if (keep[n] != base[n]) {                       /* boot-time state: keep the live value */
                if (img[n] != keep[n]) { ck = ck - img[n] + keep[n]; img[n] = keep[n]; nfix++; }
                nvol++;
            }
        }
        img[CKSUM_OFF] = (u8)ck; img[CKSUM_OFF + 1] = (u8)(ck >> 8); img[CKSUM_OFF + 2] = (u8)(ck >> 16); img[CKSUM_OFF + 3] = (u8)(ck >> 24);
    }
    after = img_sum(*pstart, *psize);
    for (i = NLOCK - 1; i >= 0; i--) up_w(locks + i * LOCK_STRIDE);
    printk("a5k_bkreload: reloaded from file: start %p->%p size %u->%u sum %08x->%08x (%s); baseline %s, boot-time bytes %u, restored %u\n",
           old_start, *pstart, old_size, *psize, before, after, before == after ? "same" : "CHANGED",
           have_base ? "used" : "ABSENT (plain reload)", nvol, nfix);
    if (base) k_vfree(base);
    if (keep) k_vfree(keep);
    return -11;   /* -EAGAIN: one-shot, never stays loaded */
}
