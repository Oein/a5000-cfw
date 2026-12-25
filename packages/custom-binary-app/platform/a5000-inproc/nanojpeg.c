// NanoJPEG -- KeyJ's Tiny Baseline JPEG Decoder
// version 1.3.5 (2016-11-14)
// Copyright (c) 2009-2016 Martin J. Fiedler <martin.fiedler@gmx.net>
// published under the terms of the MIT license
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to
// deal in the Software without restriction, including without limitation the
// rights to use, copy, modify, merge, publish, distribute, sublicense, and/or
// sell copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
// FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
// DEALINGS IN THE SOFTWARE.


///////////////////////////////////////////////////////////////////////////////
// DOCUMENTATION SECTION                                                     //
// read this if you want to know what this is all about                      //
///////////////////////////////////////////////////////////////////////////////

// INTRODUCTION
// ============
//
// This is a minimal decoder for baseline JPEG images. It accepts memory dumps
// of JPEG files as input and generates either 8-bit grayscale or packed 24-bit
// RGB images as output. It does not parse JFIF or Exif headers; all JPEG files
// are assumed to be either grayscale or YCbCr. CMYK or other color spaces are
// not supported. All YCbCr subsampling schemes with power-of-two ratios are
// supported, as are restart intervals. Progressive or lossless JPEG is not
// supported.
// Summed up, NanoJPEG should be able to decode all images from digital cameras
// and most common forms of other non-progressive JPEG images.
// The decoder is not optimized for speed, it's optimized for simplicity and
// small code. Image quality should be at a reasonable level. A bicubic chroma
// upsampling filter ensures that subsampled YCbCr images are rendered in
// decent quality. The decoder is not meant to deal with broken JPEG files in
// a graceful manner; if anything is wrong with the bitstream, decoding will
// simply fail.
// The code should work with every modern C compiler without problems and
// should not emit any warnings. It uses only (at least) 32-bit integer
// arithmetic and is supposed to be endianness independent and 64-bit clean.
// However, it is not thread-safe.


// COMPILE-TIME CONFIGURATION
// ==========================
//
// The following aspects of NanoJPEG can be controlled with preprocessor
// defines:
//
// _NJ_EXAMPLE_PROGRAM     = Compile a main() function with an example
//                           program.
// _NJ_INCLUDE_HEADER_ONLY = Don't compile anything, just act as a header
//                           file for NanoJPEG. Example:
//                               #define _NJ_INCLUDE_HEADER_ONLY
//                               #include "nanojpeg.c"
//                               int main(void) {
//                                   njInit();
//                                   // your code here
//                                   njDone();
//                               }
// NJ_USE_LIBC=1           = Use the malloc(), free(), memset() and memcpy()
//                           functions from the standard C library (default).
// NJ_USE_LIBC=0           = Don't use the standard C library. In this mode,
//                           external functions njAlloc(), njFreeMem(),
//                           njFillMem() and njCopyMem() need to be defined
//                           and implemented somewhere.
// NJ_USE_WIN32=0          = Normal mode (default).
// NJ_USE_WIN32=1          = If compiling with MSVC for Win32 and
//                           NJ_USE_LIBC=0, NanoJPEG will use its own
//                           implementations of the required C library
//                           functions (default if compiling with MSVC and
//                           NJ_USE_LIBC=0).
// NJ_CHROMA_FILTER=1      = Use the bicubic chroma upsampling filter
//                           (default).
// NJ_CHROMA_FILTER=0      = Use simple pixel repetition for chroma upsampling
//                           (bad quality, but faster and less code).

// API
// ===
//
// For API documentation, read the "header section" below.


// EXAMPLE
// =======
//
// A few pages below, you can find an example program that uses NanoJPEG to
// convert JPEG files into PGM or PPM. To compile it, use something like
//     gcc -O3 -D_NJ_EXAMPLE_PROGRAM -o nanojpeg nanojpeg.c
// You may also add -std=c99 -Wall -Wextra -pedantic -Werror, if you want :)
// The only thing you might need is -Wno-shift-negative-value, because this
// code relies on the target machine using two's complement arithmetic, but
// the C standard does not, even though *any* practically useful machine
// nowadays uses two's complement.


///////////////////////////////////////////////////////////////////////////////
// HEADER SECTION                                                            //
// copy and pase this into nanojpeg.h if you want                            //
///////////////////////////////////////////////////////////////////////////////

#ifndef _NANOJPEG_H
#define _NANOJPEG_H

// (a5000: the refind EFI malloc/free/memset/memcpy remaps were removed here so the
//  decoder uses standard libc via NJ_USE_LIBC=1 -- see playback_inproc.cpp.)

// nj_result_t: Result codes for njDecode().
typedef enum _nj_result {
    NJ_OK = 0,        // no error, decoding successful
    NJ_NO_JPEG,       // not a JPEG file
    NJ_UNSUPPORTED,   // unsupported format
    NJ_OUT_OF_MEM,    // out of memory
    NJ_INTERNAL_ERR,  // internal error
    NJ_SYNTAX_ERROR,  // syntax error
    __NJ_FINISHED,    // used internally, will never be reported
} nj_result_t;

// njInit: Initialize NanoJPEG.
// For safety reasons, this should be called at least one time before using
// using any of the other NanoJPEG functions.
// Returns 1 on success, 0 on failure.
int njInit(void);

// njDecode: Decode a JPEG image.
// Decodes a memory dump of a JPEG file into internal buffers.
// Parameters:
//   jpeg = The pointer to the memory dump.
//   size = The size of the JPEG file.
// Return value: The error code in case of failure, or NJ_OK (zero) on success.
nj_result_t njDecode(const void* jpeg, const int size);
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



// njGetWidth: Return the width (in pixels) of the most recently decoded
// image. If njDecode() failed, the result of njGetWidth() is undefined.
int njGetWidth(void);

// njGetHeight: Return the height (in pixels) of the most recently decoded
// image. If njDecode() failed, the result of njGetHeight() is undefined.
int njGetHeight(void);

// njIsColor: Return 1 if the most recently decoded image is a color image
// (RGB) or 0 if it is a grayscale image. If njDecode() failed, the result
// of njGetWidth() is undefined.
int njIsColor(void);

// njGetImage: Returns the decoded image data.
// Returns a pointer to the most recently image. The memory layout it byte-
// oriented, top-down, without any padding between lines. Pixels of color
// images will be stored as three consecutive bytes for the red, green and
// blue channels. This data format is thus compatible with the PGM or PPM
// file formats and the OpenGL texture formats GL_LUMINANCE8 or GL_RGB8.
// If njDecode() failed, the result of njGetImage() is undefined.
unsigned char* njGetImage(void);

// njGetImageSize: Returns the size (in bytes) of the image data returned
// by njGetImage(). If njDecode() failed, the result of njGetImageSize() is
// undefined.
int njGetImageSize(void);

// njDone: Uninitialize NanoJPEG.
// Resets NanoJPEG's internal state and frees all memory that has been
// allocated at run-time by NanoJPEG. It is still possible to decode another
// image after a njDone() call.
void njDone(void);

#endif//_NANOJPEG_H


///////////////////////////////////////////////////////////////////////////////
// CONFIGURATION SECTION                                                     //
// adjust the default settings for the NJ_ defines here                      //
///////////////////////////////////////////////////////////////////////////////

#ifndef NJ_USE_LIBC
    #define NJ_USE_LIBC 1
#endif

#ifndef NJ_USE_WIN32
  #ifdef _MSC_VER
    #define NJ_USE_WIN32 (!NJ_USE_LIBC)
  #else
    #define NJ_USE_WIN32 0
  #endif
