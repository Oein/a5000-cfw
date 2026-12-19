/* CXD90014 OPD metering block: flash prefire input. */
#ifndef HW_MISC_CXD90014_OPD_H
#define HW_MISC_CXD90014_OPD_H

/* The next still metering pass sees prefire light of output code @code. */
void cxd_opd_prefire(DeviceState *dev, uint8_t code);

#endif
