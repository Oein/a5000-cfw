// a5000 in-process Media backend (route (b)) -- the device-side gallery behind the
// uicore playback screen (uicore/src/ui/screens/playback.cpp -> Media interface).
//
// WHAT THIS IS
// ============
// The stock camera's playback is a separate media subsystem (FactoryPlayer 0x0070,
// stillPlay; re/ledger.tsv L022) driven through the engine's ModelManager. In the
// emulator that whole PLAY path hangs (the camera-mode EE_STOP completion never
// arrives because the SA DSP is not modelled -- emulator/docs/RE_SD_MEDIA_SERVICE.md
// and RE_PLAYBACK_SWITCH.md). It is also brick-sensitive to drive from our process.
// So, exactly as L022 sanctions ("the basic gallery can be replaced by direct DCIM
// JPEG/ARW decode from SD, the previous-app method"), this backend READS the DCF tree
// off the card filesystem and decodes thumbnails itself. It never touches the stock
// media subsystem, never writes/deletes anything (remove() left unsupported), reads
// only the APP1/SOF head of each file, and decodes only small bitmaps -- so it is
// READ-ONLY, RAM-bounded and brick-safe (reboot/undeploy = pure stock).
//
// PATH (device vs emulator)
// -------------------------
// The DCF root is resolved from A5K_UI_DCIM, else the real card mount
// /android/mnt/sdcard/DCIM, else the RAM tmpfs /android/a5k/DCIM (the emulator
// verification drop). The gallery logic is identical, only the directory differs.
//
// SPEED + RAM (device: ~10 MB free, SD is FUSE/slow)
// --------------------------------------------------
//  * The full-screen view decodes the 1920x1080 preview that the camera stores in every file: the
//    second MPF image of a JPEG, the IFD0 preview of an ARW. It is decoded at half size, which
//    keeps the peak near 3 MB. Without a preview the thumbnail is used.
//  * Thumbnails come from the EXIF embedded thumbnail (IFD1 JPEGInterchangeFormat, a
//    ~160x120 baseline JPEG inside APP1) -- so a 6000x4000 24 MP still never fully
//    decodes. Only that tiny JPEG is decoded (NanoJPEG).
//  * I/O is SEGMENT-STREAMED: we walk the JPEG markers with lseek, read ONLY the APP1
//    (Exif) body (<=64 KB, holds the thumbnail + the dimensions + the date) and stop at
//    the scan -- instead of slurping a fixed 160 KB head. Non-JPEG/SOF bodies are
//    skipped, not read. Original W/H and the capture date come straight out of EXIF
//    (PixelXDimension / DateTimeOriginal), so no deep read is needed.
//  * The screen caches decoded thumbnails. NanoJPEG's small lookup tables are
//    part of its context and never occupy the plane buffers.
//  * A file with NO EXIF thumbnail falls back to decoding the MAIN image, but only when
//    provably small (file <= kMainMaxFile AND dims <= kMainMaxPix); otherwise the cell
//    stays the placeholder grey (honest, never an OOM).
//
// RAW+JPEG dedup: a RAW+JPEG shot writes DSCxxxxx.ARW AND DSCxxxxx.JPG. When both share
// a basename in the same folder we keep only the JPG (fast real thumbnail) and hide the
// ARW; a lone ARW stays listed and shows its own embedded JPEGs.
//
// This file includes no im.elf internals and no uicore internals beyond platform.h.
#include "uicore/platform.h"
#include "uicore/log.h"
#include "nanojpeg.h"
#include "avchd_thumb.h"
#include "card_read.h"
#include "kept_buffers.h"

#include <dirent.h>
#include <pthread.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <ctype.h>
#include <stddef.h>
#include <sys/stat.h>
#include <time.h>

