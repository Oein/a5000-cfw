/* test_sa_procmodel — headless self-test pinning each recovered formula to a
 * hand-derived expected value (docs/RE/imaging/0011).  No QEMU / no display:
 *   cc -O2 -Wall -o test sa_procmodel.c test_sa_procmodel.c && ./test
 */
#include "sa_procmodel.h"
#include <stdio.h>
#include <inttypes.h>

static int fails = 0, total = 0;
#define CK(expr, got, want) do {                                            \
    long long g = (long long)(got), w = (long long)(want); total++;         \
    if (g != w) { fails++;                                                  \
        printf("FAIL %-28s got=%lld want=%lld\n", expr, g, w);              \
    } else printf("ok   %-28s = %lld\n", expr, g);                          \
} while (0)

int main(void)
{
    /* 1. round_div: round half away from zero, div-0 guard */
    CK("round_div(10,3)",  sa_round_div(10,3),  3);
    CK("round_div(11,3)",  sa_round_div(11,3),  4);
    CK("round_div(10,4)",  sa_round_div(10,4),  3);   /* 2.5 -> 3 */
    CK("round_div(-10,3)", sa_round_div(-10,3), -3);
    CK("round_div(10,-4)", sa_round_div(10,-4), -3);  /* -2.5 -> -3 */
    CK("round_div(5,0)",   sa_round_div(5,0),   0);

    /* 2. interpolation (ascending knots, clamped ends) */
    {
        int32_t xs2[] = {0,100}, ys2[] = {0,1000};
        CK("interp@50",  sa_interp(xs2,ys2,2,50),  500);
        CK("interp@25",  sa_interp(xs2,ys2,2,25),  250);
        CK("interp@-5",  sa_interp(xs2,ys2,2,-5),  0);    /* clamp low */
        CK("interp@200", sa_interp(xs2,ys2,2,200), 1000); /* clamp high */
        int32_t xs3[] = {0,100,200}, ys3[] = {0,1000,1200};
        CK("interp3@150", sa_interp(xs3,ys3,3,150), 1100);
    }

    /* 3. lens-shading gain = round(interp*base/255) */
    CK("lensshd(200,255)", sa_lensshd_gain(200,255), 200);
    CK("lensshd(128,255)", sa_lensshd_gain(128,255), 128);
    CK("lensshd(200,128)", sa_lensshd_gain(200,128), 100);

    /* 4. WB gain curve = base + (f*(tgt-base))>>4, f in [-16,16] */
    CK("wbcurve f=16",  sa_wb_gain_curve(100,200,16),  200);
    CK("wbcurve f=0",   sa_wb_gain_curve(100,200,0),   100);
    CK("wbcurve f=8",   sa_wb_gain_curve(100,200,8),   150);
    CK("wbcurve f=-16", sa_wb_gain_curve(100,200,-16), 0);
    CK("wbcurve clampN",sa_wb_gain_curve(100,200,32),  200); /* clamp 32->16 */

    /* 5. WB rate-base = clamp(base*dg*uwb >>16) to depth */
    CK("rate 1.0x d8",  sa_wb_rate_base(100,256,256,8),   100);
    CK("rate sat d8",   sa_wb_rate_base(200,512,256,8),   255);  /* 400 -> 0xFF */
    CK("rate 2x d11",   sa_wb_rate_base(200,512,256,11),  400);
    CK("rate uwb2x d11",sa_wb_rate_base(100,256,512,11),  200);

    /* 6. mini-float decode: lin = (1<<e)*(m+256) */
    CK("mf 0x0000", (long long)sa_minifloat_decode(0x0000), 256);
    CK("mf 0x0100", (long long)sa_minifloat_decode(0x0100), 512);
    CK("mf 0x01FF", (long long)sa_minifloat_decode(0x01FF), 1022);
    CK("mf 0x0800", (long long)sa_minifloat_decode(0x0800), 65536);

    /* 7. DCV 2x2 tilt (Q14): H pair >>1, V pair not */
    {
        int32_t P[4] = {16384,16384,16384,16384}, Q[4] = {0,0,0,0};
        int16_t o[4];
        sa_dcv_tilt(P,Q,1,o);
        CK("dcv_tilt[0]", o[0], 1);
        CK("dcv_tilt[1]", o[1], 1);
        CK("dcv_tilt[2]", o[2], 2);
        CK("dcv_tilt[3]", o[3], 2);
    }

    /* 8. lens-mount shading scale = round(v*mult*0.9) << exp */
    CK("lensmount(100,6,0)", sa_lensmount_shd_scale(100,6,0), 541);
    CK("lensmount(100,9,1)", sa_lensmount_shd_scale(100,9,1), 1622);
    CK("lensmount(10,7,0)",  sa_lensmount_shd_scale(10,7,0),  64);

    /* 9. AE least-squares exposure step (docs/RE/imaging/0009 §1.5):
     * x={0,2,4,6} mean 3, y={12,8,4,0} mean 6 (perfect line y=12-2x).
     * Sxx = 9+1+1+9 = 20; Sxy = 6*-3 + 2*-1 + -2*1 + -6*3 = -40.
     * slope = -Sxy/Sxx = 40/20 = 2.0; out = (short)(2.0*1000) = 2000. */
    {
        int32_t x[4] = {0,2,4,6}, y[4] = {12,8,4,0};
        CK("ae_step(line -2)", sa_ae_exposure_step(x,y,4), 2000);
        /* flat response -> slope 0 -> step 0 */
        int32_t xf[3] = {0,1,2}, yf[3] = {5,5,5};
        CK("ae_step(flat)",    sa_ae_exposure_step(xf,yf,3), 0);
        /* degenerate (all x equal, Sxx=0) -> 0 */
        int32_t xd[3] = {4,4,4}, yd[3] = {1,2,3};
        CK("ae_step(Sxx=0)",   sa_ae_exposure_step(xd,yd,3), 0);
    }

    /* 10. DCV section-3 deconvolution blend (docs/RE/imaging/0011 §6.2).
     * cal pairs {3,4, 5,2, 1,1, 2,2} -> Sk={7,7,2,4}, CS=20.
     * base pairs {10,10, 20,0, 6,6, 8,8} -> base_sum={20,20,12,16}. */
    {
        int32_t cal[8]  = {3,4, 5,2, 1,1, 2,2};
        int32_t base[8] = {10,10, 20,0, 6,6, 8,8};
        int32_t o[8];
        /* plane 1 (iVar3=2), cal_target=10 -> S=20, T=40 != CS=20.
         * dev={13,13,18,16}; out=rhu(sum/dev)={ (20+6)/13=2, 2, (12+9)/18=1, (16+8)/16=1 } */
        sa_dcv_decon_coeffs(1, 10, cal, base, o);
        CK("dcv_decon p1 k0", o[0], 2);
        CK("dcv_decon p1 k1", o[2], 2);
        CK("dcv_decon p1 k2", o[4], 1);
        CK("dcv_decon p1 k3", o[6], 1);
        CK("dcv_decon p1 pair", o[1], o[0]);     /* both coeffs of a pair equal */
        /* plane 0 (iVar3=1, >>1), cal_target=10 -> S=10. dev={3,3,8,6};
         * out=rhu={ (20+1)/3=7, 7, (12+4)/8=2, (16+3)/6=3 } then >>1 -> {3,3,1,1} */
        sa_dcv_decon_coeffs(0, 10, cal, base, o);
        CK("dcv_decon p0 k0>>1", o[0], 3);
        CK("dcv_decon p0 k2>>1", o[4], 1);
        CK("dcv_decon p0 k3>>1", o[6], 1);
        /* balanced guard: cal_target=5 -> T=20==CS=20 -> all zero */
        sa_dcv_decon_coeffs(1, 5, cal, base, o);
        CK("dcv_decon balanced", o[0] | o[3] | o[7], 0);
    }

    /* 11. ZDL detail selector: ref=(weight*Sum)>>8, nearest profile elem, LUT.
     * profile={10,20,30,40,50,60} Sum=210, lut={100..105}. */
    {
        int32_t prof[6] = {10,20,30,40,50,60};
        int32_t lut[6]  = {100,101,102,103,104,105};
        /* weight=0 -> default 5: ref=(5*210)>>8=4 -> nearest is 10(i0) -> lut[0]=100 */
        CK("zdl w=0(def5)", sa_zdl_detail_select(prof,6,0,lut),  100);
        /* weight=32: ref=(32*210)>>8=26 -> nearest 30(i2) -> lut[2]=102 */
        CK("zdl w=32",      sa_zdl_detail_select(prof,6,32,lut), 102);
        /* weight=64: ref=(64*210)>>8=52 -> nearest 50(i4) -> lut[4]=104 */
        CK("zdl w=64",      sa_zdl_detail_select(prof,6,64,lut), 104);
    }

    printf("\n%d/%d passed, %d failed\n", total - fails, total, fails);
    return fails ? 1 : 0;
}