#endif

#ifndef NJ_CHROMA_FILTER
    #define NJ_CHROMA_FILTER 1
#endif


///////////////////////////////////////////////////////////////////////////////
// EXAMPLE PROGRAM                                                           //
// just define _NJ_EXAMPLE_PROGRAM to compile this (requires NJ_USE_LIBC)    //
///////////////////////////////////////////////////////////////////////////////

#ifdef  _NJ_EXAMPLE_PROGRAM

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char* argv[]) {
    int size;
    char *buf;
    FILE *f;

    if (argc < 2) {
        printf("Usage: %s <input.jpg> [<output.ppm>]\n", argv[0]);
        return 2;
    }
    f = fopen(argv[1], "rb");
    if (!f) {
        printf("Error opening the input file.\n");
        return 1;
    }
    fseek(f, 0, SEEK_END);
    size = (int) ftell(f);
    buf = (char*) malloc(size);
    fseek(f, 0, SEEK_SET);
    size = (int) fread(buf, 1, size, f);
    fclose(f);

    njInit();
    if (njDecode(buf, size)) {
        free((void*)buf);
        printf("Error decoding the input file.\n");
        return 1;
    }
    free((void*)buf);

    f = fopen((argc > 2) ? argv[2] : (njIsColor() ? "nanojpeg_out.ppm" : "nanojpeg_out.pgm"), "wb");
    if (!f) {
        printf("Error opening the output file.\n");
        return 1;
    }
    fprintf(f, "P%d\n%d %d\n255\n", njIsColor() ? 6 : 5, njGetWidth(), njGetHeight());
    fwrite(njGetImage(), 1, njGetImageSize(), f);
    fclose(f);
    njDone();
    return 0;
}

#endif


///////////////////////////////////////////////////////////////////////////////
// IMPLEMENTATION SECTION                                                    //
// you may stop reading here                                                 //
///////////////////////////////////////////////////////////////////////////////

#ifndef _NJ_INCLUDE_HEADER_ONLY

#include <limits.h>
#include <stdint.h>

#ifdef _MSC_VER
    #define NJ_INLINE static __inline
    #define NJ_FORCE_INLINE static __forceinline
#else
    #define NJ_INLINE static inline
    #define NJ_FORCE_INLINE static inline
#endif

#if NJ_USE_LIBC
    #include <stdlib.h>
    #include <string.h>
    static void *(*nj_alloc)(size_t) = malloc;
    static void (*nj_free)(void *) = free;
    void njSetAlloc(void *(*a)(size_t), void (*f)(void *)) { nj_alloc = a; nj_free = f; }
    #define njAllocMem nj_alloc
    #define njFreeMem  nj_free
    #define njFillMem  memset
    #define njCopyMem  memcpy
#elif NJ_USE_WIN32
    #include <windows.h>
    #define njAllocMem(size) ((void*) LocalAlloc(LMEM_FIXED, (SIZE_T)(size)))
    #define njFreeMem(block) ((void) LocalFree((HLOCAL) block))
    NJ_INLINE void njFillMem(void* block, unsigned char value, int count) { __asm {
        mov edi, block
        mov al, value
        mov ecx, count
        rep stosb
    } }
    NJ_INLINE void njCopyMem(void* dest, const void* src, int count) { __asm {
        mov edi, dest
        mov esi, src
        mov ecx, count
        rep movsb
    } }
#else
    extern void* njAllocMem(int size);
    extern void njFreeMem(void* block);
    extern void njFillMem(void* block, unsigned char byte, int size);
    extern void njCopyMem(void* dest, const void* src, int size);
#endif

typedef struct _nj_code {
    unsigned char bits, code;
} nj_vlc_code_t;

typedef struct _nj_cmp {
    int cid;
    int ssx, ssy;
    int width, height;
    int stride;
    int qtsel;
    int actabsel, dctabsel;
    int dcpred;
    unsigned char *pixels;
} nj_component_t;

// Short Huffman codes use one direct lookup. Longer codes use the canonical
// end code and symbol offset for each length. Keep only the four small tables
// in the context, so decoder setup never occupies the preview buffer pool.
enum { NJ_FAST_BITS = 10 };
typedef struct {
    nj_vlc_code_t fast[1 << NJ_FAST_BITS];
    int end[17], offset[17];
    const unsigned char *symbols;
} nj_huffman_t;

typedef struct _nj_ctx {
    nj_result_t error;
    const unsigned char *pos;
    int size;
    int length;
    int width, height;
    int mbwidth, mbheight;
    int mbsizex, mbsizey;
    int ncomp;
    nj_component_t comp[3];
    int qtused, qtavail;
    unsigned char qtab[4][64];
    nj_huffman_t vlctab[4];
    uint32_t buf;
    int bufbits;
    int block[64];
    int rstinterval;
    unsigned char *rgb;
} nj_context_t;

static nj_context_t nj;
enum { NJ_WINDOW = 4096, NJ_STRIPES = 3 };
typedef struct {
    unsigned char window[NJ_WINDOW], symbols[4][256];
    nj_read_at_t read;
    nj_rgb_row_t row;
    nj_plane_row_t planes;
    void *opaque;
    int size, remaining, stripes;
    unsigned maxPixels;
    int hlevels[3], vlevels[3];
    unsigned char *chroma[3];
    int rowKey[3][4];
} nj_stream_t;
static nj_stream_t *nj_stream;

static int njAvailable(void) {
    return nj.size + (nj_stream ? nj_stream->remaining : 0);
}

static int njEnsure(int need) {
    if (nj.size >= need) return 1;
    if (!nj_stream || need > njAvailable()) return 0;
    const int available = njAvailable();
    const int count = available < NJ_WINDOW ? available : NJ_WINDOW;
    if (need > count ||
        !nj_stream->read(nj_stream->opaque, nj_stream->window, count,
                         nj_stream->size - available)) {
        nj_stream->remaining = nj.size = 0;
        nj.error = NJ_SYNTAX_ERROR;
        return 0;
    }
    nj.pos = nj_stream->window;
    nj.size = count;
    nj_stream->remaining = available - count;
    return 1;
}



// a5000: decode at 1/2 (shift 1) or 1/4 (shift 2) size. Each 8x8 block is averaged down as it is
// decoded, so the planes of a 1920x1080 preview take a quarter of the memory at shift 1.
static int nj_shift = 0;
static void (*nj_row_hook)(void) = 0;   // called after each row of blocks (the worker's heartbeat)
void njSetRowHook(void (*fn)(void)) { nj_row_hook = fn; }
static int (*nj_cancel_hook)(void);
void njSetCancelHook(int (*fn)(void)) { nj_cancel_hook = fn; }
// The same call from the other long loops. After a stock player closes, the worker gets a tenth of the CPU and new
// memory is slow to get, so one step is about one page of output (docs/RE/input/0004 s5.4).
#define NJ_STEP(every, n) do { if (nj_row_hook && !((n) & ((every) - 1))) nj_row_hook(); } while (0)
static int nj_planes = 0;                // 1 = stop at the component planes: no upsampling, no RGB copy
void njSetPlanes(int on) { nj_planes = on; }
int njHasPairedChroma(void);
const unsigned char *njGetPlane(int i, int *w, int *h, int *stride) {
    if (i < 0 || i >= nj.ncomp) return 0;
    *w = nj.comp[i].width; *h = nj.comp[i].height; *stride = nj.comp[i].stride;
    return nj.comp[i].pixels;
}
void njSetScale(int shift) { nj_shift = shift < 0 ? 0 : shift > 2 ? 2 : shift; }