namespace {

using namespace uicore;

// ---- bounds (RAM safety) --------------------------------------------------
enum {
    kMaxEntries   = 4000,            // DCF cap
    kApp1Max      = 68 * 1024,       // EXIF APP1 body cap (JPEG segment len is 16-bit)
    kThumbMaxBytes= 128 * 1024,      // sanity cap on an embedded thumbnail JPEG
    kPrevMaxBytes = 2 * 1024 * 1024, // ...and on the embedded full-screen preview
    kMainMaxFile  = 2 * 1024 * 1024, // only full-decode a MAIN image when the file is this small
    kMainMaxPix   = 1200000          // ...and its dims are <= this (~1.2 MP -> <=3.6 MB RGB)
};

KeptBuffers g_kept;
pthread_mutex_t g_keptMutex = PTHREAD_MUTEX_INITIALIZER;
void *keptGet(size_t n) {
    pthread_mutex_lock(&g_keptMutex);
    void *p = g_kept.get(n);
    pthread_mutex_unlock(&g_keptMutex);
    return p;
}
void keptPut(void *p) {
    pthread_mutex_lock(&g_keptMutex);
    g_kept.put(p);
    pthread_mutex_unlock(&g_keptMutex);
}

__thread int *previewCancel;
int previewCancelled() {
    return previewCancel && __sync_fetch_and_add(previewCancel, 0);
}
void decodeBeat() {
    if (!previewCancel) uicore::beat();
}
struct PreviewReader {
    int fd;
    ssize_t operator()(unsigned char *b, size_t n, off_t at) const {
        return previewCancelled() ? -1 : pread(fd, b, n, at);
    }
};
bool readImage(int fd, unsigned char *b, size_t n, off_t at) {
    return readChunks(PreviewReader{fd}, b, n, at, decodeBeat);
}
// Half-size Y, Cb and Cr plus a single shared input/output buffer.
// Once the entropy scan finishes, conversion can overwrite the compressed
// bytes. The common 1920x1080 camera preview needs 2,580,480 bytes in all.
enum { kPreviewBytes = 800 * 480 * 4 };
void keepDecodeBuffers() {
    static bool done = false;
    if (done) return;
    done = true;
    g_kept.add(960 * 544); g_kept.add(480 * 544); g_kept.add(480 * 544);
    g_kept.add(kPreviewBytes);
    njSetAlloc(keptGet, keptPut);
    njInit();
}

static long nowMs() {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

struct Entry {
    char path[256];
    char name[16];
    char folder[12];
    int  folderNo, fileNo;
    bool movie, raw, dead;          // dead = deduped (ARW hidden behind a JPG)
    // lazily filled by info():
    bool   meta;
    bool   panorama;
    long   mtime;                   // 0 = not read yet (only movies and their neighbours need it)
    int    w, h;
    unsigned size;
    int    year, mon, day, hour, min, sec;
};

// What one streamed pass over a JPEG/ARW head yields.
struct JpegMeta {
    unsigned char *app1;    // malloc'd Exif APP1 body ("Exif\0\0" + TIFF...) or 0; for an ARW the same layout
    int            app1len;
    int            sofW, sofH;
    unsigned       thO, thL; // IFD1 thumbnail: offset (TIFF-relative) + length
    unsigned       pvO, pvL; // full-screen preview JPEG: file offset + length, 0 = none
    unsigned       exW, exH; // EXIF PixelXDimension / ImageWidth
    unsigned       orientation, thumbnailOrientation; // IFD0, IFD1
    bool           a5000;
    bool           panorama;
    char           date[20]; // "YYYY:MM:DD HH:MM:SS" or ""
};

// ======================= EXIF (TIFF) IFD reader ==============================
static unsigned rd16(const unsigned char *p, bool be) { return be ? (p[0] << 8) | p[1] : (p[1] << 8) | p[0]; }
static unsigned rd32(const unsigned char *p, bool be) {
    return be ? ((unsigned)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]
              : ((unsigned)p[3] << 24) | (p[2] << 16) | (p[1] << 8) | p[0];
}

static bool sonySweepPanorama(const unsigned char *note, unsigned size, bool be) {
    static const char header[] = "SONY DSC \0\0\0";
    const unsigned headerSize = sizeof header - 1;
    if (size < headerSize + 2 || memcmp(note, header, headerSize)) return false;
    unsigned entries = rd16(note + headerSize, be);
    if (entries > (size - headerSize - 2) / 12) return false;
    const unsigned char *field = note + headerSize + 2;
    for (unsigned i = 0; i < entries; ++i, field += 12) {
        if (rd16(field, be) == 0xb041 && rd16(field + 2, be) == 3 && rd32(field + 4, be) == 1)
            return rd16(field + 8, be) == 34; // Sony ExposureMode: Sweep Panorama.
    }
    return false;
}

// Parse one IFD at buf[ifd] (tiff base = buf[0], length n). Collects, where present:
//  thumbnail (0x0201/0x0202), Exif sub-IFD ptr (0x8769), date (0x9003/0x0132),
//  dims (0xA002/0xA003 PixelXY, else 0x0100/0x0101 ImageWidth/Length). Returns next IFD.
static unsigned exifIfd(const unsigned char *buf, int n, unsigned ifd, bool be,
                        JpegMeta *m, unsigned *exifSub, unsigned *orientation) {
    if (ifd > (unsigned)n || (unsigned)n - ifd < 2) return 0;
    unsigned cnt = rd16(buf + ifd, be), e = ifd + 2;
    for (unsigned i = 0; i < cnt; i++, e += 12) {
        if (e + 12 > (unsigned)n) return 0;
        unsigned tag = rd16(buf + e, be), typ = rd16(buf + e + 2, be), num = rd32(buf + e + 4, be);
        const unsigned char *vp = buf + e + 8;
        switch (tag) {
            case 0x0110: {
                static const char model[] = "ILCE-5000";
                unsigned off = rd32(vp, be);
                if (exifSub && typ == 2 && num == sizeof model &&
                    off <= (unsigned)n && num <= (unsigned)n - off &&
                    !memcmp(buf + off, model, sizeof model)) m->a5000 = true;
                break;
            }
            case 0x0112:
                if (orientation && typ == 3 && num == 1) {
                    unsigned value = rd16(vp, be);
                    if (value >= 1 && value <= 8) *orientation = value;
                }
                break;
            case 0x0201: m->thO = rd32(vp, be); break;
            case 0x0202: m->thL = rd32(vp, be); break;
            case 0x8769: if (exifSub) *exifSub = rd32(vp, be); break;
            case 0x927C: {
                unsigned note = rd32(vp, be);
                if (typ == 7 && note <= (unsigned)n && num <= (unsigned)n - note)
                    m->panorama |= sonySweepPanorama(buf + note, num, be);
                break;
            }
            case 0xA002: m->exW = (typ == 3) ? rd16(vp, be) : rd32(vp, be); break;  // PixelXDimension
            case 0xA003: m->exH = (typ == 3) ? rd16(vp, be) : rd32(vp, be); break;  // PixelYDimension
            case 0x0100: if (!m->exW) m->exW = (typ == 3) ? rd16(vp, be) : rd32(vp, be); break; // ImageWidth
            case 0x0101: if (!m->exH) m->exH = (typ == 3) ? rd16(vp, be) : rd32(vp, be); break; // ImageLength
            case 0x9003: case 0x0132:
                if (typ == 2 && num >= 19 && !m->date[0]) {
                    unsigned off = rd32(vp, be);
                    if (off <= (unsigned)n && (unsigned)n - off >= 19) {
                        memcpy(m->date, buf + off, 19);
                        m->date[19] = 0;
                    }
                }
                break;
            default: break;
        }
    }
    if (e + 4 > (unsigned)n) return 0;
    return rd32(buf + e, be);
}

static void parseExifBody(const unsigned char *app1, int len, JpegMeta *m) {
    // TIFF offsets start immediately after the Exif signature.
    if (!app1 || len < 14 || memcmp(app1, "Exif\0\0", 6)) return;
    const unsigned char *t = app1 + 6; int tn = len - 6;
    if (tn <= 8) return;
    bool be = (t[0] == 'M');
    if ((be && t[1] != 'M') || (!be && (t[0] != 'I' || t[1] != 'I')) || rd16(t + 2, be) != 42) return;
    unsigned ifd0 = rd32(t + 4, be), exifSub = 0;
    unsigned ifd1 = exifIfd(t, tn, ifd0, be, m, &exifSub, &m->orientation);
    if (m->thL) { m->pvO = m->thO; m->pvL = m->thL; m->thO = m->thL = 0; }   // ARW: IFD0 names the preview
    if (exifSub) exifIfd(t, tn, exifSub, be, m, 0, 0);       // PixelXY / DateTimeOriginal
    if (ifd1) exifIfd(t, tn, ifd1, be, m, 0, &m->thumbnailOrientation);
}

static unsigned embeddedOrientation(const unsigned char *jpeg, int size) {
    if (size < 4 || jpeg[0] != 0xff || jpeg[1] != 0xd8) return 0;
    for (int at = 2; at + 4 <= size;) {
        if (jpeg[at++] != 0xff) break;
        if (jpeg[at] == 0xff) continue;
        unsigned marker = jpeg[at++];
        if (marker == 0xd9 || marker == 0xda) break;
        if (marker == 0x01 || (marker >= 0xd0 && marker <= 0xd7)) continue;
        int length = rd16(jpeg + at, true);
        if (length < 2 || length > size - at) break;
        if (marker == 0xe1) {
            JpegMeta own = {};
            parseExifBody(jpeg + at + 2, length - 2, &own);
            if (own.orientation) return own.orientation;
        }
        at += length;
    }
    return 0;
}

// The second image of the multi-picture index (APP2 "MPF\0" + TIFF) is the 1920x1080 preview.
// Offsets count from the TIFF header, which is at file offset `base`.
static void parseMpf(const unsigned char *t, int n, off_t base, JpegMeta *m) {
    if (n < 8) return;
    bool be = (t[0] == 'M');
    unsigned ifd = rd32(t + 4, be);
    if (ifd > (unsigned)n || ifd + 2 > (unsigned)n) return;
    unsigned cnt = rd16(t + ifd, be), e = ifd + 2;
    for (unsigned i = 0; i < cnt && e + 12 <= (unsigned)n; i++, e += 12) {
        if (rd16(t + e, be) != 0xB002) continue;
        unsigned len = rd32(t + e + 4, be), at = rd32(t + e + 8, be);
        if (len < 32 || at > (unsigned)n || at + 32 > (unsigned)n) return;
        m->pvL = rd32(t + at + 16 + 4, be);
        m->pvO = (unsigned)base + rd32(t + at + 16 + 8, be);
        return;
    }
}

// An ARW is a plain TIFF file. Its head goes into app1 behind a made-up Exif mark, so that the
// offsets of parseExif() stay valid.
static void readArwHead(int fd, JpegMeta *m) {
    unsigned char *a = (unsigned char *)malloc(6 + kApp1Max);
    if (!a) return;
    memcpy(a, "Exif\0\0", 6);
    int got = (int)pread(fd, a + 6, kApp1Max, 0);
    if (got < 16) { free(a); return; }
    m->app1 = a; m->app1len = 6 + got;
    parseExifBody(m->app1, m->app1len, m);
}

// Stream the JPEG/ARW markers from fd: read only segment headers (lseek over bodies),
// capture the Exif APP1 body and the first SOF dims, stop at SOS. Minimal I/O.
static void streamJpeg(int fd, JpegMeta *m) {
    memset(m, 0, sizeof *m);
    unsigned char h[4];
    if (pread(fd, h, 4, 0) != 4) return;
    if (!memcmp(h, "II*\0", 4) || !memcmp(h, "MM\0*", 4)) { readArwHead(fd, m); return; }
    if (h[0] != 0xFF || h[1] != 0xD8) return;                              // SOI
    off_t p = 2;
    for (int guard = 0; guard < 64; guard++) {
        if (pread(fd, h, 4, p) != 4) break;
        if (h[0] != 0xFF) break;
        unsigned mk = h[1];
        if (mk == 0xD9 || mk == 0xDA) break;                               // EOI / SOS
        if (mk == 0x01 || (mk >= 0xD0 && mk <= 0xD7)) { p += 2; continue; } // standalone
        int seg = (h[2] << 8) | h[3];                                       // length incl. the 2 bytes
        int blen = seg - 2; off_t body = p + 4;
        if (blen < 0) break;
        if (mk == 0xE1 && blen >= 14 && !m->app1) {                         // APP1: maybe Exif
            int want = blen < kApp1Max ? blen : kApp1Max;
            unsigned char *a = (unsigned char *)malloc(want);
            if (a) {
                if (pread(fd, a, want, body) == want && !memcmp(a, "Exif\0\0", 6)) { m->app1 = a; m->app1len = want; }
                else free(a);
            }
        } else if (mk == 0xE2 && blen >= 12 && !m->pvL) {                   // APP2: maybe MPF
            unsigned char s[256]; int want = blen < (int)sizeof s ? blen : (int)sizeof s;
            if (pread(fd, s, want, body) == want && !memcmp(s, "MPF\0", 4)) parseMpf(s + 4, want - 4, body + 4, m);
        } else if ((mk == 0xC0 || mk == 0xC1 || mk == 0xC2) && blen >= 5) { // SOF -> dims
            unsigned char s[5];
            if (pread(fd, s, 5, body) == 5) { m->sofH = (s[1] << 8) | s[2]; m->sofW = (s[3] << 8) | s[4]; }
        }
        p = body + blen;
    }
    parseExifBody(m->app1, m->app1len, m);
}

static void freeMeta(JpegMeta *m) { if (m->app1) { free(m->app1); m->app1 = 0; } }

// ======================= decode glue (NanoJPEG -> RGBA, bounded) ==============
struct RgbaOrientation {
    int w, h;
    ptrdiff_t first, xStep, yStep; // pixel offsets in the oriented output
};

static void fitImage(int *w, int *h, int maxW, int maxH, unsigned orientation) {
    if (orientation >= 5) {
        int limit = maxW; maxW = maxH; maxH = limit;
    }
    if (*w > maxW) { *h = (int)((long)*h * maxW / *w); *w = maxW; }
    if (*h > maxH) { *w = (int)((long)*w * maxH / *h); *h = maxH; }
    if (*w < 1) *w = 1;
    if (*h < 1) *h = 1;
}

static RgbaOrientation orientRgba(int w, int h, unsigned orientation) {
    ptrdiff_t row = w, column = h;
    switch (orientation) {
        case 2: return (RgbaOrientation){w, h, row - 1, -1, row};
        case 3: return (RgbaOrientation){w, h, row * h - 1, -1, -row};
        case 4: return (RgbaOrientation){w, h, row * (h - 1), 1, -row};
        case 5: return (RgbaOrientation){h, w, 0, column, 1};
        case 6: return (RgbaOrientation){h, w, column - 1, column, -1};
        case 7: return (RgbaOrientation){h, w, column * w - 1, -column, -1};
        case 8: return (RgbaOrientation){h, w, column * (w - 1), -column, 1};
        default: return (RgbaOrientation){w, h, 0, 1, row};
    }
}

// Decode the baseline JPEG in [jpg,len] and box-downscale into a fresh RGBA buffer
// no larger than maxW x maxH (aspect preserved). Returns false on any failure.
static bool decodeToRgba(const unsigned char *jpg, int len, int maxW, int maxH,
                         MediaImage *out, unsigned orientation = 1) {
    njSetRowHook(decodeBeat);
    njInit();
    njSetScale(0); njSetPlanes(0);
    if (njDecode(jpg, len) != NJ_OK) { njDone(); return false; }
    int sw = njGetWidth(), sh = njGetHeight();
    const unsigned char *src = njGetImage();
    int comp = njIsColor() ? 3 : 1;
    if (sw <= 0 || sh <= 0 || !src) { njDone(); return false; }
    int dw = sw, dh = sh;
    fitImage(&dw, &dh, maxW, maxH, orientation);
    RgbaOrientation layout = orientRgba(dw, dh, orientation);
    // A thumbnail can outlive the decoder. Never pin a reserved Y/Cb/Cr
    // plane as a small cached image while the full preview needs the pool.
    unsigned char *px = (unsigned char *)malloc((size_t)dw * dh * 4);
    if (!px) { njDone(); return false; }
    for (int y = 0; y < dh; y++) {
        int sy0 = (int)((long)y * sh / dh), sy1 = (int)((long)(y + 1) * sh / dh);
        if (sy1 <= sy0) sy1 = sy0 + 1; if (sy1 > sh) sy1 = sh;
        ptrdiff_t row = layout.first + y * layout.yStep;
        if (previewCancelled()) { keptPut(px); njDone(); return false; }
        decodeBeat();                          // 8 rows of a new buffer once took 12 s (input/0004 s5.4)
        if (sw == dw && sh == dh) {
            // Camera thumbnails normally fit unchanged. Avoid five software
            // divisions per pixel on ARMv7 when the box is a single sample.
            const unsigned char *in = src + (size_t)y * sw * comp;
            for (int x = 0; x < dw; ++x, in += comp) {
                unsigned char *o = px + 4 * (row + x * layout.xStep);
                o[0] = in[0];
                o[1] = comp == 3 ? in[1] : in[0];
                o[2] = comp == 3 ? in[2] : in[0];
                o[3] = 255;
            }
            continue;
        }
        for (int x = 0; x < dw; x++) {
            unsigned char *o = px + 4 * (row + x * layout.xStep);
            int sx0 = (int)((long)x * sw / dw), sx1 = (int)((long)(x + 1) * sw / dw);
            if (sx1 <= sx0) sx1 = sx0 + 1; if (sx1 > sw) sx1 = sw;
            unsigned r = 0, g = 0, b = 0, cnt = 0;
            for (int yy = sy0; yy < sy1; yy++) {
                const unsigned char *sp = src + ((size_t)yy * sw + sx0) * comp;
                for (int xx = sx0; xx < sx1; xx++, sp += comp) {
                    if (comp == 3) { r += sp[0]; g += sp[1]; b += sp[2]; }
                    else           { r += sp[0]; g += sp[0]; b += sp[0]; }
                    cnt++;
                }
            }
            if (!cnt) cnt = 1;
            o[0] = (unsigned char)(r / cnt); o[1] = (unsigned char)(g / cnt);
            o[2] = (unsigned char)(b / cnt); o[3] = 255;
        }
    }
    njDone();
    out->w = layout.w; out->h = layout.h; out->px = px;
    return true;
}

// The 1920x1080 preview: decoded at half size, then averaged down to maxW x maxH straight from the
// Y, Cb and Cr planes. The caller transfers the input allocation only on success.
static inline unsigned char clip8(int v) { return v < 0 ? 0 : v > 255 ? 255 : (unsigned char)v; }
static bool decodePreview(unsigned char *jpg, int len, size_t capacity, int maxW, int maxH,
                          MediaImage *out, unsigned orientation) {
    njSetRowHook(decodeBeat);                // this takes long enough for the heartbeat (input/0004)
    njInit();
    njSetScale(1); njSetPlanes(1);
    int w, h, st, cw = 0, ch = 0, cst = 0;
    const unsigned char *py = 0, *pb = 0, *pr = 0;
    if (njDecode(jpg, len) == NJ_OK && (py = njGetPlane(0, &w, &h, &st)) != 0) {
        pb = njGetPlane(1, &cw, &ch, &cst); pr = njGetPlane(2, &cw, &ch, &cst);
    }
    if (!py || w < 1 || h < 1) { njDone(); return false; }
    int dw = w, dh = h;
    fitImage(&dw, &dh, maxW, maxH, orientation);
    RgbaOrientation layout = orientRgba(dw, dh, orientation);
    // The preview is reused across fit and zoom. Scale and chroma offsets repeat on each row.
    struct SampleColumn { unsigned short first, end, chroma; };
    const int kMaxPreviewWidth = 1280;
    if (dw > kMaxPreviewWidth) { njDone(); return false; }
    SampleColumn columns[kMaxPreviewWidth];
    for (int x = 0; x < dw; ++x) {
        const int first = x * w / dw;
        int end = (x + 1) * w / dw;
        if (end <= first) end = first + 1;
        columns[x].first = first;
        columns[x].end = end;
        columns[x].chroma = first * cw / w;
    }
    if ((size_t)dw * dh * 4 > capacity) { njDone(); return false; }
    unsigned char *px = jpg; // njDecode finished. All samples are in separate planes.
    for (int y = 0; y < dh; y++) {
        int sy0 = (int)((long)y * h / dh), sy1 = (int)((long)(y + 1) * h / dh);
        if (sy1 <= sy0) sy1 = sy0 + 1;
        const unsigned char *cb = pb ? pb + (size_t)(sy0 * ch / h) * cst : 0, *cr = pr ? pr + (size_t)(sy0 * ch / h) * cst : 0;
        ptrdiff_t row = layout.first + y * layout.yStep;
        if (previewCancelled()) { njDone(); return false; }
        decodeBeat();                          // 8 rows of a new buffer once took 12 s (input/0004 s5.4)
        for (int x = 0; x < dw; x++) {
            unsigned char *o = px + 4 * (row + x * layout.xStep);
            const SampleColumn &col = columns[x];
            int sum = 0;
            for (int yy = sy0; yy < sy1; yy++)
                for (int xx = col.first; xx < col.end; xx++) sum += py[(size_t)yy * st + xx];
            const int count = (sy1 - sy0) * (col.end - col.first);
            const int yScaled = count == 1 ? sum << 8 : count == 2 ? sum << 7 :
                                count == 4 ? sum << 6 : (sum << 8) / count;
            int Y = yScaled + 128, u = 0, v = 0;
            if (cb && cr) { u = cb[col.chroma] - 128; v = cr[col.chroma] - 128; }
            o[0] = clip8((Y + 359 * v) >> 8);
            o[1] = clip8((Y - 88 * u - 183 * v) >> 8);
            o[2] = clip8((Y + 454 * u) >> 8);
            o[3] = 255;
        }
    }
    njDone();
    out->w = layout.w; out->h = layout.h; out->px = px;
    return true;
}

// ======================= the Media provider ==================================
class InprocMedia : public Media {
public:
    explicit InprocMedia(const char *root)
        : previewActive_(false), previewDone_(0), previewCancel_(0), previewIndex_(-1),
          previewW_(0), previewH_(0), previewThumb_(false), n_(0) {
        memset(&previewImage_, 0, sizeof previewImage_);
        strncpy(root_, root, sizeof root_ - 1); root_[sizeof root_ - 1] = 0;
        a5kinproc::avchdStep = decodeBeat;
        keepDecodeBuffers();
        scan(root_);
    }
    ~InprocMedia() { cancelPreview(true); g_kept.clear(); }                      // the gallery is closed: no image is in use

    // pictures taken in this session (stock capture) appear when the gallery opens again (boot/0029 s5)
    void refresh() { cancelPreview(true); n_ = 0; scan(root_); }

    int  count() { return n_; }

    int  find(const MediaEntry &w) {                       // from the listing, no file is opened
        for (int i = 0; i < n_; i++)
            if (ent_[i].movie == w.movie && ent_[i].folderNo == w.folderNo && ent_[i].fileNo == w.fileNo &&
                !strncmp(ent_[i].name, w.name, sizeof w.name - 1) && !strncmp(ent_[i].folder, w.folder, sizeof w.folder - 1)) return i;
        return -1;
    }

    bool canPrefetch() const { return true; }

    bool info(int i, MediaEntry *e) {
        if (i < 0 || i >= n_) return false;
        if (!ent_[i].meta) fillMeta(ent_[i]);
        return describe(i, e);
    }

    bool describe(int i, MediaEntry *e) {
        if (i < 0 || i >= n_) return false;
        const Entry &en = ent_[i];
        memset(e, 0, sizeof *e);
        strncpy(e->name, en.name, sizeof e->name - 1);
        strncpy(e->folder, en.folder, sizeof e->folder - 1);
        e->folderNo = en.folderNo; e->fileNo = en.fileNo;
        e->w = en.w; e->h = en.h; e->size = en.size;
        e->year = en.year; e->mon = en.mon; e->day = en.day;
        e->hour = en.hour; e->min = en.min; e->sec = en.sec;
        e->movie = en.movie; e->raw = en.raw; e->prot = false; e->panorama = en.panorama;
        e->durationSec = 0;
        return true;
    }

    bool stockPosition(int i, int mode, int *group, int *item) {
        if (i < 0 || i >= n_) return false;
        const Entry &e = ent_[i];
        struct stat st;
        if (stat(e.path, &st) != 0 || !S_ISREG(st.st_mode)) return false;
        if (mode == 2) return a5kinproc::avchdPosition(e.path, group, item);

        char folder[sizeof e.path];
        snprintf(folder, sizeof folder, "%s", e.path);
        char *slash = strrchr(folder, '/');
        if (!slash || !e.folderNo || e.fileNo < 1 || e.fileNo > 9999) return false;
        *slash = 0;
        const char *name = strrchr(folder, '/');
        if (!name) return false;
        char parent[sizeof e.path];
        snprintf(parent, sizeof parent, "%.*s", (int)(name - folder), folder);
        const char *kind = strrchr(parent, '/');
        if (!kind || strcmp(kind + 1, mode == 1 ? "MP_ROOT" : "DCIM")) return false;
        DIR *d = opendir(parent);
        if (!d) return false;
        *group = 1;
        for (dirent *de; (de = readdir(d));) {
            int no;
            if (!isDcfFolder(de->d_name, &no) || no >= e.folderNo) continue;
            char path[sizeof parent + 256];
            snprintf(path, sizeof path, "%s/%s", parent, de->d_name);
            if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) ++*group;
        }
        closedir(d);

        d = opendir(folder);
        if (!d) return false;
        bool seen[10000] = {};
        *item = 1;
        for (dirent *de; (de = readdir(d));) {
            const char *f = de->d_name;
            if (mode == 1 ? !hasExt(f, ".MP4") :
                !(hasExt(f, ".ARW") || hasExt(f, ".JPG") || hasExt(f, ".JPEG"))) continue;
            int no = fileNoOf(f);
            if (no < 1 || no >= e.fileNo || seen[no]) continue;
            char path[sizeof folder + 256];
            snprintf(path, sizeof path, "%s/%s", folder, f);
            if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) continue;
            seen[no] = true;
            ++*item;
            if ((*item & 15) == 0) uicore::beat();
        }
        closedir(d);
        return true;
    }

