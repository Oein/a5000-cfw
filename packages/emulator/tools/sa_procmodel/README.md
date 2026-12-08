# sa_procmodel — recovered av-cam processing formulas (reference model)

A standalone, headless-testable C implementation of the av-cam **ARM-side parameter
computations** reverse-engineered in `docs/RE/imaging/0011`. These are the deterministic
integer/fixed-point formulas the camera app runs *before* handing a parameter block to
the engine — pure math, no DSP microcode, so they are exactly re-implementable. This is
the "compute model" the emulator SA device (`qemu-overlay/hw/misc/cxd90014_sa.c`) defers
to: that device observes/decodes the request block; this module turns the recovered
formulas into runnable, verified code.

## Build & test (no QEMU, no display)
```
make            # builds sa_test and runs it
# or:  cc -O2 -Wall -o sa_test sa_procmodel.c test_sa_procmodel.c && ./sa_test
```
`test_sa_procmodel.c` pins every formula to a hand-derived expected value (37 checks).
A change that diverges from the documented formula fails the build.

## Formulas (each cites its recovered av-cam symbol)
| function | av-cam source | what |
|---|---|---|
| `sa_round_div` | `FUN_4355c620` | signed rounded divide, div-0 guard |
| `sa_interp` | `FUN_43a81b2c`/`b3c`/`4381d7dc` | piecewise-linear interpolation |
| `sa_lensshd_gain` | `SHD::CalcLensShdGainAdj` @0x4387d9b4 | lens-shading gain |
| `sa_wb_gain_curve` | `SHD::CalcLensShdGainToy` @0x4387b468 | WB/shading gradient curve |
| `sa_wb_rate_base` | `SHD::CalcRateBase` @0x4387c298 | WB gain apply + saturation |
| `sa_minifloat_decode` | `FUN_43825b1c` kernel B | 8e/8m mini-float decode |
| `sa_dcv_tilt` | `FUN_43825b1c` kernel A | 2×2 directional-gradient tilt (Q14) |
| `sa_lensmount_shd_scale` | `SHD::job_LensMountSHD_GainCalc` @0x4387abc8 | lens-mount shading scale (v·mult·0.9·2^e) |
| `sa_ae_exposure_step` | AE float path @0x4372a38c | least-squares exposure-response fit: step = (short)(−Sxy/Sxx · 1000) |

## Scope / honesty
This verifies the model matches the **documented formula** (a regression guard), not yet
the **real device** — bit-exact device parity is the separate M5 task that needs
hardware captures (a decoded request block + the param values the real ARM produced).
When those captures exist, add them as fixtures here; the functions are already in the
device's exact arithmetic.