static const char njZZ[64] = { 0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18,
11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28, 35,
42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45,
38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63 };

NJ_FORCE_INLINE unsigned char njClip(const int x) {
    return (x < 0) ? 0 : ((x > 0xFF) ? 0xFF : (unsigned char) x);
}

// Clip the fixed-point chroma and RGB values with one Thumb-2 instruction.
#if defined(__GNUC__) && defined(__ARM_ARCH_7A__)
static inline __attribute__((always_inline)) unsigned char njClipShift(int x, int shift) {
    unsigned value;
    __asm__("usat %0, #8, %1, asr %2" : "=r"(value) : "r"(x), "i"(shift) : "cc");
    return (unsigned char)value;
}
#else
NJ_FORCE_INLINE unsigned char njClipShift(int x, int shift) {
    return njClip(x >> shift);
}
#endif

#define W1 2841
#define W2 2676
#define W3 2408
#define W5 1609
#define W6 1108
#define W7 565

NJ_INLINE void njRowIDCT(int* blk) {
    int x0, x1, x2, x3, x4, x5, x6, x7, x8;
    if (!((x1 = blk[4] << 11)
        | (x2 = blk[6])
        | (x3 = blk[2])
        | (x4 = blk[1])
        | (x5 = blk[7])
        | (x6 = blk[5])
        | (x7 = blk[3])))
    {
        blk[0] = blk[1] = blk[2] = blk[3] = blk[4] = blk[5] = blk[6] = blk[7] = blk[0] << 3;
        return;
    }
    x0 = (blk[0] << 11) + 128;
    x8 = W7 * (x4 + x5);
    x4 = x8 + (W1 - W7) * x4;
    x5 = x8 - (W1 + W7) * x5;
    x8 = W3 * (x6 + x7);
    x6 = x8 - (W3 - W5) * x6;
    x7 = x8 - (W3 + W5) * x7;
    x8 = x0 + x1;
    x0 -= x1;
    x1 = W6 * (x3 + x2);
    x2 = x1 - (W2 + W6) * x2;
    x3 = x1 + (W2 - W6) * x3;
    x1 = x4 + x6;
    x4 -= x6;
    x6 = x5 + x7;
    x5 -= x7;
    x7 = x8 + x3;
    x8 -= x3;
    x3 = x0 + x2;
    x0 -= x2;
    x2 = (181 * (x4 + x5) + 128) >> 8;
    x4 = (181 * (x4 - x5) + 128) >> 8;
    blk[0] = (x7 + x1) >> 8;
    blk[1] = (x3 + x2) >> 8;
    blk[2] = (x0 + x4) >> 8;
    blk[3] = (x8 + x6) >> 8;
    blk[4] = (x8 - x6) >> 8;
    blk[5] = (x0 - x4) >> 8;
    blk[6] = (x3 - x2) >> 8;
    blk[7] = (x7 - x1) >> 8;
}

NJ_INLINE void njColIDCT(const int* blk, unsigned char *out, int stride) {
    int x0, x1, x2, x3, x4, x5, x6, x7, x8;
    if (!((x1 = blk[8*4] << 8)
        | (x2 = blk[8*6])
        | (x3 = blk[8*2])
        | (x4 = blk[8*1])
        | (x5 = blk[8*7])
        | (x6 = blk[8*5])
        | (x7 = blk[8*3])))
    {
        x1 = njClip(((blk[0] + 32) >> 6) + 128);
        for (x0 = 8;  x0;  --x0) {
            *out = (unsigned char) x1;
            out += stride;
        }
        return;
    }
    x0 = (blk[0] << 8) + 8192;
    x8 = W7 * (x4 + x5) + 4;
    x4 = (x8 + (W1 - W7) * x4) >> 3;
    x5 = (x8 - (W1 + W7) * x5) >> 3;
    x8 = W3 * (x6 + x7) + 4;
    x6 = (x8 - (W3 - W5) * x6) >> 3;
    x7 = (x8 - (W3 + W5) * x7) >> 3;
    x8 = x0 + x1;
    x0 -= x1;
    x1 = W6 * (x3 + x2) + 4;
    x2 = (x1 - (W2 + W6) * x2) >> 3;
    x3 = (x1 + (W2 - W6) * x3) >> 3;
    x1 = x4 + x6;
    x4 -= x6;
    x6 = x5 + x7;
    x5 -= x7;
    x7 = x8 + x3;
    x8 -= x3;
    x3 = x0 + x2;
    x0 -= x2;
    x2 = (181 * (x4 + x5) + 128) >> 8;
    x4 = (181 * (x4 - x5) + 128) >> 8;
    *out = njClip(((x7 + x1) >> 14) + 128);  out += stride;
    *out = njClip(((x3 + x2) >> 14) + 128);  out += stride;
    *out = njClip(((x0 + x4) >> 14) + 128);  out += stride;
    *out = njClip(((x8 + x6) >> 14) + 128);  out += stride;
    *out = njClip(((x8 - x6) >> 14) + 128);  out += stride;
    *out = njClip(((x0 - x4) >> 14) + 128);  out += stride;
    *out = njClip(((x3 - x2) >> 14) + 128);  out += stride;
    *out = njClip(((x7 - x1) >> 14) + 128);
}

#define njThrow(e) do { nj.error = e; return; } while (0)
#define njCheckError() do { if (nj.error) return; } while (0)

// Keep valid bits at the top: the table prefix then needs no variable shift.
// The slow reader handles all marker and end-of-input cases.
static void njRefillSlow(int bits) {
    while (nj.bufbits < bits) {
        if (nj.size <= 0 && !njEnsure(1)) {
            nj.buf |= UINT32_C(0xFF) << (24 - nj.bufbits);
            nj.bufbits += 8;
            continue;
        }
        unsigned newbyte = *nj.pos++;
        --nj.size;
        nj.buf |= (uint32_t)newbyte << (24 - nj.bufbits);
        nj.bufbits += 8;
        if (newbyte == 0xFF && (nj.size > 0 || njEnsure(1))) {
            unsigned marker = *nj.pos++;
            --nj.size;
            if (marker == 0xD9) {
                nj.size = 0;
                if (nj_stream) nj_stream->remaining = 0;
            } else if ((marker & 0xF8) == 0xD0) {
                nj.buf |= (uint32_t)marker << (24 - nj.bufbits);
                nj.bufbits += 8;
            } else if (marker && marker != 0xFF) {
                nj.error = NJ_SYNTAX_ERROR;
            }
        } else if (newbyte == 0xFF) {
            nj.error = NJ_SYNTAX_ERROR;
        }
    }
}

NJ_INLINE void njRefill(int bits) {
    if (nj.bufbits >= bits) return;
    // Read two ordinary entropy bytes together. Markers are left to the
    // slow reader, which needs to distinguish them from stuffed bytes.
    if (nj.size >= 2) {
        uint32_t a = nj.pos[0], b = nj.pos[1];
        if (a != 0xFF && b != 0xFF) {
            nj.buf |= ((a << 8) | b) << (16 - nj.bufbits);
            nj.bufbits += 16;
            nj.pos += 2;
            nj.size -= 2;
            return;
        }
    }
    njRefillSlow(bits);
}

NJ_INLINE void njSkipBits(int bits) {
    nj.buf <<= bits;
    nj.bufbits -= bits;
}

NJ_INLINE int njGetBits(int bits) {
    njRefill(bits);
    int res = nj.buf >> (32 - bits);
    njSkipBits(bits);
    return res;
}