    PreviewState preview(int i, int maxW, int maxH, bool thumb, MediaImage *out) {
        if (i < 0 || i >= n_) return PREVIEW_MISSING;
        if (previewActive_) {
            if (previewIndex_ != i || previewW_ != maxW || previewH_ != maxH || previewThumb_ != thumb ||
                __sync_fetch_and_add(&previewCancel_, 0)) {
                cancelPreview(false);
                if (previewActive_) return PREVIEW_LOADING;
            } else {
                if (!__sync_fetch_and_add(&previewDone_, 0)) return PREVIEW_LOADING;
                finishPreview();
                *out = previewImage_;
                previewImage_.px = 0;
                return out->px ? PREVIEW_READY : PREVIEW_MISSING;
            }
        }
        previewIndex_ = i;
        // The worker owns this copy until join. It can parse EXIF without
        // racing the input thread's explicit info or stock-position query.
        previewEntry_ = ent_[i];
        previewW_ = maxW;
        previewH_ = maxH;
        previewThumb_ = thumb;
        previewDone_ = previewCancel_ = 0;
        pthread_attr_t attr;
        if (pthread_attr_init(&attr) != 0) return PREVIEW_MISSING;
        pthread_attr_setstacksize(&attr, 128 * 1024);
        const int started = pthread_create(&previewThread_, &attr, loadPreview, this);
        pthread_attr_destroy(&attr);
        if (started != 0) return PREVIEW_MISSING;
        previewActive_ = true;
        return PREVIEW_LOADING;
    }

