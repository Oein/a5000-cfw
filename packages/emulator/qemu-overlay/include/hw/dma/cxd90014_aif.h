#ifndef HW_DMA_CXD90014_AIF_H
#define HW_DMA_CXD90014_AIF_H

#include "hw/qdev-core.h"

typedef struct CxdAifScene {
    const uint8_t *pixels;
    unsigned width, height, components;
} CxdAifScene;

/* Borrow the still-scene pixels configured on the AIF device. */
bool cxd_aif_still_scene(DeviceState *dev, CxdAifScene *scene);
/* The last still that the development pipeline fed to the encoder. */
bool cxd_aif_pipeline_still(DeviceState *dev, CxdAifScene *scene);
bool cxd_aif_sweep_rgb(DeviceState *dev);
/* Luma of the live-view scene at (x, y) of a w x h grid; mid-grey without a scene. */
uint8_t cxd_aif_lv_luma(DeviceState *dev, unsigned x, unsigned y,
                        unsigned w, unsigned h);

#endif