NJ_INLINE void njByteAlign(void) {
    njSkipBits(nj.bufbits & 7);
}

static void njSkip(int count) {
    if (nj_stream && count > nj.size) {
        nj_stream->remaining -= count - nj.size;
        if (nj_stream->remaining < 0) nj.error = NJ_SYNTAX_ERROR;
        nj.size = 0;
    } else {
        nj.pos += count;
        nj.size -= count;
    }
    nj.length -= count;
    if (nj.size < 0) nj.error = NJ_SYNTAX_ERROR;
}

NJ_INLINE unsigned short njDecode16(const unsigned char *pos) {
    return (pos[0] << 8) | pos[1];
}

static void njDecodeLength(void) {
    if (!njEnsure(2)) njThrow(NJ_SYNTAX_ERROR);
    nj.length = njDecode16(nj.pos);
    if (nj.length < 2 || nj.length > njAvailable()) njThrow(NJ_SYNTAX_ERROR);
    njSkip(2);
}

NJ_INLINE void njSkipMarker(void) {
    njDecodeLength();
    njSkip(nj.length);
}

NJ_INLINE void njDecodeSOF(void) {
    int i, ssxmax = 0, ssymax = 0;
    nj_component_t* c;
    njDecodeLength();
    njCheckError();
    if (nj.length < 9 || nj.width || nj.height) njThrow(NJ_SYNTAX_ERROR);
    if (!njEnsure(6)) njThrow(NJ_SYNTAX_ERROR);
    if (nj.pos[0] != 8) njThrow(NJ_UNSUPPORTED);
    nj.height = njDecode16(nj.pos+1);
    nj.width = njDecode16(nj.pos+3);
    if (!nj.width || !nj.height) njThrow(NJ_SYNTAX_ERROR);
    nj.ncomp = nj.pos[5];
    njSkip(6);
    switch (nj.ncomp) {
        case 1:
        case 3:
            break;
        default:
            njThrow(NJ_UNSUPPORTED);
    }
    if (nj.length < (nj.ncomp * 3)) njThrow(NJ_SYNTAX_ERROR);
    for (i = 0, c = nj.comp;  i < nj.ncomp;  ++i, ++c) {
        if (!njEnsure(3)) njThrow(NJ_SYNTAX_ERROR);
        c->cid = nj.pos[0];
        if (!(c->ssx = nj.pos[1] >> 4)) njThrow(NJ_SYNTAX_ERROR);
        if (c->ssx & (c->ssx - 1)) njThrow(NJ_UNSUPPORTED);  // non-power of two
        if (!(c->ssy = nj.pos[1] & 15)) njThrow(NJ_SYNTAX_ERROR);
        if (c->ssy & (c->ssy - 1)) njThrow(NJ_UNSUPPORTED);  // non-power of two
        if ((c->qtsel = nj.pos[2]) & 0xFC) njThrow(NJ_SYNTAX_ERROR);
        njSkip(3);
        nj.qtused |= 1 << c->qtsel;
        if (c->ssx > ssxmax) ssxmax = c->ssx;
        if (c->ssy > ssymax) ssymax = c->ssy;
    }
    if (nj.ncomp == 1) {
        c = nj.comp;
        c->ssx = c->ssy = ssxmax = ssymax = 1;
    }
    if (nj_stream) {
        if ((unsigned)nj.height > nj_stream->maxPixels / (unsigned)nj.width)
            njThrow(NJ_UNSUPPORTED);
        nj_stream->stripes = NJ_STRIPES;
        for (i = 0, c = nj.comp; i < nj.ncomp; ++i, ++c) {
            int x = c->ssx, y = c->ssy;
            while (x < ssxmax) { ++nj_stream->hlevels[i]; x <<= 1; }
            while (y < ssymax) { ++nj_stream->vlevels[i]; y <<= 1; }
        }
        if (!nj_stream->planes && !nj_stream->vlevels[0] && !nj_stream->vlevels[1] && !nj_stream->vlevels[2])
            nj_stream->stripes = 1;
        if (nj_stream->row && !nj_stream->row(nj_stream->opaque, -1, nj.width, nj.height, 0))
            njThrow(NJ_OUT_OF_MEM);
    }
    nj.mbsizex = ssxmax << 3;
    nj.mbsizey = ssymax << 3;
    nj.mbwidth = (nj.width + nj.mbsizex - 1) / nj.mbsizex;
    nj.mbheight = (nj.height + nj.mbsizey - 1) / nj.mbsizey;
    nj.width = (nj.width + (1 << nj_shift) - 1) >> nj_shift;
    nj.height = (nj.height + (1 << nj_shift) - 1) >> nj_shift;
    for (i = 0, c = nj.comp;  i < nj.ncomp;  ++i, ++c) {
        c->width = (nj.width * c->ssx + ssxmax - 1) / ssxmax;
        c->height = (nj.height * c->ssy + ssymax - 1) / ssymax;
        c->stride = nj.mbwidth * c->ssx << (3 - nj_shift);
        if (((c->width < 3) && (c->ssx != ssxmax)) || ((c->height < 3) && (c->ssy != ssymax))) njThrow(NJ_UNSUPPORTED);
        const int stripes = nj_stream && nj.mbheight > nj_stream->stripes
                         ? nj_stream->stripes : nj.mbheight;
        const uint64_t planeBytes = (uint64_t)c->stride * stripes * c->ssy << (3 - nj_shift);
        if (planeBytes > INT_MAX || !(c->pixels = (unsigned char*) njAllocMem((size_t)planeBytes)))
            njThrow(NJ_OUT_OF_MEM);
    }
    if (nj_stream && nj_stream->planes) {
        if (!njHasPairedChroma()) njThrow(NJ_UNSUPPORTED);
        if (!nj_stream->planes(nj_stream->opaque, -1, nj.comp[0].width, nj.comp[0].height,
                              nj.ncomp == 3 ? nj.comp[2].width : 0, 0))
            njThrow(NJ_OUT_OF_MEM);
    } else if (nj_stream || (nj.ncomp == 3 && !nj_planes)) {
        const int rows = nj_stream ? 1 : nj.height;
        const uint64_t rgbBytes = (uint64_t)nj.width * rows * 3;
        if (rgbBytes > INT_MAX) njThrow(NJ_OUT_OF_MEM);
        nj.rgb = (unsigned char*) njAllocMem((size_t)rgbBytes);
        if (!nj.rgb) njThrow(NJ_OUT_OF_MEM);
    }
#if NJ_CHROMA_FILTER
    if (nj_stream && nj_stream->row) {
        for (i = 0, c = nj.comp; i < nj.ncomp; ++i, ++c) {
            const int hl = nj_stream->hlevels[i], vl = nj_stream->vlevels[i];
            if ((hl || vl) && hl <= 1 && vl <= 1) {
                const size_t bytes = (hl ? 8 * (size_t)c->width : 0) + (vl ? nj.width : 0);
                nj_stream->chroma[i] = (unsigned char *)njAllocMem(bytes);
                njFillMem(nj_stream->rowKey[i], 0xff, sizeof nj_stream->rowKey[i]);
            }
        }
    }
#endif
    njSkip(nj.length);
}