    void cancelPreview(bool wait) {
        if (!previewActive_) return;
        __sync_lock_test_and_set(&previewCancel_, 1);
        if (!wait && !__sync_fetch_and_add(&previewDone_, 0)) return;
        finishPreview();
        release(&previewImage_);
    }

    bool load(int i, int maxW, int maxH, bool thumb, MediaImage *out) {
        if (i < 0 || i >= n_) return false;
        cancelPreview(false);
        if (previewActive_) return false;
        return loadEntry(ent_[i], maxW, maxH, thumb, out);
    }

private:
    static void *loadPreview(void *arg) {
        InprocMedia *m = static_cast<InprocMedia *>(arg);
        previewCancel = &m->previewCancel_;
        njSetCancelHook(previewCancelled);
        loadEntry(m->previewEntry_, m->previewW_, m->previewH_, m->previewThumb_, &m->previewImage_);
        njSetCancelHook(0);
        previewCancel = 0;
        __sync_lock_test_and_set(&m->previewDone_, 1);
        return 0;
    }

    void finishPreview() {
        pthread_join(previewThread_, 0);
        if (!previewCancel_ && previewEntry_.meta && !ent_[previewIndex_].meta)
            ent_[previewIndex_] = previewEntry_;
        previewActive_ = false;
    }

