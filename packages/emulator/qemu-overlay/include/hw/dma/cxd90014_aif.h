#ifndef HW_DMA_CXD90014_AIF_H
#define HW_DMA_CXD90014_AIF_H

#include "hw/qdev-core.h"

typedef struct CxdAifScene {
    const uint8_t *pixels;
    unsigned width, height, components;
} CxdAifScene;

/* Observed nonflash Sony Tv codes in the S20 still and HDR traces. */
#define CXD_AIF_RAW_TV_MIN 0x1855
#define CXD_AIF_RAW_TV_MAX 0x1ae4

/* Set the CA Tv code for the next synthetic still RAW frame, or clear it. */
void cxd_aif_raw_exposure_end(DeviceState *dev, uint16_t code);
/*
 * Main flash light for the next synthetic still RAW frame, as a multiple of
 * the scene's own signal at the fixture exposure (0 = no flash).
 */
void cxd_aif_raw_flash(DeviceState *dev, double gain);

/* Borrow the still-scene pixels configured on the AIF device. */
bool cxd_aif_still_scene(DeviceState *dev, CxdAifScene *scene);
/* Borrow the validated still-scene pixels for one-shot review output. */
void cxd_aif_set_review_scene(DeviceState *dev, const CxdAifScene *scene);
/* An enabled panel ch51 start with a verified review/live descriptor. */
void cxd_aif_review_panel_start(DeviceState *dev, uint32_t pa, uint32_t rows);
void cxd_aif_review_panel_stop(DeviceState *dev);

/* Map a centered crop in the sensor grid into the declared scene. */
static inline unsigned cxd_aif_scene_axis(unsigned position, unsigned extent,
                                          unsigned crop, unsigned grid,
                                          unsigned source)
{
    unsigned sensor = (grid - crop) / 2 + MIN(position, extent - 1) *
                      crop / extent;

    return sensor * source / grid;
}

/* The last still that the development pipeline fed to the encoder. */
bool cxd_aif_pipeline_still(DeviceState *dev, CxdAifScene *scene);
bool cxd_aif_sweep_rgb(DeviceState *dev);
/* Luma of the live-view scene at (x, y) of a w x h grid; mid-grey without a scene. */
uint8_t cxd_aif_lv_luma(DeviceState *dev, unsigned x, unsigned y,
                        unsigned w, unsigned h);

/* Deliver the RC output-2 descriptor from its memory DMA channel. */
void cxd_aif_movie_strip(DeviceState *dev, const uint8_t *descriptor);

/* Wire a Movie producer to the panel consuming its packed surface. */
void cxd_aif_set_movie_panel(DeviceState *dev, DeviceState *vph);

/*
 * Downscale the current progressive Movie scene to w x h planar YUV 4:2:0
 * (Y, then U, then V).  Stands in for the unmodelled IIB resize that feeds the
 * VGA movie encoder.  @out needs w*h + 2*(w/2)*(h/2) bytes.  False when no
 * progressive Movie scene is ready.
 */
bool cxd_aif_movie_scene_planar(DeviceState *dev, unsigned w, unsigned h,
                                uint8_t *out);

/*
 * Downscale the current progressive Movie scene to w x h interleaved YCbCr
 * 4:4:4 (Y, Cb, Cr), the JPEG thumbnail encoder's input format.  Stands in
 * for the unmodelled IIB resize that fills the VGA movie THM.  @out needs
 * w*h*3 bytes.  False when no progressive Movie scene is ready.
 */
bool cxd_aif_movie_scene_ycc(DeviceState *dev, unsigned w, unsigned h,
                             uint8_t *out);

#endif