NJ_INLINE void njDecodeDHT(void) {
    njDecodeLength();
    njCheckError();
    while (nj.length >= 17) {
        unsigned char counts[16];
        int id, code = 0, count = 0, bits;
        if (!njEnsure(17)) njThrow(NJ_SYNTAX_ERROR);
        id = nj.pos[0];
        njCopyMem(counts, nj.pos + 1, sizeof counts);
        if (id & 0xEC) njThrow(NJ_SYNTAX_ERROR);
        if (id & 0x02) njThrow(NJ_UNSUPPORTED);
        const int index = (id | (id >> 3)) & 3;
        nj_huffman_t *table = &nj.vlctab[index];
        njSkip(17);
        for (bits = 1; bits <= 16; ++bits) count += counts[bits - 1];
        if (count > 256 || count > nj.length || !njEnsure(count)) njThrow(NJ_SYNTAX_ERROR);
        table->symbols = nj.pos;
        if (nj_stream) {
            njCopyMem(nj_stream->symbols[index], nj.pos, count);
            table->symbols = nj_stream->symbols[index];
        }
        count = 0;
        for (bits = 1; bits <= 16; ++bits) {
            int n = counts[bits - 1];
            code <<= 1;
            if (code + n > (1 << bits)) njThrow(NJ_SYNTAX_ERROR);
            table->offset[bits] = count - code;
            table->end[bits] = code + n;
            if (bits <= NJ_FAST_BITS) {
                int repeat = 1 << (NJ_FAST_BITS - bits);
                nj_vlc_code_t *dst = table->fast + code * repeat;
                for (int i = 0; i < n; ++i) {
                    const unsigned char symbol = table->symbols[count + i];
                    for (int j = 0; j < repeat; ++j) {
                        dst->bits = (unsigned char)bits;
                        dst->code = symbol;
                        ++dst;
                    }
                }
            }
            count += n;
            code += n;
        }
        const int assigned = table->end[NJ_FAST_BITS];
        njFillMem(table->fast + assigned, 0, ((1 << NJ_FAST_BITS) - assigned) * sizeof(nj_vlc_code_t));
        njSkip(count);
        NJ_STEP(1, 0);
    }
    if (nj.length) njThrow(NJ_SYNTAX_ERROR);
}

NJ_INLINE void njDecodeDQT(void) {
    int i;
    unsigned char *t;
    njDecodeLength();
    njCheckError();
    while (nj.length >= 65) {
        if (!njEnsure(65)) njThrow(NJ_SYNTAX_ERROR);
        i = nj.pos[0];
        if (i & 0xFC) njThrow(NJ_SYNTAX_ERROR);
        nj.qtavail |= 1 << i;
        t = &nj.qtab[i][0];
        for (i = 0;  i < 64;  ++i)
            t[i] = nj.pos[i + 1];
        njSkip(65);
    }
    if (nj.length) njThrow(NJ_SYNTAX_ERROR);
}

NJ_INLINE void njDecodeDRI(void) {
    njDecodeLength();
    njCheckError();
    if (nj.length < 2) njThrow(NJ_SYNTAX_ERROR);
    if (!njEnsure(2)) njThrow(NJ_SYNTAX_ERROR);
    nj.rstinterval = njDecode16(nj.pos);
    njSkip(nj.length);
}

NJ_INLINE int njGetVLC(const nj_huffman_t* table, unsigned char* code) {
    njRefill(16);
    nj_vlc_code_t entry = table->fast[nj.buf >> (32 - NJ_FAST_BITS)];
    int bits = entry.bits;
    int value = entry.code;
    if (!bits) {
        for (bits = NJ_FAST_BITS + 1; bits <= 16; ++bits) {
            int key = nj.buf >> (32 - bits);
            if (key < table->end[bits]) {
                value = table->symbols[table->offset[bits] + key];
                break;
            }
        }
        if (bits > 16) { nj.error = NJ_SYNTAX_ERROR; return 0; }
    }
    if (code) *code = (unsigned char) value;
    int magnitude = value & 15;
    if (!magnitude) {
        njSkipBits(bits);
        return 0;
    }
    int total = bits + magnitude;
    if (total <= nj.bufbits) {
        value = (nj.buf << bits) >> (32 - magnitude);
        njSkipBits(total);
    } else {
        njSkipBits(bits);
        value = njGetBits(magnitude);
    }
    if (value < (1 << (magnitude - 1)))
        value -= (1 << magnitude) - 1;
    return value;
}

// Decode coefficients and transform blocks that have an AC symbol.
static void njDecodeAC(const nj_huffman_t *ac, const unsigned char *quant,
                       int dc, int value, unsigned char code,
                       unsigned char *out, int stride) {
    int coef = 0;
    njFillMem(nj.block, 0, sizeof(nj.block));
    nj.block[0] = dc;
    do {
        if (!(code & 0x0F) && (code != 0xF0)) njThrow(NJ_SYNTAX_ERROR);
        coef += (code >> 4) + 1;
        if (coef > 63) njThrow(NJ_SYNTAX_ERROR);
        nj.block[(int) njZZ[coef]] = value * quant[coef];
        if (coef == 63) break;
        value = njGetVLC(ac, &code);
    } while (code);
    for (coef = 0;  coef < 64;  coef += 8)
        njRowIDCT(&nj.block[coef]);
    if (!nj_shift) {
        for (coef = 0;  coef < 8;  ++coef)
            njColIDCT(&nj.block[coef], &out[coef], stride);
    } else {
        unsigned char full[64];
        int n = 8 >> nj_shift, step = 1 << nj_shift, x, y, i, j, sum;
        for (coef = 0;  coef < 8;  ++coef)
            njColIDCT(&nj.block[coef], &full[coef], 8);
        if (nj_shift == 1) {
            for (y = 0; y < 4; ++y, out += stride) {
                const unsigned char *p = full + y * 16;
                for (x = 0; x < 4; ++x, p += 2)
                    out[x] = (unsigned char)((p[0] + p[1] + p[8] + p[9] + 2) >> 2);
            }
            return;
        }
        for (y = 0;  y < n;  ++y, out += stride)
            for (x = 0;  x < n;  ++x) {
                for (sum = 0, j = 0;  j < step;  ++j)
                    for (i = 0;  i < step;  ++i)
                        sum += full[(y * step + j) * 8 + x * step + i];
                out[x] = (unsigned char) ((sum + step * step / 2) >> (2 * nj_shift));
            }
    }
}

NJ_INLINE void njDecodeBlock(nj_component_t* c, unsigned char* out) {
    unsigned char code = 0;
    const nj_huffman_t *ac = &nj.vlctab[c->actabsel];
    c->dcpred += njGetVLC(&nj.vlctab[c->dctabsel], NULL);
    const unsigned char *quant = nj.qtab[c->qtsel];
    int dc = c->dcpred * quant[0];
    int value = njGetVLC(ac, &code);
    if (code) {
        njDecodeAC(ac, quant, dc, value, code, out, c->stride);
        return;
    }
    // Every output pixel in a DC-only block is the same at all scales.
    unsigned char v = njClip((dc + 4 + 1024) >> 3);
    int stride = c->stride;
    if (nj_shift == 1) {
        uint32_t word = UINT32_C(0x01010101) * v;
        njCopyMem(out, &word, 4);
        njCopyMem(out + stride, &word, 4);
        njCopyMem(out + 2 * stride, &word, 4);
        njCopyMem(out + 3 * stride, &word, 4);
    } else {
        int n = 8 >> nj_shift;
        for (int y = 0; y < n; ++y, out += stride) njFillMem(out, v, n);
    }
}