    // Stills use the embedded preview or EXIF thumbnail. Movies use their sidecar or AV index.
    static bool loadEntry(Entry &en, int maxW, int maxH, bool thumb, MediaImage *out) {
        if (maxW < 4 || maxH < 4 || !out) return false;
        out->px = 0; out->w = out->h = 0;
        if (previewCancelled()) return false;
        long t0 = nowMs(), readMs = 0;
        if (en.movie) {
            bool got = loadThm(en.path, maxW, maxH, out);
            long ms = nowMs() - t0;
            if (ms >= 1500) uicore::logf("media: slow load %s %ld ms", en.name, ms);
            return got;
        }

        int fd = open(en.path, O_RDONLY);
        if (fd < 0) return false;
        decodeBeat();
        long openMs = nowMs() - t0;
        JpegMeta m; streamJpeg(fd, &m);
        if (!en.meta && !previewCancelled()) {
            struct stat st;
            if (fstat(fd, &st) == 0) en.size = (unsigned)st.st_size;
            setMeta(en, m);
        }
        decodeBeat();
        long headMs = nowMs() - t0;

        bool ok = false;
        // --- full-screen view: the embedded preview ---
        if (!thumb && m.pvL > 4 && m.pvL <= kPrevMaxBytes) {
            size_t capacity = (size_t)maxW * maxH * 4;
            if (capacity < kPreviewBytes) capacity = kPreviewBytes;
            if (capacity < m.pvL) capacity = m.pvL;
            unsigned char *pv = (unsigned char *)keptGet(capacity);
            if (pv) {
                if (readImage(fd, pv, m.pvL, m.pvO)) {
                    readMs = nowMs() - t0 - headMs;
                    unsigned orientation = embeddedOrientation(pv, (int)m.pvL);
                    // A5000 preview pixels stay on the file's original axes.
                    if (!orientation && m.a5000) orientation = m.orientation;
                    ok = decodePreview(pv, (int)m.pvL, capacity, maxW, maxH, out, orientation);
                }
                if (!ok) keptPut(pv);
            }
        }
        // --- grid, or no preview: the EXIF embedded thumbnail ---
        unsigned tiffSize = m.app1len >= 6 ? (unsigned)m.app1len - 6 : 0;
        if (!ok && !previewCancelled() && m.app1 && m.thL >= 3 && m.thL <= kThumbMaxBytes &&
            m.thO <= tiffSize && m.thL <= tiffSize - m.thO) {
            const unsigned char *tj = m.app1 + 6 + m.thO;      // TIFF base = app1+6
            if (tj[0] == 0xFF && tj[1] == 0xD8) {
                unsigned orientation = embeddedOrientation(tj, (int)m.thL);
                if (!orientation) orientation = m.thumbnailOrientation;
                if (!orientation && m.a5000) orientation = m.orientation;
                ok = decodeToRgba(tj, (int)m.thL, maxW, maxH, out, orientation);
            }
        }
        // --- fallback: decode the MAIN image, only when provably small ---
        if (!ok && !previewCancelled() && !en.raw) {
            int w = m.exW ? (int)m.exW : m.sofW, h = m.exH ? (int)m.exH : m.sofH;
            long pix = (long)w * h;
            struct stat st; bool haveSz = (fstat(fd, &st) == 0);
            if (w > 0 && pix > 0 && pix <= kMainMaxPix &&
                haveSz && st.st_size > 0 && st.st_size <= kMainMaxFile) {
                unsigned char *full = (unsigned char *)malloc((size_t)st.st_size);
                if (full) {
                    int fn = (int)st.st_size;
                    if (fn > 4 && readImage(fd, full, (size_t)fn, 0)) ok = decodeToRgba(full, fn, maxW, maxH, out, m.orientation);
                    free(full);
                }
            }
        }
        freeMeta(&m);
        close(fd);
        long all = nowMs() - t0;
        if (all >= 1500) uicore::logf("media: slow load %s %ld ms (open %ld | head %ld | preview read %ld | decode %ld)",
                                      en.name, all, openMs, headMs - openMs, readMs, all - headMs - readMs);
        return ok;
    }

