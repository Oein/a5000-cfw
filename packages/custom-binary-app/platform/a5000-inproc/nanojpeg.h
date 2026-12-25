// NanoJPEG public API (KeyJ's Tiny Baseline JPEG Decoder, v1.3.5, MIT).
// The decoder itself lives in nanojpeg.c (compiled as C). Baseline-only,
// single global context (NOT thread-safe). InprocMedia serialises the worker
// and synchronous callers across the whole decode (njInit .. njDone).
#pragma once
#ifdef __cplusplus
#include <stddef.h>
extern "C" {
#endif

typedef enum _nj_result {
    NJ_OK = 0,
    NJ_NO_JPEG,
    NJ_UNSUPPORTED,
    NJ_OUT_OF_MEM,
    NJ_INTERNAL_ERR,
    NJ_SYNTAX_ERROR,
    __NJ_FINISHED
} nj_result_t;

int            njInit(void);
void           njSetScale(int shift);      // 0, 1 (half size) or 2 (quarter size), for the next njDecode()
void           njSetRowHook(void (*fn)(void));
void           njSetCancelHook(int (*fn)(void));
void           njSetAlloc(void *(*a)(size_t), void (*f)(void *));   // before the first njInit()
// With njSetPlanes(1) njDecode() leaves the Y, Cb and Cr planes as they are, and njGetImage() is not valid.
void           njSetPlanes(int on);
int njHasPairedChroma(void);
const unsigned char *njGetPlane(int i, int *w, int *h, int *stride);
nj_result_t    njDecode(const void *jpeg, const int size);
/* Decode full-size RGB rows from a bounded input window. Row -1 announces the
 * dimensions, with a null pixel pointer. Return zero from either hook to stop. */
typedef int (*nj_read_at_t)(void *, unsigned char *, int, int);
typedef int (*nj_rgb_row_t)(void *, int, int, int, const unsigned char *);
nj_result_t njDecodeStream(int size, nj_read_at_t read, nj_rgb_row_t row,
                           void *opaque, unsigned maxPixels);
/* Return half-size Y, Cb and Cr rows; pass row -1 before decoding any MCU. */
typedef int (*nj_plane_row_t)(void *, int, int, int, int,
                              const unsigned char *const *);
nj_result_t njDecodePlaneStream(int size, nj_read_at_t read, nj_plane_row_t row,
                                void *opaque, unsigned maxPixels);


int            njGetWidth(void);
int            njGetHeight(void);
int            njIsColor(void);           // 1 = RGB24, 0 = 8-bit grayscale
unsigned char *njGetImage(void);          // RGB24 interleaved, or gray plane
int            njGetImageSize(void);       // bytes of njGetImage()
void           njDone(void);

#ifdef __cplusplus
}
#endif