static int njDeliverRows(int until, int *row);
static int njDeliverPlanes(int until, int *row);
NJ_FORCE_INLINE void njDecodeScan(int streaming) {
    int i, mbx, mby, sbx, sby;
    int rstcount = nj.rstinterval, nextrst = 0, delivered = 0, stripe = 0;
    nj_component_t* c;
    if (!nj.ncomp || !nj.mbwidth || !nj.mbheight) njThrow(NJ_SYNTAX_ERROR);
    njDecodeLength();
    njCheckError();
    if (nj.length < (4 + 2 * nj.ncomp)) njThrow(NJ_SYNTAX_ERROR);
    if (!njEnsure(1 + 2 * nj.ncomp + 3)) njThrow(NJ_SYNTAX_ERROR);
    if (nj.pos[0] != nj.ncomp) njThrow(NJ_UNSUPPORTED);
    njSkip(1);
    for (i = 0, c = nj.comp;  i < nj.ncomp;  ++i, ++c) {
        if (nj.pos[0] != c->cid) njThrow(NJ_SYNTAX_ERROR);
        if (nj.pos[1] & 0xEE) njThrow(NJ_SYNTAX_ERROR);
        c->dctabsel = nj.pos[1] >> 4;
        c->actabsel = (nj.pos[1] & 1) | 2;
        njSkip(2);
    }
    if (nj.pos[0] || (nj.pos[1] != 63) || nj.pos[2]) njThrow(NJ_UNSUPPORTED);
    njSkip(nj.length);
    for (mbx = mby = 0;;) {
        for (i = 0, c = nj.comp;  i < nj.ncomp;  ++i, ++c)
            for (sby = 0;  sby < c->ssy;  ++sby)
                for (sbx = 0;  sbx < c->ssx;  ++sbx) {
                    njDecodeBlock(c, &c->pixels[(((streaming ? stripe : mby) * c->ssy + sby) * c->stride + mbx * c->ssx + sbx) << (3 - nj_shift)]);
                    njCheckError();
                }
        if (++mbx >= nj.mbwidth) {
            mbx = 0;
            if (nj_cancel_hook && nj_cancel_hook()) njThrow(NJ_INTERNAL_ERR);
            if (nj_row_hook) nj_row_hook();
            if (streaming) {
                if (nj_stream->planes) {
                    const int until = mby + 1 == nj.mbheight ? nj.comp[0].height :
                                      mby * (nj.comp[0].ssy << (3 - nj_shift));
                    if (!njDeliverPlanes(until, &delivered)) njThrow(NJ_INTERNAL_ERR);
                } else {
                    const int until = mby + 1 == nj.mbheight ? nj.height :
                                      (mby + (nj_stream->stripes == 1)) * nj.mbsizey;
                    if (!njDeliverRows(until, &delivered)) njThrow(NJ_INTERNAL_ERR);
                }
            }
            if (++mby >= nj.mbheight) break;
            if (streaming) stripe = mby % nj_stream->stripes;
        }
        if (nj.rstinterval && !(--rstcount)) {
            njByteAlign();
            i = njGetBits(16);
            if (((i & 0xFFF8) != 0xFFD0) || ((i & 7) != nextrst)) njThrow(NJ_SYNTAX_ERROR);
            nextrst = (nextrst + 1) & 7;
            rstcount = nj.rstinterval;
            for (i = 0;  i < 3;  ++i)
                nj.comp[i].dcpred = 0;
        }
    }
    nj.error = __NJ_FINISHED;
}

#if NJ_CHROMA_FILTER

#define CF4A (-9)
#define CF4B (111)
#define CF4C (29)
#define CF4D (-3)
#define CF3A (28)
#define CF3B (109)
#define CF3C (-9)
#define CF3X (104)
#define CF3Y (27)
#define CF3Z (-3)
#define CF2A (139)
#define CF2B (-11)
#define CF(x) njClipShift((x) + 64, 7)

NJ_INLINE void njUpsampleH(nj_component_t* c) {
    const int xmax = c->width - 3;
    unsigned char *out, *lin, *lout;
    int x, y;
    out = (unsigned char*) njAllocMem((c->width * c->height) << 1);
    if (!out) njThrow(NJ_OUT_OF_MEM);
    lin = c->pixels;
    lout = out;
    for (y = c->height;  y;  --y) {
        lout[0] = CF(CF2A * lin[0] + CF2B * lin[1]);
        lout[1] = CF(CF3X * lin[0] + CF3Y * lin[1] + CF3Z * lin[2]);
        lout[2] = CF(CF3A * lin[0] + CF3B * lin[1] + CF3C * lin[2]);
        for (x = 0;  x < xmax;  ++x) {
            lout[(x << 1) + 3] = CF(CF4A * lin[x] + CF4B * lin[x + 1] + CF4C * lin[x + 2] + CF4D * lin[x + 3]);
            lout[(x << 1) + 4] = CF(CF4D * lin[x] + CF4C * lin[x + 1] + CF4B * lin[x + 2] + CF4A * lin[x + 3]);
        }
        lin += c->stride;
        lout += c->width << 1;
        lout[-3] = CF(CF3A * lin[-1] + CF3B * lin[-2] + CF3C * lin[-3]);
        lout[-2] = CF(CF3X * lin[-1] + CF3Y * lin[-2] + CF3Z * lin[-3]);
        lout[-1] = CF(CF2A * lin[-1] + CF2B * lin[-2]);
        NJ_STEP(8, y);
    }
    c->width <<= 1;
    c->stride = c->width;
    njFreeMem((void*)c->pixels);
    c->pixels = out;
}

NJ_INLINE void njUpsampleV(nj_component_t* c) {
    const int w = c->width, s1 = c->stride, s2 = s1 + s1;
    unsigned char *out, *cin, *cout;
    int x, y;
    out = (unsigned char*) njAllocMem((c->width * c->height) << 1);
    if (!out) njThrow(NJ_OUT_OF_MEM);
    for (x = 0;  x < w;  ++x) {
        cin = &c->pixels[x];
        cout = &out[x];
        *cout = CF(CF2A * cin[0] + CF2B * cin[s1]);  cout += w;
        *cout = CF(CF3X * cin[0] + CF3Y * cin[s1] + CF3Z * cin[s2]);  cout += w;
        *cout = CF(CF3A * cin[0] + CF3B * cin[s1] + CF3C * cin[s2]);  cout += w;
        cin += s1;
        for (y = c->height - 3;  y;  --y) {
            *cout = CF(CF4A * cin[-s1] + CF4B * cin[0] + CF4C * cin[s1] + CF4D * cin[s2]);  cout += w;
            *cout = CF(CF4D * cin[-s1] + CF4C * cin[0] + CF4B * cin[s1] + CF4A * cin[s2]);  cout += w;
            cin += s1;
        }
        cin += s1;
        *cout = CF(CF3A * cin[0] + CF3B * cin[-s1] + CF3C * cin[-s2]);  cout += w;
        *cout = CF(CF3X * cin[0] + CF3Y * cin[-s1] + CF3Z * cin[-s2]);  cout += w;
        *cout = CF(CF2A * cin[0] + CF2B * cin[-s1]);
        NJ_STEP(64, x);
    }
    c->height <<= 1;
    c->stride = c->width;
    njFreeMem((void*) c->pixels);
    c->pixels = out;
}

#else

NJ_INLINE void njUpsample(nj_component_t* c) {
    int x, y, xshift = 0, yshift = 0;
    unsigned char *out, *lin, *lout;
    while (c->width < nj.width) { c->width <<= 1; ++xshift; }
    while (c->height < nj.height) { c->height <<= 1; ++yshift; }
    out = (unsigned char*) njAllocMem(c->width * c->height);
    if (!out) njThrow(NJ_OUT_OF_MEM);
    lin = c->pixels;
    lout = out;
    for (y = 0;  y < c->height;  ++y) {
        lin = &c->pixels[(y >> yshift) * c->stride];
        for (x = 0;  x < c->width;  ++x)
            lout[x] = lin[x >> xshift];
        lout += c->width;
    }
    c->stride = c->width;
    njFreeMem((void*) c->pixels);
    c->pixels = out;
}