    // MAH0xxxx.MP4 -> MAH0xxxx.THM, a plain 160x120 JPEG the stock writes after the recording
    static bool loadThm(const char *path, int maxW, int maxH, MediaImage *out) {
        if (hasExt(path, ".MTS")) {
            unsigned char *b = (unsigned char *)malloc(a5kinproc::AVCHD_THUMB_MAX);
            int n = b ? a5kinproc::avchdThumb(path, b) : 0;
            bool ok = n > 0 && decodeToRgba(b, n, maxW, maxH, out);
            free(b);
            return ok;
        }
        if (!hasExt(path, ".MP4")) return false;
        char p[sizeof(((Entry *)0)->path)];
        snprintf(p, sizeof p, "%s", path);
        memcpy(p + strlen(p) - 3, "THM", 3);
        int fd = open(p, O_RDONLY);
        if (fd < 0) return false;
        decodeBeat();
        struct stat st;
        bool ok = false;
        if (fstat(fd, &st) == 0 && st.st_size > 4 && st.st_size <= kThumbMaxBytes) {
            unsigned char *b = (unsigned char *)malloc((size_t)st.st_size);
            ok = b && readImage(fd, b, (size_t)st.st_size, 0) && decodeToRgba(b, (int)st.st_size, maxW, maxH, out);
            free(b);
        }
        close(fd);
        return ok;
    }

public:
    void release(MediaImage *img) { if (img && img->px) { keptPut(img->px); img->px = 0; img->w = img->h = 0; } }

