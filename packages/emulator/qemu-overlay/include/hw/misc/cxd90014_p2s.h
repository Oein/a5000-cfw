#ifndef HW_MISC_CXD90014_P2S_H
#define HW_MISC_CXD90014_P2S_H

#include "hw/qdev-core.h"

/* Sensor exposure last sent over the serialiser: time x gain, 1.0 = 1/30 s at unity gain. */
double cxd_p2s_exposure(DeviceState *dev);

#endif