#endif

/* The rolling stripe decoder uses the same separable filter as njConvert. */
#if NJ_CHROMA_FILTER
typedef struct { int at, count; const int *coeff; } nj_taps_t;

static nj_taps_t njTaps(int position, int sourceSize) {
    static const int weights[5][4] = {
        { CF2A, CF2B, 0, 0 }, { CF3X, CF3Y, CF3Z, 0 }, { CF3A, CF3B, CF3C, 0 },
        { CF4A, CF4B, CF4C, CF4D }, { CF4D, CF4C, CF4B, CF4A }
    };
    if (position < 3) return (nj_taps_t){0, !position ? 2 : 3, weights[position]};
    if (position >= 2 * sourceSize - 3) {
        const int edge = 2 * sourceSize - 1 - position;
        return (nj_taps_t){sourceSize - 1, !edge ? -2 : -3, weights[edge]};
    }
    return (nj_taps_t){(position - 3) >> 1, 4, weights[(position & 1) ? 3 : 4]};
}

static int njStreamSample(int index, int stage, int x, int y);

static int njHorizontalSample(int index, int stage, int x, int y) {
    if (stage > nj_stream->hlevels[index]) return njStreamSample(index, stage - 1, x, y);
    const nj_taps_t taps = njTaps(x, nj.comp[index].width << (stage - 1));
    int sum = 0;
    if (taps.count < 0) {
        // The first horizontal pass reads the right edge from the padded
        // MCU row, just like the full-plane converter.
        const int edge = stage == 1 ? nj.comp[index].stride - 1 : taps.at;
        for (int i = 0; i < -taps.count; ++i)
            sum += taps.coeff[i] * njStreamSample(index, stage - 1, edge - i, y);
    } else
        for (int i = 0; i < taps.count; ++i)
            sum += taps.coeff[i] * njStreamSample(index, stage - 1, taps.at + i, y);
    return CF(sum);
}

static int njStreamSample(int index, int stage, int x, int y) {
    nj_component_t *c = &nj.comp[index];
    if (!stage) return c->pixels[(y % (nj_stream->stripes * c->ssy * 8)) * c->stride + x];
    if (stage > nj_stream->vlevels[index]) return njHorizontalSample(index, stage, x, y);
    const nj_taps_t taps = njTaps(y, c->height << (stage - 1));
    int sum = 0;
    if (taps.count < 0)
        for (int i = 0; i < -taps.count; ++i)
            sum += taps.coeff[i] * njHorizontalSample(index, stage, x, taps.at - i);
    else
        for (int i = 0; i < taps.count; ++i)
            sum += taps.coeff[i] * njHorizontalSample(index, stage, x, taps.at + i);
    return CF(sum);
}
/* Adjacent chroma taps are consecutive. Four modulo-indexed rows retain
 * all horizontal results needed by the separable vertical filter. */
static const unsigned char *njRawRow(int index, int y) {
    const nj_component_t *c = &nj.comp[index];
    return c->pixels + (y % (nj_stream->stripes * c->ssy * 8)) * c->stride;
}

static const unsigned char *njFilteredHorizontalRow(int index, int y) {
    const unsigned char *src = njRawRow(index, y);
    if (!nj_stream->hlevels[index]) return src;
    const int slot = y & 3;
    const int stride = nj.comp[index].stride, width = nj.comp[index].width;
    unsigned char *out = nj_stream->chroma[index] + (2 * width) * slot;
    if (nj_stream->rowKey[index][slot] == y) return out;
    nj_stream->rowKey[index][slot] = y;
    out[0] = CF(CF2A * src[0] + CF2B * src[1]);
    out[1] = CF(CF3X * src[0] + CF3Y * src[1] + CF3Z * src[2]);
    out[2] = CF(CF3A * src[0] + CF3B * src[1] + CF3C * src[2]);
    for (int x = 0; x < width - 3; ++x) {
        out[2*x+3] = CF(CF4A * src[x] + CF4B * src[x+1] + CF4C * src[x+2] + CF4D * src[x+3]);
        out[2*x+4] = CF(CF4D * src[x] + CF4C * src[x+1] + CF4B * src[x+2] + CF4A * src[x+3]);
    }
    const unsigned char *end = src + stride;
    out[width*2-3] = CF(CF3A * end[-1] + CF3B * end[-2] + CF3C * end[-3]);
    out[width*2-2] = CF(CF3X * end[-1] + CF3Y * end[-2] + CF3Z * end[-3]);
    out[width*2-1] = CF(CF2A * end[-1] + CF2B * end[-2]);
    return out;
}

static const unsigned char *njFilteredRow(int index, int level, int y) {
    if (!level) return njRawRow(index, y);
    if (level > 1 || !nj_stream->chroma[index]) return 0;
    if (!nj_stream->vlevels[index]) return njFilteredHorizontalRow(index, y);

    const nj_component_t *c = &nj.comp[index];
    unsigned char *out = nj_stream->chroma[index] + (nj_stream->hlevels[index] ? 8 * c->width : 0);
    const nj_taps_t taps = njTaps(y, c->height);
    const int step = taps.count < 0 ? -1 : 1;
    const int count = taps.count * step;
    const unsigned char *a = njFilteredHorizontalRow(index, taps.at);
    const unsigned char *b = njFilteredHorizontalRow(index, taps.at + step);
    const unsigned char *d = count > 2 ? njFilteredHorizontalRow(index, taps.at + 2 * step) : a;
    const unsigned char *e = count > 3 ? njFilteredHorizontalRow(index, taps.at + 3 * step) : a;
    for (int x = 0; x < nj.width; ++x)
        out[x] = CF(taps.coeff[0] * a[x] + taps.coeff[1] * b[x] +
                    taps.coeff[2] * d[x] + taps.coeff[3] * e[x]);
    return out;
}

#endif

static int njDeliverPlanes(int until, int *row) {
    const int w = nj.comp[0].width, h = nj.comp[0].height;
    for (; *row < until; ++*row) {
        if (nj_cancel_hook && nj_cancel_hook()) return 0;
        const unsigned char *line[3] = {0, 0, 0};
        for (int i = 0; i < nj.ncomp; ++i) {
            const nj_component_t *c = &nj.comp[i];
            const int y = *row * c->height / h;
            const int rows = nj_stream->stripes * c->ssy << (3 - nj_shift);
            line[i] = c->pixels + (y % rows) * c->stride;
        }
        if (!nj_stream->planes(nj_stream->opaque, *row, w, h,
                               nj.ncomp == 3 ? nj.comp[2].width : 0, line))
            return 0;
    }
    return 1;
}

NJ_INLINE void njStoreRgb(unsigned char *out, int y, int cb, int cr) {
    const int base = (y << 8) + 128;
    cb -= 128;
    cr -= 128;
    out[0] = njClipShift(base + 359 * cr, 8);
    out[1] = njClipShift(base - 88 * cb - 183 * cr, 8);
    out[2] = njClipShift(base + 454 * cb, 8);
}