    // remove() deliberately NOT overridden: READ-ONLY (brick-safe). The delete UI stays inert.

private:
    pthread_t previewThread_;
    bool previewActive_;
    int previewDone_, previewCancel_;
    int previewIndex_, previewW_, previewH_;
    bool previewThumb_;
    MediaImage previewImage_;
    Entry previewEntry_;
    int   n_;
    char  root_[256];
    Entry ent_[kMaxEntries];

    // ---- enumeration ------------------------------------------------------
    static bool isDcfFolder(const char *d, int *folderNo) {
        if (strlen(d) < 3 || !isdigit((unsigned char)d[0]) || !isdigit((unsigned char)d[1]) || !isdigit((unsigned char)d[2])) return false;
        *folderNo = (d[0] - '0') * 100 + (d[1] - '0') * 10 + (d[2] - '0');
        return true;
    }
    static bool hasExt(const char *name, const char *ext) {
        int ln = (int)strlen(name), le = (int)strlen(ext);
        if (ln < le) return false;
        for (int i = 0; i < le; i++) if (toupper((unsigned char)name[ln - le + i]) != toupper((unsigned char)ext[i])) return false;
        return true;
    }
    static int fileNoOf(const char *name) {
        const char *dot = strrchr(name, '.'); int end = dot ? (int)(dot - name) : (int)strlen(name);
        int i = end; while (i > 0 && isdigit((unsigned char)name[i - 1])) i--;
        int v = 0; for (int k = i; k < end; k++) {
            if (v > 99999) return 0;
            v = v * 10 + (name[k] - '0');
        }
        return v;
    }
    // filename stem (name without the final extension), lower-cased, for dedup
    static void stemOf(const char *name, char *out, int outN) {
        const char *dot = strrchr(name, '.'); int len = dot ? (int)(dot - name) : (int)strlen(name);
        int k = 0; for (; k < len && k < outN - 1; k++) out[k] = (char)tolower((unsigned char)name[k]);
        out[k] = 0;
    }

    void addFile(const char *folder, int folderNo, const char *fname) {
        if (n_ >= kMaxEntries) return;
        bool jpg = hasExt(fname, ".JPG") || hasExt(fname, ".JPEG");
        bool raw = hasExt(fname, ".ARW");
        bool mov = hasExt(fname, ".MP4") || hasExt(fname, ".MTS") || hasExt(fname, ".MOV") || hasExt(fname, ".M2TS");
        if (!jpg && !raw && !mov) return;
        Entry &e = ent_[n_];
        memset(&e, 0, sizeof e);
        snprintf(e.path, sizeof e.path, "%s/%s", folder, fname);
        strncpy(e.name, fname, sizeof e.name - 1);
        strncpy(e.folder, strrchr(folder, '/') ? strrchr(folder, '/') + 1 : folder, sizeof e.folder - 1);
        e.folderNo = folderNo; e.fileNo = fileNoOf(fname);
        e.movie = mov; e.raw = raw;
        n_++;
    }

    void scanFolder(const char *folderPath, int folderNo) {
        DIR *d = opendir(folderPath);
        if (!d) return;
        struct dirent *de;
        while ((de = readdir(d)) && n_ < kMaxEntries) {
            if (de->d_name[0] == '.') continue;
            addFile(folderPath, folderNo, de->d_name);
            if ((n_ & 63) == 63) uicore::beat();
        }
        closedir(d);
        uicore::beat();
    }

