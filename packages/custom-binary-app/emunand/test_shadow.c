/* test_shadow.c — host unit test for the FTL page-shadow core logic of
 * a5k_nandguard.c (A5K_GUARD_SHADOW). The real emulator acceptance test (QEMU
 * oracle = 0) must run on the native-QEMU host; this test validates the pure
 * shadow data-path logic (key extraction, SG walk, write-capture, read-serve,
 * erase, partial overlay) on any x86-64 Linux, independent of the kernel/QEMU.
 *
 * It #includes the module source with A5K_SHADOW_HOSTTEST so the kernel-only
 * init/cleanup are excluded, then drives the global leaf hooks directly.
 *
 * The leaf ABI passes some pointers as u32 fields (SGE.addr, PPAGE.blk, SG.e),
 * matching the 32-bit ARM target. On x86-64 we satisfy that by carving every
 * structure the hooks dereference through a u32 out of a MAP_32BIT arena (low
 * 2 GiB), so a real pointer fits in the u32 field. The shadow store itself
 * (g_slot/g_data) is reached only through native C pointers, so it uses plain
 * malloc.
 *
 * Build/run:  make shtest   (cc -DA5K_GUARD_SHADOW -DA5K_SHADOW_HOSTTEST)
 */
#define _GNU_SOURCE 1   /* MAP_32BIT */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#define A5K_GUARD_SHADOW
#define A5K_SHADOW_HOSTTEST
#define A5K_GUARD_SDBACK      /* exercise the GAP E serialize/restore logic (host half) */
#include "a5k_nandguard.c"

/* ---- low-2GiB arena so u32 fields can hold real pointers ---- */
static unsigned char *g_arena;
static unsigned long  g_apos, g_asz;
static void *lo_alloc(unsigned long n)
{
    void *p;
    g_apos = (g_apos + 15) & ~15UL;            /* align */
    if (g_apos + n > g_asz) { fprintf(stderr, "arena oom\n"); exit(2); }
    p = g_arena + g_apos; g_apos += n;
    if ((unsigned long)(size_t)p >> 32) { fprintf(stderr, "arena >4GiB!\n"); exit(2); }
    return p;
}
static u32 lo(void *p) { return (u32)(ulong)p; }   /* pointer -> u32 field */

/* build a PPAGE {PBLK* blk; u32 page} with PBLK {die,plane,pblk} in low mem */
static u32 *mk_ppage(u32 pblk, u32 page)
{
    u32 *blk = (u32 *)lo_alloc(12); blk[0] = 0; blk[1] = 0; blk[2] = pblk;
    u32 *pp  = (u32 *)lo_alloc(8);  pp[0] = lo(blk); pp[1] = page;
    return pp;
}
/* build a PAGEGROUP {die,plane,page,PBLKGROUP*}; PBLKGROUP{g0,GINFO*};
 * GINFO{i0,n_pblks,pblks*} */
static u32 *mk_pagegroup(u32 pblk, u32 page)
{
    u32 *pblks = (u32 *)lo_alloc(4);  pblks[0] = pblk;
    u32 *ginfo = (u32 *)lo_alloc(12); ginfo[0] = 0; ginfo[1] = 1; ginfo[2] = lo(pblks);
    u32 *pbg   = (u32 *)lo_alloc(8);  pbg[0] = 0; pbg[1] = lo(ginfo);
    u32 *pg    = (u32 *)lo_alloc(16); pg[0] = 0; pg[1] = 0; pg[2] = page; pg[3] = lo(pbg);
    return pg;
}
/* build an SG {u32 count; SGE* e} with `nseg` segments of the given lengths,
 * all pointing into one contiguous low-mem data buffer `buf`. */
static u32 *mk_sg(u8 *buf, const u32 *lens, u32 nseg)
{
    u32 *e = (u32 *)lo_alloc((unsigned long)nseg * 8);
    u32 i, off = 0;
    for (i = 0; i < nseg; i++) { e[i*2] = lens[i]; e[i*2+1] = lo(buf + off); off += lens[i]; }
    u32 *sg = (u32 *)lo_alloc(8); sg[0] = nseg; sg[1] = lo(e);
    return sg;
}