static int njDeliverRows(int until, int *row) {
    int levels[3];
    for (int i = 0; i < nj.ncomp; ++i)
        levels[i] = nj_stream->hlevels[i] > nj_stream->vlevels[i]
                  ? nj_stream->hlevels[i] : nj_stream->vlevels[i];
    for (; *row < until; ++*row) {
        if (nj_cancel_hook && nj_cancel_hook()) return 0;
        unsigned char *dst = nj.rgb;
        const int yy = *row;
#if NJ_CHROMA_FILTER
        const unsigned char *lines[3];
        for (int i = 0; i < nj.ncomp; ++i) lines[i] = njFilteredRow(i, levels[i], yy);
        if (nj.ncomp == 3 && lines[0] && lines[1] && lines[2]) {
            const unsigned char *y = lines[0], *cb = lines[1], *cr = lines[2];
            for (int x = 0; x < nj.width; ++x, dst += 3)
                njStoreRgb(dst, y[x], cb[x], cr[x]);
            if (!nj_stream->row(nj_stream->opaque, yy, nj.width, nj.height, nj.rgb)) return 0;
            continue;
        }
#endif
        for (int x = 0; x < nj.width; ++x) {
            int component[3];
            for (int i = 0; i < nj.ncomp; ++i) {
#if NJ_CHROMA_FILTER
                component[i] = lines[i] ? lines[i][x] : njStreamSample(i, levels[i], x, yy);
#else
                const nj_component_t *c = &nj.comp[i];
                const int r = (yy >> nj_stream->vlevels[i]) % (nj_stream->stripes * c->ssy * 8);
                component[i] = c->pixels[r * c->stride + (x >> nj_stream->hlevels[i])];
#endif
            }
            if (nj.ncomp == 1) {
                dst[0] = dst[1] = dst[2] = (unsigned char)component[0];
            } else {
                njStoreRgb(dst, component[0], component[1], component[2]);
            }
            dst += 3;
        }
        if (!nj_stream->row(nj_stream->opaque, yy, nj.width, nj.height, nj.rgb)) return 0;
    }
    return 1;
}

NJ_INLINE void njConvert(void) {
    int i;
    nj_component_t* c;
    for (i = 0, c = nj.comp;  i < nj.ncomp;  ++i, ++c) {
        #if NJ_CHROMA_FILTER
            while ((c->width < nj.width) || (c->height < nj.height)) {
                if (c->width < nj.width) njUpsampleH(c);
                njCheckError();
                if (c->height < nj.height) njUpsampleV(c);
                njCheckError();
            }
        #else
            if ((c->width < nj.width) || (c->height < nj.height))
                njUpsample(c);
        #endif
        if ((c->width < nj.width) || (c->height < nj.height)) njThrow(NJ_INTERNAL_ERR);
    }
    if (nj.ncomp == 3) {
        // convert to RGB
        int x, yy;
        unsigned char *prgb = nj.rgb;
        const unsigned char *py  = nj.comp[0].pixels;
        const unsigned char *pcb = nj.comp[1].pixels;
        const unsigned char *pcr = nj.comp[2].pixels;
        for (yy = nj.height;  yy;  --yy) {
            for (x = 0;  x < nj.width;  ++x) {
                register int y = py[x] << 8;
                register int cb = pcb[x] - 128;
                register int cr = pcr[x] - 128;
                *prgb++ = njClipShift(y            + 359 * cr + 128, 8);
                *prgb++ = njClipShift(y -  88 * cb - 183 * cr + 128, 8);
                *prgb++ = njClipShift(y + 454 * cb            + 128, 8);
            }
            py += nj.comp[0].stride;
            pcb += nj.comp[1].stride;
            pcr += nj.comp[2].stride;
            NJ_STEP(8, yy);
        }
    } else if (nj.comp[0].width != nj.comp[0].stride) {
        // grayscale -> only remove stride
        unsigned char *pin = &nj.comp[0].pixels[nj.comp[0].stride];
        unsigned char *pout = &nj.comp[0].pixels[nj.comp[0].width];
        int y;
        for (y = nj.comp[0].height - 1;  y;  --y) {
            njCopyMem(pout, pin, nj.comp[0].width);
            pin += nj.comp[0].stride;
            pout += nj.comp[0].width;
        }
        nj.comp[0].stride = nj.comp[0].width;
    }
}

int njInit(void) {
    njFillMem(&nj, 0, sizeof(nj_context_t));
    return 1;
}

void njDone(void) {
    int i;
    for (i = 0;  i < 3;  ++i)
        if (nj.comp[i].pixels) njFreeMem((void*) nj.comp[i].pixels);
    if (nj.rgb) njFreeMem((void*) nj.rgb);
    njInit();
}

static nj_result_t njDecodeInput(const void* jpeg, int size) {
    njDone();
    nj.pos = (const unsigned char*) jpeg;
    nj.size = nj_stream ? 0 : size & 0x7FFFFFFF;
    if (!njEnsure(2)) return NJ_NO_JPEG;
    if ((nj.pos[0] ^ 0xFF) | (nj.pos[1] ^ 0xD8)) return NJ_NO_JPEG;
    njSkip(2);
    while (!nj.error) {
        if (!njEnsure(2) || nj.pos[0] != 0xFF) return NJ_SYNTAX_ERROR;
        const unsigned char marker = nj.pos[1];
        njSkip(2);
        switch (marker) {
            case 0xC0: njDecodeSOF();  break;
            case 0xC4: njDecodeDHT();  break;
            case 0xDB: njDecodeDQT();  break;
            case 0xDD: njDecodeDRI();  break;
            case 0xDA:
                if (nj_stream) njDecodeScan(1);
                else njDecodeScan(0);
                break;
            case 0xFE: njSkipMarker(); break;
            default:
                if ((marker & 0xF0) == 0xE0)
                    njSkipMarker();
                else
                    return NJ_UNSUPPORTED;
        }
    }
    if (nj.error != __NJ_FINISHED) return nj.error;
    nj.error = NJ_OK;
    if (!nj_stream && !nj_planes) njConvert();
    return nj.error;
}

nj_result_t njDecode(const void *jpeg, const int size) {
    return njDecodeInput(jpeg, size);
}

nj_result_t njDecodeStream(int size, nj_read_at_t read, nj_rgb_row_t row,
                           void *opaque, unsigned maxPixels) {
    nj_stream_t stream = { .read = read, .row = row, .opaque = opaque,
                           .size = size, .remaining = size, .maxPixels = maxPixels };
    njSetScale(0);
    nj_stream = &stream;
    const nj_result_t result = njDecodeInput(0, size);
    for (int i = 0; i < 3; ++i)
        if (stream.chroma[i]) njFreeMem(stream.chroma[i]);
    nj_stream = 0;
    return result;
}

nj_result_t njDecodePlaneStream(int size, nj_read_at_t read, nj_plane_row_t row,
                                void *opaque, unsigned maxPixels) {
    nj_stream_t stream = { .read = read, .planes = row, .opaque = opaque,
                           .size = size, .remaining = size, .maxPixels = maxPixels };
    njSetScale(1);
    nj_stream = &stream;
    const nj_result_t result = njDecodeInput(0, size);
    nj_stream = 0;
    return result;
}

int njHasPairedChroma(void) {
    if (nj.ncomp == 1) return 1;
    return nj.ncomp == 3 && nj.comp[1].width == nj.comp[2].width &&
           nj.comp[1].height == nj.comp[2].height && nj.comp[1].stride == nj.comp[2].stride;
}

int njGetWidth(void)            { return nj.width; }
int njGetHeight(void)           { return nj.height; }
int njIsColor(void)             { return (nj.ncomp != 1); }
unsigned char* njGetImage(void) { return (nj.ncomp == 1) ? nj.comp[0].pixels : nj.rgb; }
int njGetImageSize(void)        { return nj.width * nj.height * nj.ncomp; }

#endif // _NJ_INCLUDE_HEADER_ONLY