    void scan(const char *root) {
        DIR *d = opendir(root);
        if (d) {
            struct dirent *de;
            while ((de = readdir(d))) {
                if (de->d_name[0] == '.') continue;
                int fno = 0;
                if (!isDcfFolder(de->d_name, &fno)) continue;
                char sub[256]; snprintf(sub, sizeof sub, "%s/%s", root, de->d_name);
                struct stat st;
                if (stat(sub, &st) == 0 && S_ISDIR(st.st_mode)) scanFolder(sub, fno);
            }
            closedir(d);
        }
        scanMovies(root);  // A movie-only card may have no DCIM directory.
        int hidden = dedupRawJpeg();
        sortByDcf();
        placeMovies();
        uicore::logf("media: DCIM '%s' -> %d item(s) (%d ARW hidden by JPG), oldest-first", root, liveCount(), hidden);
    }

    // Stock recordings live beside DCIM: MP_ROOT/<nnn>ANV01/*.MP4 and PRIVATE/AVCHD/BDMV/STREAM/*.MTS.
    void scanMovies(const char *root) {
        const char *sl = strrchr(root, '/');
        int len = sl ? (int)(sl - root) : 0;
        char p[256];
        snprintf(p, sizeof p, "%.*s/PRIVATE/AVCHD/BDMV/STREAM", len, root);
        scanFolder(p, 0);
        snprintf(p, sizeof p, "%.*s/MP_ROOT", len, root);
        DIR *d = opendir(p);
        if (!d) return;
        struct dirent *de; int fno;
        while ((de = readdir(d)))
            if (isDcfFolder(de->d_name, &fno)) { char sub[256]; snprintf(sub, sizeof sub, "%s/%s", p, de->d_name); scanFolder(sub, fno); }
        closedir(d);
    }
    static long mtimeOf(Entry &e) {
        struct stat st;
        if (!e.mtime) e.mtime = stat(e.path, &st) == 0 ? (long)st.st_mtime : 1;
        return e.mtime;
    }
    // Movies have their own numbering, so file them between the stills by time. A binary search keeps
    // this to a few stat() calls per movie on a full card.
    void placeMovies() {
        for (int i = 0; i < n_; i++) {
            if (!ent_[i].movie) continue;
            Entry tmp = ent_[i]; long t = mtimeOf(tmp);
            int lo = 0, hi = i;
            while (lo < hi) { int mid = (lo + hi) / 2; if (mtimeOf(ent_[mid]) <= t) lo = mid + 1; else hi = mid; }
            memmove(&ent_[lo + 1], &ent_[lo], (size_t)(i - lo) * sizeof ent_[0]);
            ent_[lo] = tmp;
            uicore::beat();
        }
    }

    // RAW+JPEG dedup: mark an ARW dead when a JPG with the same folder+stem exists.
    int dedupRawJpeg() {
        int hidden = 0;
        for (int i = 0; i < n_; i++) {
            if (!ent_[i].raw || ent_[i].dead) continue;
            if ((i & 63) == 63) uicore::beat();
            char si[64]; stemOf(ent_[i].name, si, sizeof si);
            for (int j = 0; j < n_; j++) {
                if (j == i || ent_[j].raw || ent_[j].movie) continue;
                if (ent_[j].folderNo != ent_[i].folderNo) continue;
                char sj[64]; stemOf(ent_[j].name, sj, sizeof sj);
                if (!strcmp(si, sj)) { ent_[i].dead = true; hidden++; break; }
            }
        }
        // compact out the dead ARW entries
        int w = 0;
        for (int i = 0; i < n_; i++) if (!ent_[i].dead) ent_[w++] = ent_[i];
        n_ = w;
        return hidden;
    }
    int liveCount() const { return n_; }

    static long dcfKey(const Entry &e) { return (e.movie ? 1000000000L : 0) + (long)e.folderNo * 100000 + e.fileNo; }   // stills first
    void sortByDcf() {
        for (int i = 1; i < n_; i++) {
            if ((i & 63) == 63) uicore::beat();
            Entry tmp = ent_[i]; int j = i - 1;
            long ki = dcfKey(tmp);
            while (j >= 0 && dcfKey(ent_[j]) > ki) { ent_[j + 1] = ent_[j]; j--; }
            ent_[j + 1] = tmp;
        }
    }

    // ---- lazy metadata (dims + date + size) -------------------------------
    void fillMeta(Entry &e) {
        e.meta = true;
        e.w = e.h = 0; e.size = 0;
        struct stat st;
        if (stat(e.path, &st) == 0) e.size = (unsigned)st.st_size;
        if (e.movie) return;
        int fd = open(e.path, O_RDONLY);
        if (fd < 0) return;
        JpegMeta m; streamJpeg(fd, &m);
        setMeta(e, m);
        freeMeta(&m);
        close(fd);
    }

    static void setMeta(Entry &e, const JpegMeta &m) {
        e.meta = true;
        int w = m.exW ? (int)m.exW : m.sofW, h = m.exH ? (int)m.exH : m.sofH;
        e.panorama = !e.raw && m.panorama;
        if (w > 0) { e.w = w; e.h = h; }
        if (m.date[0]) {
            int Y, M, D, hh, mm, ss;
            if (sscanf(m.date, "%d:%d:%d %d:%d:%d", &Y, &M, &D, &hh, &mm, &ss) == 6) {
                e.year = Y; e.mon = M; e.day = D; e.hour = hh; e.min = mm; e.sec = ss;
            }
        }
    }
};

// resolve the DCF root: explicit env, else the real card mount, else the emulator drop.
static const char *resolveDcimRoot() {
    static char out[256];
    const char *env = getenv("A5K_UI_DCIM");
    if (env && *env) { strncpy(out, env, sizeof out - 1); out[sizeof out - 1] = 0; return out; }
    static const char *cands[] = { "/android/mnt/sdcard/DCIM", "/android/a5k/DCIM" };
    for (unsigned i = 0; i < sizeof cands / sizeof cands[0]; i++) {
        DIR *d = opendir(cands[i]);
        if (d) { closedir(d); return cands[i]; }
    }
    return cands[0];
}

} // namespace

namespace a5kinproc {
uicore::Media *createInprocMedia() { return new InprocMedia(resolveDcimRoot()); }
}
