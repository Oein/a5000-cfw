/* sa_procmodel — reference implementations of the av-cam ARM-side processing
 * formulas recovered by RE (docs/RE/imaging/0011).  These are the *parameter*
 * computations the ARM performs before handing a param block to the engine; they
 * are pure integer/fixed-point math (no DSP microcode) and therefore exactly
 * re-implementable.  This module is the "compute model" the emulator SA device
 * (hw/misc/cxd90014_sa.c) defers to.  Header-only is avoided so a unit test can
 * link it headless (no QEMU, no display).
 *
 * Provenance: every function cites the recovered av-cam symbol/address.  The
 * self-test (test_sa_procmodel.c) pins each to hand-derived expected values so a
 * future change that diverges from the documented formula fails loudly.  NOTE:
 * this verifies the model matches the *documented formula*, not (yet) the real
 * device — device parity is the separate M5 task that needs hardware.
 */
#ifndef SA_PROCMODEL_H
#define SA_PROCMODEL_H
#include <stdint.h>

/* FUN_4355c620: signed rounded divide round(a/b), div-by-0 -> 0,
 * power-of-2 denominator fast path. */
int32_t sa_round_div(int32_t a, int32_t b);

/* Piecewise-linear interpolation primitive (FUN_43a81b2c/b3c/4381d7dc):
 * locate the bracket [x_lo,x_hi] around x in xs[0..n-1] (ascending) and return
 * y_lo + round_div((x-x_lo)*(y_hi-y_lo), (x_hi-x_lo)); clamps to the ends. */
int32_t sa_interp(const int32_t *xs, const int32_t *ys, int n, int32_t x);

/* SHD::CalcLensShdGainAdj @0x4387d9b4: per-channel lens-shading gain
 * gain = round(interp_val * base / 255). */
int32_t sa_lensshd_gain(int32_t interp_val, int32_t base_ch);

/* SHD::CalcLensShdGainToy @0x4387b468 (mode-2 variant):
 * out = base + (f*(tgt-base))>>4, with f clamped to [-16,16]. */
int32_t sa_wb_gain_curve(int32_t base, int32_t tgt, int32_t f);

/* SHD::CalcRateBase @0x4387c298: white-balance gain apply with saturation.
 * out = clamp( base * digital_gain * user_wb_gain >> shift ) to depth bits
 * (depth 8 -> 0xFF, depth 11 -> 0x7FF). digital_gain/user_wb_gain are Q8. */
uint32_t sa_wb_rate_base(uint32_t base, uint32_t digital_gain_q8,
                         uint32_t user_wb_gain_q8, int depth_bits);

/* FUN_43825b1c kernel B: custom mini-float decode, 8-bit exponent / 8-bit
 * mantissa: lin = (1<<e) * (m+256), e=(v>>8)&0xff, m=v&0xff. */
uint64_t sa_minifloat_decode(uint16_t v);

/* FUN_43825b1c kernel A: 2x2 directional-gradient tilt, Q14.
 * P[4],Q[4] per-region arrays, gain g; writes 4 signed outputs out[4]. */
void sa_dcv_tilt(const int32_t P[4], const int32_t Q[4], int32_t g, int16_t out[4]);

/* ZDL::job_YC_CalcParam detail/sharpening selector (FUN_43a67a0e, tier-B fully
 * recovered) @docs/RE/imaging/0011 (ZDL core).  For an n-element response profile,
 * pick the element nearest the weighted mean, then index a parameter LUT:
 *   ref = (weight * Σprofile) >> 8     (weight = ctx[0x60]; weight==0 -> default 5)
 *   idx = argmin_i |profile[i] - ref|  (i in 0..n-1, first index on tie)
 *   out = lut[idx]
 * The stock code runs this independently per profile bank.  Returns lut[idx]. */
int32_t sa_zdl_detail_select(const int32_t *profile, int n, int32_t weight,
                             const int32_t *lut);

/* DCV::job_YC_CalcParam section-3 deconvolution blend (FUN_43827174, the
 * param_2==1 per-plane path) @docs/RE/imaging/0011 §6.2.  For Bayer plane 0..3,
 * redistribute each of four sub-regions' base-coefficient sum inversely to how far
 * the per-plane target exceeds that region's calibration sum (the iris->
 * deconvolution-strength kernel):
 *   Sk = cal[2k]+cal[2k+1] (k=0..3);  CS = ΣSk;  T = cal_target<<2
 *   balanced guard: if T==CS -> all 8 out = 0 (no deconvolution)
 *   iVar3 = (plane==0)?1:2;  S = iVar3*cal_target  (= iVar3*(T>>2))
 *   dev_k = S - Sk;  out_k = (dev_k==0)?0 : round_half_up((base[2k]+base[2k+1]) / dev_k)
 *   both coeffs of pair k = out_k; for plane 0 every coeff is then >>1.
 * round_half_up is FUN_4355c3a8's (num + (dev>>1))/dev with dev==0 guarded to 0
 * (the divide shared with the Gate-3 OPD divide).  cal[] and base[] are 8 words
 * (four pairs); out[] receives 8 words.  NOTE: the recovered regime keeps dev>=0
 * (target >= region sum); the HW divide is unsigned there. */
void sa_dcv_decon_coeffs(int plane, int32_t cal_target,
                         const int32_t cal[8], const int32_t base[8],
                         int32_t out[8]);

/* SHD::job_LensMountSHD_GainCalc @0x4387abc8 — lens-mount shading scale (scalar
 * part, before the 64-pt Q14 curve): v * mount_mult(6|7|9) * 0.9 * 2^exp.
 * The 0.9 uses the recovered rounded form round_div(x*9+5,10). */
int32_t sa_lensmount_shd_scale(int32_t v, int mount_mult, int exp2);

/* AE float path @0x4372a38c: least-squares fit of the swept exposure response.
 * Given n samples (x=control/iris position, y=measured luma):
 *   mean_x = round_div(Sum x, n), mean_y = round_div(Sum y, n)   (FUN_4355c620)
 *   Sxx = Sum (x-mean_x)^2,  Sxy = Sum (y-mean_y)(x-mean_x)
 *   slope = -Sxy / Sxx
 *   return (int16_t)(slope * 1000.0f)   (K = fRam4372a89c = 1000.0, exposure step).
 * Sxx==0 (degenerate sweep) -> 0.  docs/RE/imaging/0009 §1.5. */
int32_t sa_ae_exposure_step(const int32_t *x, const int32_t *y, int n);

#endif
