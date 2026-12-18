#ifndef HW_DMA_CXD90014_AIF_H
#define HW_DMA_CXD90014_AIF_H

#include "hw/qdev-core.h"

typedef struct CxdAifScene {
    const uint8_t *pixels;
    unsigned width, height, components;
} CxdAifScene;

/* Borrow the still-scene pixels configured on the AIF device. */
bool cxd_aif_still_scene(DeviceState *dev, CxdAifScene *scene);
bool cxd_aif_sweep_rgb(DeviceState *dev);

#endif
