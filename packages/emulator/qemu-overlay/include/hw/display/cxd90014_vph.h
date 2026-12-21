/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef HW_DISPLAY_CXD90014_VPH_H
#define HW_DISPLAY_CXD90014_VPH_H

#include "hw/qdev-core.h"

/* Wire the panel to the RC producer of synthetic Auto Review surfaces. */
void cxd_vph_set_review_aif(DeviceState *dev, DeviceState *rc);

#endif
