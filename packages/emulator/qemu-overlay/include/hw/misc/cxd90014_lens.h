#ifndef HW_MISC_CXD90014_LENS_H
#define HW_MISC_CXD90014_LENS_H

#include "hw/qdev-core.h"

/* Light through the iris relative to the wide-open stop; 1.0 without iris data. */
double a5k_lens_transmission(DeviceState *dev);
/* Contrast 0..1 of a subject whose sharp focus position is @subject. */
double a5k_lens_contrast(DeviceState *dev, uint16_t subject);

#endif