/* mock original read leaf: simulate flash returning sentinel 0xAA */
static int mock_orig_rd(u32 *ppage, u32 npages, u32 *out, u32 *sg, u32 *extra)
{
    u32 nseg = sg[0], *e = (u32 *)(ulong)sg[1], s;
    (void)ppage;
    for (s = 0; s < nseg; s++) memset((void *)(ulong)e[s*2+1], 0xAA, e[s*2]);
    if (extra) memset((void *)(ulong)(ulong)extra, 0xAA, npages * OOB_SZ);
    if (out) *out = npages;
    return 0;
}

#ifdef A5K_GUARD_SDBACK
/* in-RAM mock of the SD extent: one SDB_REC_SZ record per shadow slot (1:1 map) */
static u8 (*g_mock_sd)[SDB_REC_SZ];
static u32 g_mock_writes;
static int mock_sink(const u8 *rec, u32 slot)
{ if (slot >= SH_N) return -1; memcpy(g_mock_sd[slot], rec, SDB_REC_SZ); g_mock_writes++; return 0; }
static int mock_src(u8 *rec, u32 slot)
{ if (slot >= SH_N) return -1; memcpy(rec, g_mock_sd[slot], SDB_REC_SZ); return 0; }
#endif

static int g_fail;
static void chk(const char *name, int ok)
{
    printf("  [%s] %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) g_fail++;
}
static void pat_fill(u8 *p, u32 n, u32 seed)
{ u32 i; for (i = 0; i < n; i++) p[i] = (u8)((i * 7 + seed) & 0xFF); }
static int pat_ok(const u8 *p, u32 n, u32 seed)
{ u32 i; for (i = 0; i < n; i++) if (p[i] != (u8)((i * 7 + seed) & 0xFF)) return 0; return 1; }
static int all_byte(const u8 *p, u32 n, u8 v)
{ u32 i; for (i = 0; i < n; i++) if (p[i] != v) return 0; return 1; }

static void reset_shadow(void)
{
    u32 i;
    for (i = 0; i < SH_N; i++) g_slot[i].state = ST_EMPTY;
    for (i = 0; i < NBLK / 32; i++) g_erased[i] = 0;
    for (i = 0; i < 16; i++) g_tr[i] = 0;
    g_sh_count = g_sh_full = g_overflow = 0;
#ifdef A5K_GUARD_SDBACK
    g_dr_head = g_dr_tail = g_dr_resync = 0;
    g_sdb_flushed = g_sdb_restored = g_sdb_badrec = 0;
#endif
    g_apos = 0;   /* reuse arena per test */
}

int main(void)
{
    g_asz = 64u * 1024 * 1024;
    g_arena = mmap(NULL, g_asz, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    if (g_arena == MAP_FAILED) { perror("mmap MAP_32BIT"); return 2; }
    g_slot = malloc(SH_N * sizeof(struct sh_slot));
    g_data = malloc((size_t)SH_N * ENT_SZ);
    if (!g_slot || !g_data) { fprintf(stderr, "malloc\n"); return 2; }
    g_orig_rd_pblk = mock_orig_rd;
    g_orig_rd_grp  = 0;   /* set per group test */

    printf("== geometry ==\n");
    chk("page=4096 oob=8 ppb=64", PAGE_SZ == 4096 && OOB_SZ == 8 && PPB == 64);
    chk("row = pblk<<6|page (5,10)=330", ((5u << 6) | 10u) == 330);

    /* S1: single-page write then full-shadow read */
    printf("== S1 single page write/read ==\n");
    reset_shadow();
    {
        u8 *wbuf = lo_alloc(PAGE_SZ), *wext = lo_alloc(OOB_SZ);
        pat_fill(wbuf, PAGE_SZ, 11); pat_fill(wext, OOB_SZ, 200);
        u32 lens1[1] = { PAGE_SZ };
        u32 *pp = mk_ppage(5, 10), *sg = mk_sg(wbuf, lens1, 1), out = 0;
        chk("write ret 0", sh_w_pblk(pp, 1, &out, sg, (u32 *)wext) == 0);
        chk("write *out=1", out == 1);
        chk("shadow has 1 page", g_sh_count == 1);

        u8 *rbuf = lo_alloc(PAGE_SZ), *rext = lo_alloc(OOB_SZ);
        memset(rbuf, 0, PAGE_SZ); memset(rext, 0, OOB_SZ);
        u32 *pp2 = mk_ppage(5, 10), *sg2 = mk_sg(rbuf, lens1, 1), out2 = 0;
        chk("read ret 0", sh_r_pblk(pp2, 1, &out2, sg2, (u32 *)rext) == 0);
        chk("read served whole (tr10)", g_tr[10] == 1 && g_tr[11] == 0);
        chk("read data matches", pat_ok(rbuf, PAGE_SZ, 11));
        chk("read oob matches", pat_ok(rext, OOB_SZ, 200));
    }

    /* S2: 3-page write split across 2 non-page-aligned SGE segments */
    printf("== S2 multi-page split SGE ==\n");
    reset_shadow();
    {
        u32 npg = 3, tot = npg * PAGE_SZ;
        u8 *wbuf = lo_alloc(tot), *wext = lo_alloc(npg * OOB_SZ);
        pat_fill(wbuf, tot, 33); pat_fill(wext, npg * OOB_SZ, 77);
        u32 lens2[2] = { 5000, tot - 5000 };          /* crosses page boundaries */
        u32 *pp = mk_ppage(7, 0), *sg = mk_sg(wbuf, lens2, 2), out = 0;
        chk("write ret 0", sh_w_pblk(pp, npg, &out, sg, (u32 *)wext) == 0);
        chk("shadow has 3 pages", g_sh_count == 3);

        u8 *rbuf = lo_alloc(tot), *rext = lo_alloc(npg * OOB_SZ);
        memset(rbuf, 0, tot); memset(rext, 0, npg * OOB_SZ);
        u32 lensr[1] = { tot };
        u32 *pp2 = mk_ppage(7, 0), *sg2 = mk_sg(rbuf, lensr, 1), out2 = 0;
        chk("read ret 0", sh_r_pblk(pp2, npg, &out2, sg2, (u32 *)rext) == 0);
        chk("read served whole", g_tr[10] == 1 && g_tr[11] == 0);
        chk("all 3 pages data match", pat_ok(rbuf, tot, 33));
        chk("all 3 pages oob match", pat_ok(rext, npg * OOB_SZ, 77));
    }

    /* S3: erase then read -> 0xFF */
    printf("== S3 erase then read ==\n");
    reset_shadow();
    {
        u8 *wbuf = lo_alloc(PAGE_SZ); pat_fill(wbuf, PAGE_SZ, 5);
        u32 lens1[1] = { PAGE_SZ };
        u32 *pp = mk_ppage(5, 10), *sg = mk_sg(wbuf, lens1, 1), out = 0;
        sh_w_pblk(pp, 1, &out, sg, 0);
        chk("1 page shadowed pre-erase", g_sh_count == 1);

        u32 *blk = (u32 *)lo_alloc(12); blk[0] = 0; blk[1] = 0; blk[2] = 5;
        chk("erase ret 0", sh_e_pblk(blk) == 0);
        chk("data tombstoned", g_sh_count == 0);
        chk("blk 5 marked erased", blk_erased(5));

        u8 *rbuf = lo_alloc(PAGE_SZ); memset(rbuf, 0, PAGE_SZ);
        u32 *pp2 = mk_ppage(5, 10), *sg2 = mk_sg(rbuf, lens1, 1), out2 = 0;
        chk("read erased ret 0", sh_r_pblk(pp2, 1, &out2, sg2, 0) == 0);
        chk("read served whole", g_tr[10] == 1);
        chk("erased page reads 0xFF", all_byte(rbuf, PAGE_SZ, 0xFF));
    }

    /* S4: partial read -> orig flash (0xAA) + overlay shadowed page only */
    printf("== S4 partial overlay ==\n");
    reset_shadow();
    {
        /* shadow only page 2 of a 4-page (0..3) range, pblk 9 */
        u8 *wbuf = lo_alloc(PAGE_SZ); pat_fill(wbuf, PAGE_SZ, 99);
        u32 lens1[1] = { PAGE_SZ };
        u32 *ppw = mk_ppage(9, 2), *sgw = mk_sg(wbuf, lens1, 1), outw = 0;
        sh_w_pblk(ppw, 1, &outw, sgw, 0);

        u32 npg = 4, tot = npg * PAGE_SZ;
        u8 *rbuf = lo_alloc(tot); memset(rbuf, 0, tot);
        u32 lensr[1] = { tot };
        u32 *ppr = mk_ppage(9, 0), *sgr = mk_sg(rbuf, lensr, 1), outr = 0;
        chk("read ret 0 (orig mock)", sh_r_pblk(ppr, npg, &outr, sgr, 0) == 0);
        chk("read fell through (tr11)", g_tr[11] == 1 && g_tr[10] == 0);
        chk("page0 = flash 0xAA", all_byte(rbuf + 0 * PAGE_SZ, PAGE_SZ, 0xAA));
        chk("page1 = flash 0xAA", all_byte(rbuf + 1 * PAGE_SZ, PAGE_SZ, 0xAA));
        chk("page2 = shadow overlay", pat_ok(rbuf + 2 * PAGE_SZ, PAGE_SZ, 99));
        chk("page3 = flash 0xAA", all_byte(rbuf + 3 * PAGE_SZ, PAGE_SZ, 0xAA));
    }

    /* S5: pblkgroup entry key extraction + high row value */
    printf("== S5 pblkgroup entry + key math ==\n");
    reset_shadow();
    {
        u8 *wbuf = lo_alloc(PAGE_SZ), *rbuf = lo_alloc(PAGE_SZ);
        pat_fill(wbuf, PAGE_SZ, 42); memset(rbuf, 0, PAGE_SZ);
        u32 lens1[1] = { PAGE_SZ };
        u32 *pgw = mk_pagegroup(0x3FF, 0x3F), *sgw = mk_sg(wbuf, lens1, 1), outw = 0, out2 = 7;
        chk("grp write ret 0", sh_w_grp(pgw, 1, &outw, sgw, 0, &out2) == 0);
        chk("grp write *out2=0", out2 == 0);
        chk("row 0x3FF<<6|0x3F present", sh_find(((0x3FFu << 6) | 0x3Fu), 0) < SH_N);

        g_orig_rd_grp = mock_orig_rd;
        u32 *pgr = mk_pagegroup(0x3FF, 0x3F), *sgr = mk_sg(rbuf, lens1, 1), outr = 0;
        chk("grp read ret 0", sh_r_grp(pgr, 1, &outr, sgr, 0) == 0);
        chk("grp read data match", pat_ok(rbuf, PAGE_SZ, 42));
    }

    /* S6: forced shadow-table overflow must fail CLOSED, not silently succeed (GAP D) */
    printf("== S6 forced overflow fail-closed (GAP D) ==\n");
    reset_shadow();
    {
        u32 i;
        /* fill every slot with a distinct row so sh_find(create=1) cannot place a new page */
        for (i = 0; i < SH_N; i++) { g_slot[i].state = ST_DATA; g_slot[i].row = 0x100000u + i; }
        g_sh_count = SH_N;
        u8 *wbuf = lo_alloc(PAGE_SZ);
        pat_fill(wbuf, PAGE_SZ, 33);
        u32 lens1[1] = { PAGE_SZ };
        u32 *pp = mk_ppage(7, 20), *sg = mk_sg(wbuf, lens1, 1), out = 0xdeadu;
        int r = sh_w_pblk(pp, 1, &out, sg, 0);
        chk("overflow write returns non-zero (fail-closed)", r == A5K_FTL_WRFAIL && r != 0);
        chk("g_overflow sticky set", g_overflow == 1);
        chk("overflow drop counted (tr12>=1)", g_tr[12] >= 1);
        chk("*out left untouched (not claimed success)", out == 0xdeadu);
        /* a subsequent write while the table is still full also fails closed */
        u32 *pp2 = mk_ppage(8, 21), *sg2 = mk_sg(wbuf, lens1, 1), out2 = 0xbeefu;
        chk("next write still fail-closed", sh_w_pblk(pp2, 1, &out2, sg2, 0) == A5K_FTL_WRFAIL);
    }

    /* S7: partial write AFTER erase -> unwritten pages must stay 0xFF, not stale flash (GAP C) */
    printf("== S7 partial-write-after-erase keeps 0xFF (GAP C) ==\n");
    reset_shadow();
    {
        u32 lens1[1] = { PAGE_SZ };
        u32 *eblk = (u32 *)lo_alloc(12); eblk[0] = 0; eblk[1] = 0; eblk[2] = 9;
        chk("erase blk9 ret 0", sh_e_pblk(eblk) == 0);
        chk("blk9 erased", blk_erased(9));
        /* write ONE page (20) of the just-erased block */
        u8 *wbuf = lo_alloc(PAGE_SZ); pat_fill(wbuf, PAGE_SZ, 77);
        u32 *ppw = mk_ppage(9, 20), *sgw = mk_sg(wbuf, lens1, 1), outw = 0;
        chk("write page20 ret 0", sh_w_pblk(ppw, 1, &outw, sgw, 0) == 0);
        chk("blk9 STILL erased after partial write (GAP C)", blk_erased(9));
        /* written page 20 -> shadow data */
        u8 *r20 = lo_alloc(PAGE_SZ); memset(r20, 0, PAGE_SZ);
        u32 *pp20 = mk_ppage(9, 20), *sg20 = mk_sg(r20, lens1, 1), o20 = 0;
        chk("read page20 ret 0", sh_r_pblk(pp20, 1, &o20, sg20, 0) == 0);
        chk("page20 = written data", pat_ok(r20, PAGE_SZ, 77));
        /* unwritten page 21 -> 0xFF, NOT stale flash 0xAA (the GAP C bug) */
        u8 *r21 = lo_alloc(PAGE_SZ); memset(r21, 0, PAGE_SZ);
        u32 *pp21 = mk_ppage(9, 21), *sg21 = mk_sg(r21, lens1, 1), o21 = 0;
        chk("read page21 ret 0", sh_r_pblk(pp21, 1, &o21, sg21, 0) == 0);
        chk("unwritten page21 = 0xFF (not stale flash 0xAA)", all_byte(r21, PAGE_SZ, 0xFF));
    }

#ifdef A5K_GUARD_SDBACK
    /* S8: GAP E SD write-back serialize/restore round-trip (pure host-logic half).
     * Proves the on-SD record format + dirty ring + CRC + restore path, which the
     * kernel-only flush-kthread/block-write will drive. */
    printf("== S8 SD-back serialize/restore round-trip (GAP E) ==\n");
    reset_shadow();
    {
        u32 npg = 3, tot = npg * PAGE_SZ, i;
        u8 *wbuf = lo_alloc(tot);
        pat_fill(wbuf, tot, 55);
        u32 lensw[1] = { tot };
        u32 *pp = mk_ppage(12, 30), *sg = mk_sg(wbuf, lensw, 1), out = 0;
        chk("write 3 pages ret 0", sh_w_pblk(pp, npg, &out, sg, 0) == 0);
        chk("shadow has 3 pages", g_sh_count == 3);
        chk("dirty ring has 3 entries",
            ((g_dr_head - g_dr_tail + SDB_RING_N) % SDB_RING_N) == 3);
        chk("no ring resync", g_dr_resync == 0);

        /* drain the ring -> records, deduped by slot row */
        static u8 recs[8][SDB_REC_SZ];
        u32 nrec = 0;
        while (!sdb_ring_empty() && nrec < 8) {
            u32 s = sdb_ring_pop(), dup = 0, r;
            for (r = 0; r < nrec; r++) if (r32(recs[r] + 4) == g_slot[s].row) dup = 1;
            if (!dup && sdb_ser(s, recs[nrec])) nrec++;
        }
        chk("serialized 3 unique records", nrec == 3);
        chk("record0 magic ok", r32(recs[0]) == SDB_MAGIC);
        chk("record0 state=ST_DATA", r32(recs[0] + 8) == ST_DATA);
        chk("record size sector-aligned", (SDB_REC_SZ % 512u) == 0);

        /* wipe the whole table (simulate a fresh insmod with empty RAM shadow) */
        for (i = 0; i < SH_N; i++) g_slot[i].state = ST_EMPTY;
        g_sh_count = 0;
        chk("table empty after wipe", sh_find((12u << 6) | 30u, 0) == SH_N);

        /* restore every record */
        for (i = 0; i < nrec; i++) chk("deser applied", sdb_deser(recs[i]) == 1);
        chk("3 slots restored", g_sdb_restored == 3 && g_sh_count == 3);

        /* read back pages 30..32 -> must equal the original pattern */
        u8 *rbuf = lo_alloc(tot); memset(rbuf, 0, tot);
        u32 lensr[1] = { tot };
        u32 *pp2 = mk_ppage(12, 30), *sg2 = mk_sg(rbuf, lensr, 1), out2 = 0;
        chk("read restored ret 0", sh_r_pblk(pp2, npg, &out2, sg2, 0) == 0);
        chk("restored data matches original", pat_ok(rbuf, tot, 55));

        /* corruption rejection: flip one data byte -> crc mismatch -> rejected */
        {
            u32 bad0 = g_sdb_badrec;
            recs[0][SDB_HDR + 100] ^= 0xFF;
            chk("corrupted record rejected (crc)",
                sdb_deser(recs[0]) == 0 && g_sdb_badrec == bad0 + 1);
            recs[0][SDB_HDR + 100] ^= 0xFF;   /* restore for cleanliness */
        }
        /* bad magic rejected */
        {
            u32 bad0 = g_sdb_badrec;
            w32(recs[1], 0xDEADBEEFu);
            chk("bad-magic record rejected",
                sdb_deser(recs[1]) == 0 && g_sdb_badrec == bad0 + 1);
        }
    }

    /* S9: TOMB record restore removes a present row (delete persistence) */
    printf("== S9 SD-back tombstone restore (GAP E) ==\n");
    reset_shadow();
    {
        u8 *wb = lo_alloc(PAGE_SZ); pat_fill(wb, PAGE_SZ, 9);
        u32 lens1[1] = { PAGE_SZ };
        u32 *ppx = mk_ppage(13, 5), *sgx = mk_sg(wb, lens1, 1), ox = 0;
        sh_w_pblk(ppx, 1, &ox, sgx, 0);
        chk("row present pre-tomb", sh_find((13u << 6) | 5u, 0) < SH_N);

        u8 trec[SDB_REC_SZ];
        memset(trec, 0, SDB_REC_SZ);
        w32(trec + 0, SDB_MAGIC);
        w32(trec + 4, (13u << 6) | 5u);
        w32(trec + 8, ST_TOMB);
        w32(trec + 12, sdb_crc32(trec + SDB_HDR, ENT_SZ));
        chk("tomb record applied", sdb_deser(trec) == 1);
        chk("row removed by tomb restore", sh_find((13u << 6) | 5u, 0) == SH_N);
    }
    /* S10: flush-drain -> mock SD -> wipe -> restore-all round-trip + resync path */
    printf("== S10 SD-back flush/restore engine (GAP E kernel-logic half) ==\n");
    g_mock_sd = malloc((size_t)SH_N * SDB_REC_SZ);
    if (!g_mock_sd) { fprintf(stderr, "mock_sd malloc\n"); return 2; }
    memset(g_mock_sd, 0, (size_t)SH_N * SDB_REC_SZ);   /* all-empty records */
    g_sdb_sink = mock_sink; g_sdb_src = mock_src;
    reset_shadow();
    g_mock_writes = 0;
    {
        u32 npg = 4, tot = npg * PAGE_SZ, i;
        u8 *wbuf = lo_alloc(tot); pat_fill(wbuf, tot, 88);
        u32 lensw[1] = { tot };
        u32 *pp = mk_ppage(20, 40), *sg = mk_sg(wbuf, lensw, 1), out = 0;
        sh_w_pblk(pp, npg, &out, sg, 0);
        chk("4 pages written+dirty", g_sh_count == 4 &&
            ((g_dr_head - g_dr_tail + SDB_RING_N) % SDB_RING_N) == 4);

        sdb_flush_drain();
        chk("drain synced 4 records", g_sdb_synced == 4 && g_mock_writes == 4);
        chk("ring emptied by drain", g_dr_head == g_dr_tail);

        /* wipe RAM shadow, restore from mock SD */
        for (i = 0; i < SH_N; i++) g_slot[i].state = ST_EMPTY;
        g_sh_count = 0; g_sdb_restored = 0;
        chk("table empty pre-restore", g_sh_count == 0);
        u32 nr = sdb_restore_all();
        chk("restore applied 4 (skipped empty slots)", nr == 4 && g_sh_count == 4);

        u8 *rbuf = lo_alloc(tot); memset(rbuf, 0, tot);
        u32 lensr[1] = { tot };
        u32 *pp2 = mk_ppage(20, 40), *sg2 = mk_sg(rbuf, lensr, 1), o2 = 0;
        chk("read restored ret 0", sh_r_pblk(pp2, npg, &o2, sg2, 0) == 0);
        chk("restored data == original", pat_ok(rbuf, tot, 88));
    }

    /* S10b: ring-overflow resync falls back to a full-slot walk */
    printf("== S10b resync full-walk fallback (GAP E) ==\n");
    memset(g_mock_sd, 0, (size_t)SH_N * SDB_REC_SZ);
    reset_shadow();
    g_mock_writes = 0;
    {
        /* seed 3 slots directly, then force resync (as if the ring overflowed) */
        u8 *wbuf = lo_alloc(PAGE_SZ); pat_fill(wbuf, PAGE_SZ, 7);
        u32 lens1[1] = { PAGE_SZ };
        u32 blks[3] = { 30, 31, 32 }, k;
        for (k = 0; k < 3; k++) {
            u32 *pp = mk_ppage(blks[k], 1), *sg = mk_sg(wbuf, lens1, 1), o = 0;
            sh_w_pblk(pp, 1, &o, sg, 0);
        }
        g_dr_resync = 1;                 /* simulate overflow: ring indices now untrusted */
        g_sdb_synced = 0; g_mock_writes = 0;
        sdb_flush_drain();
        chk("resync cleared", g_dr_resync == 0);
        chk("full-walk synced all 3 non-empty slots", g_sdb_synced == 3 && g_mock_writes == 3);
    }
    free(g_mock_sd); g_mock_sd = 0; g_sdb_sink = 0; g_sdb_src = 0;
#endif /* A5K_GUARD_SDBACK */

    printf("\n%s (fails=%d)\n", g_fail ? "SOME TESTS FAILED" : "ALL TESTS PASSED", g_fail);
    return g_fail ? 1 : 0;
}
