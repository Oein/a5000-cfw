#ifndef HW_MISC_A5K_CAPTURE_H
#define HW_MISC_A5K_CAPTURE_H

/* Synthetic still scene sampled on the JPEG MCU grid, centered at gray 128. */
static inline int a5k_capture_luma_offset(unsigned x, unsigned y,
                                          unsigned columns)
{
    int ramp = (int)(160 * x / (columns > 1 ? columns - 1 : 1));
    int checker = ((x / 4 + y / 4) & 1) ? 24 : -24;

    return ramp - 80 + checker;
}

#endif
