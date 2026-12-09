/* sa_procmodel.c — see sa_procmodel.h.  Formulas from docs/RE/imaging/0011. */
#include "sa_procmodel.h"

int32_t sa_round_div(int32_t a, int32_t b)
{
    if (b == 0) {
        return 0;                       /* div-by-0 guard (recovered behaviour) */
    }
    /* power-of-2 fast path kept semantically identical to generic path */
    int32_t n = a, d = b;
    int neg = 0;
    if (d < 0) { d = -d; n = -n; }      /* make denominator positive */
    if (n < 0) { neg = 1; n = -n; }
    int32_t q = (n + d / 2) / d;        /* round half away from zero */
    return neg ? -q : q;
}

int32_t sa_interp(const int32_t *xs, const int32_t *ys, int n, int32_t x)
{
    if (n <= 0) return 0;
    if (x <= xs[0]) return ys[0];
    if (x >= xs[n - 1]) return ys[n - 1];
    int i = 0;
    while (i < n - 1 && x > xs[i + 1]) i++;   /* bracket [xs[i], xs[i+1]] */
    int32_t x_lo = xs[i], x_hi = xs[i + 1];
    int32_t y_lo = ys[i], y_hi = ys[i + 1];
    if (x_hi == x_lo) return y_lo;
    return y_lo + sa_round_div((x - x_lo) * (y_hi - y_lo), (x_hi - x_lo));
}

int32_t sa_lensshd_gain(int32_t interp_val, int32_t base_ch)
{
    return sa_round_div(interp_val * base_ch, 255);
}

int32_t sa_wb_gain_curve(int32_t base, int32_t tgt, int32_t f)
{
    if (f > 16)  f = 16;
    if (f < -16) f = -16;
    return base + ((f * (tgt - base)) >> 4);
}

uint32_t sa_wb_rate_base(uint32_t base, uint32_t digital_gain_q8,
                         uint32_t user_wb_gain_q8, int depth_bits)
{
    /* two Q8 gains -> >>16 total; clamp to depth */
    uint64_t v = (uint64_t)base * digital_gain_q8 * user_wb_gain_q8;
    v >>= 16;
    uint32_t max = (depth_bits >= 11) ? 0x7FFu : 0xFFu;
    if (v > max) v = max;
    return (uint32_t)v;
}

uint64_t sa_minifloat_decode(uint16_t v)
{
    uint32_t e = (uint32_t)((v >> 8) & 0xff);
    uint32_t m = (uint32_t)(v & 0xff) + 0x100;    /* mantissa in [256,511] */
    return ((uint64_t)1u << e) * m;
}

int32_t sa_zdl_detail_select(const int32_t *profile, int n, int32_t weight,
                             const int32_t *lut)
{
    if (n <= 0) {
        return 0;
    }
    if (weight == 0) {
        weight = 5;                         /* ctx[0x60]==0 -> default 5 */
    }
    int32_t sum = 0;
    for (int i = 0; i < n; i++) {
        sum += profile[i];
    }
    int32_t ref = (weight * sum) >> 8;      /* scaled mean */
    int best = 0;
    int32_t bestd = profile[0] - ref;
    if (bestd < 0) bestd = -bestd;
    for (int i = 1; i < n; i++) {           /* argmin |profile[i]-ref|, first on tie */
        int32_t d = profile[i] - ref;
        if (d < 0) d = -d;
        if (d < bestd) { bestd = d; best = i; }
    }
    return lut[best];
}

/* round-half-up unsigned divide of FUN_4355c3a8: num/den with +（den>>1) rounding,
 * den==0 -> 0 (the recovered null-store abort modelled as a no-deconvolution 0). */
static int32_t dcv_rhu_div(int32_t num, int32_t den)
{
    if (den == 0) {
        return 0;
    }
    return (num + (den >> 1)) / den;
}

void sa_dcv_decon_coeffs(int plane, int32_t cal_target,
                         const int32_t cal[8], const int32_t base[8],
                         int32_t out[8])
{
    int32_t Sk[4], CS = 0;
    for (int k = 0; k < 4; k++) {
        Sk[k] = cal[2 * k] + cal[2 * k + 1];
        CS += Sk[k];
    }
    int32_t T = cal_target << 2;
    if (T == CS) {                          /* balanced -> no deconvolution */
        for (int i = 0; i < 8; i++) out[i] = 0;
        return;
    }
    int32_t iVar3 = (plane == 0) ? 1 : 2;
    int32_t S = iVar3 * cal_target;         /* = iVar3*(T>>2) */
    for (int k = 0; k < 4; k++) {
        int32_t dev = S - Sk[k];
        int32_t num = base[2 * k] + base[2 * k + 1];
        int32_t ok = (dev == 0) ? 0 : dcv_rhu_div(num, dev);
        out[2 * k] = out[2 * k + 1] = ok;
    }
    if (plane == 0) {                       /* R plane: halve every coeff */
        for (int i = 0; i < 8; i++) out[i] >>= 1;
    }
}

int32_t sa_lensmount_shd_scale(int32_t v, int mount_mult, int exp2)
{
    int32_t x = v * mount_mult;                 /* mount-class multiplier ×6/7/9 */
    x = sa_round_div(x * 9 + 5, 10);            /* ×0.9, recovered rounded form  */
    if (exp2 > 0) x <<= exp2;                   /* ×2^exp power-of-2 range         */
    return x;
}

void sa_dcv_tilt(const int32_t P[4], const int32_t Q[4], int32_t g, int16_t out[4])
{
    int32_t d0 = (((P[1] + P[0]) - Q[1] - Q[0]) * g) >> 1;  /* top-pair   H */
    int32_t d1 = (((P[3] + P[2]) - Q[2] - Q[3]) * g) >> 1;  /* bot-pair   H */
    int32_t d2 =  ((P[2] + P[0]) - Q[2] - Q[0]) * g;        /* left-pair  V */
    int32_t d3 =  ((P[3] + P[1]) - Q[1] - Q[3]) * g;        /* right-pair V */
    int32_t acc[4] = { d0, d1, d2, d3 };
    for (int k = 0; k < 4; k++) {
        out[k] = (int16_t)(acc[k] >> 14);   /* Q14 -> integer */
    }
}

/* AE float path @0x4372a38c — least-squares response fit (docs/RE/imaging/0009 §1.5).
 * Sxy is accumulated as int (firmware stores iVar12 as int each step); Sxx as double
 * (firmware keeps it in a float via an unsigned round-trip).  Means use the same rounded
 * divide as the firmware (FUN_4355c620 == sa_round_div). */
int32_t sa_ae_exposure_step(const int32_t *x, const int32_t *y, int n)
{
    if (n <= 0) return 0;
    int32_t sx = 0, sy = 0;
    for (int i = 0; i < n; i++) { sx += x[i]; sy += y[i]; }
    int32_t mx = sa_round_div(sx, n);
    int32_t my = sa_round_div(sy, n);
    double  Sxx = 0.0;
    int32_t Sxy = 0;                       /* int accumulator, matches iVar12 */
    for (int i = 0; i < n; i++) {
        double dx = (double)(x[i] - mx);
        Sxx += dx * dx;
        Sxy  = (int32_t)((double)Sxy + (double)(y[i] - my) * dx);
    }
    if (Sxx == 0.0) return 0;
    double slope = -(double)Sxy / Sxx;     /* -Sxy / Sxx */
    return (int32_t)(int16_t)(int)(slope * 1000.0);   /* K = 1000.0f */
}
